// Reliable application messages and the active session's business pump:
// authorization/config exchange, clipboard versions, file uploads, media
// NACK/feedback and the full-load path probe.

#include <algorithm>
#include <filesystem>
#include <limits>

#include "net_session.h"
#include "remoteflash/clock.h"
#include "remoteflash/crypto.h"
#include "remoteflash/log.h"

namespace remoteflash {

namespace {
// Give a current host time to answer an accepted FileMeta with FileResume
// before falling back to "resend everything". Older hosts never send it.
constexpr uint64_t kFileResumeWaitUs = 300'000;
// No host write confirmation for this long means the upload is stuck; abort it
// instead of occupying the single upload slot forever.
constexpr uint64_t kFileProgressTimeoutUs = 30'000'000;
}  // namespace

bool StreamClient::NetSession::FileSend::applyResume(const FileResumeMsg& resume, uint64_t now) {
    if (resumeReceived)
        return false;
    hostHave.resize(words(chunkCount), 0);
    for (size_t b = 0; b < resume.bitmap.size(); ++b) {
        for (unsigned k = 0; k < 8; ++k) {
            const size_t idx = (static_cast<size_t>(resume.bitmapOffset) + b) * 8 + k;
            if ((resume.bitmap[b] & (1u << k)) && idx < chunkCount)
                hostHave[idx / 64] |= bit(static_cast<uint32_t>(idx));
        }
    }
    lastProgressUs = now;
    if (resume.last)
        buildOrderFromHostHave();
    return true;
}

void StreamClient::NetSession::completeFileTransfer() {
    if (!fileSend)
        return;
    remoteflash::log::info("file transfer: %s complete\n", fileSend->name.c_str());
    fileSend.reset();
    client.fileFailReason.store(kFileFailNone);
    client.fileBytesDone.store(0);
    client.fileBytesTotal.store(0);
    std::lock_guard lk(client.fileMutex_);
    client.fileActiveName_.clear();
}

void StreamClient::NetSession::failFileTransfer(const char* why, FileFail reason) {
    if (!fileSend)
        return;
    remoteflash::log::warn("file transfer: %s aborted (%s)\n", fileSend->name.c_str(), why);
    fileSend.reset();
    client.fileFailReason.store(reason);
    client.fileBytesDone.store(0);
    client.fileBytesTotal.store(0);
    std::lock_guard lk(client.fileMutex_);
    client.fileActiveName_.clear();
}

void StreamClient::NetSession::dispatchReliable(Candidate& c, std::vector<uint8_t>& msg) {
    const auto type = static_cast<ReliableApp>(msg[0]);
    if (type != ReliableApp::SessionOpen && type != ReliableApp::AllowUpdate &&
        !(type == ReliableApp::HostInfo && &c == pending) && &c != active)
        return;
    switch (type) {
    case ReliableApp::SessionOpen: {
        if (&c != pending)
            break;  // only the one submission's reply has meaning
        SessionOpenMsg open;
        if (!parseSessionOpen(msg, open)) {
            remoteflash::log::warn("client: malformed SessionOpen reply, ending session\n");
            client.run_ = false;
            break;
        }
        // Fresh epoch on this path: the host's reply is the initial snapshot
        // for a new session, even if this path carried an older one.
        c.host.reset();
        const auto verdict = c.host.installInitial(open.caps, open.allow);
        if (verdict == NegotiationVerdict::ProtocolError) {
            remoteflash::log::warn("client: SessionOpen reply violates its own caps, ending session\n");
            client.run_ = false;
            break;
        }
        activateSession(c);
        break;
    }
    case ReliableApp::AllowUpdate: {
        AllowUpdateMsg upd;
        if (!parseAllowUpdate(msg, upd))
            break;  // malformed updates never touch state
        if (&c == active) {
            bool reset = false;
            const auto verdict = c.host.applyUpdate(upd.revision, upd.allow, reset);
            if (verdict == NegotiationVerdict::ProtocolError) {
                remoteflash::log::warn("client: invalid AllowUpdate from host, ending session\n");
                client.run_ = false;
                break;
            }
            if (reset) {
                c.clipPngRx.reset();
                c.clipPngTx.reset();
                c.ch.rtx.discardPayloadTag(static_cast<uint8_t>(ReliableApp::ClipUpdate));
                std::lock_guard lk(client.inputMutex_);
                client.opIn_.clear();
            }
            updateEffective();
        } else if (&c == pending) {
            if (!c.stagedAllow || upd.revision > c.stagedAllow->revision)
                c.stagedAllow = upd;  // newest wins; applied at activation
        }
        break;
    }
    case ReliableApp::ClipUpdate: {
        ClipUpdateMsg clip;
        if (!parseClipUpdate(msg, clip))
            break;
        const uint32_t eff = client.effectiveAllow_.load();
        const bool png = clip.mode == static_cast<uint8_t>(ClipMode::Png);
        bool apply = true;
        uint8_t status = static_cast<uint8_t>(ClipStatus::Applied);
        if (clip.auth.senderAllowRev > c.host.revision() || clip.auth.receiverAllowRev > localAllowRev)
            break;  // future state: ignore outright
        if (clip.auth.senderAllowRev < c.host.revision() || clip.auth.receiverAllowRev < localAllowRev) {
            status = static_cast<uint8_t>(ClipStatus::Stale);
            apply = false;
        } else if (!(eff & kCapClipFromHost) || (png && !(myCaps & c.host.snapshot().caps & kCapClipPng))) {
            status = static_cast<uint8_t>(ClipStatus::Denied);
            apply = false;
        }
        if (apply) {
            clipClock.observeRemote(clip.clock);
            const uint8_t origin = ClipOrigin::Host;
            if (appliedClock != 0 && !ClipClock::newer(clip.clock, origin, appliedClock, appliedOrigin)) {
                status = appliedStatus;  // already-applied version: repeat its result
                apply = false;
            } else {
                std::lock_guard cfgLock(client.cfgMutex_);
                if (!client.cfgClipboard_)
                    break;
                std::string data;
                if (png) {
                    auto complete = c.clipPngRx.accept(clip);
                    if (!complete)
                        break;
                    data = std::move(*complete);
                } else {
                    c.clipPngRx.reset();
                    data.assign(reinterpret_cast<const char*>(clip.data.data()), clip.data.size());
                }
                appliedClock = clip.clock;
                appliedOrigin = origin;
                appliedStatus = static_cast<uint8_t>(ClipStatus::Applied);
                std::lock_guard lk(client.clipMutex_);
                if (png)
                    std::erase_if(client.clipIn_, [](const auto& update) {
                        return update.mode == static_cast<uint8_t>(ClipMode::Png);
                    });
                client.clipIn_.push_back({clip.clock, clip.mode, std::move(data)});
                while (client.clipIn_.size() > 4)
                    client.clipIn_.pop_front();
                remoteflash::log::info("client: clipboard update clock %llu mode %u (%zu bytes)\n",
                                       static_cast<unsigned long long>(clip.clock), clip.mode, clip.data.size());
                // Results come back after the UI applies the content.
                break;
            }
        }
        uint8_t m[32];
        const size_t n = buildClipResult(m, clip.clock, static_cast<ClipStatus>(status));
        if (n)
            c.ch.rtx.queue({m, n});
        break;
    }
    case ReliableApp::ClipResult: {
        ClipResultMsg res;
        if (!parseClipResult(msg, res))
            break;
        std::lock_guard lk(client.resultMutex_);
        client.clipResults_.push_back(res);
        while (client.clipResults_.size() > 16)
            client.clipResults_.pop_front();
        break;
    }
    case ReliableApp::FileResult: {
        if (!fileSend)
            break;
        FileResultMsg res;
        if (!parseFileResult(msg, res))
            break;
        if (res.fileId != fileSend->fileId)
            break;
        if (res.part == kFileResultMetaPart) {
            if (res.status != static_cast<uint8_t>(FileStatus::Accepted)) {
                failFileTransfer("meta refused", kFileFailRejected);
                break;
            }
            if (!fileSend->metaAccepted) {
                fileSend->metaAccepted = true;
                fileSend->metaQueued = false;
                fileSend->lastProgressUs = nowUs();
                if (fileSend->finished()) {
                    completeFileTransfer();
                    break;
                }
                if (!fileSend->resumeReceived)
                    fileSend->resumeDeadlineUs = nowUs() + kFileResumeWaitUs;
            }
            break;
        }
        if (res.status != static_cast<uint8_t>(FileStatus::Accepted)) {
            failFileTransfer("chunk failed", res.status == static_cast<uint8_t>(FileStatus::Failed)
                                                 ? kFileFailWrite
                                                 : kFileFailRejected);
            break;
        }
        if (res.part < fileSend->chunkCount) {
            fileSend->markWritten(res.part);
            fileSend->lastProgressUs = nowUs();
            client.fileBytesDone.store(std::min<uint64_t>(fileSend->bytesDone, fileSend->size));
        }
        if (fileSend->finished())
            completeFileTransfer();
        break;
    }
    case ReliableApp::FileResume: {
        if (!fileSend)
            break;
        FileResumeMsg resume;
        if (!parseFileResume(msg, resume))
            break;
        if (resume.fileId != fileSend->fileId)
            break;
        if (fileSend->applyResume(resume, nowUs())) {
            client.fileBytesDone.store(std::min<uint64_t>(fileSend->bytesDone, fileSend->size));
            if (fileSend->finished())
                completeFileTransfer();
        }
        break;
    }
    case ReliableApp::PasteResult: {
        PasteResultMsg pr;
        if (!parsePasteResult(msg, pr))
            break;
        std::lock_guard lk(client.resultMutex_);
        client.pasteIn_.push_back({pr.seq, static_cast<PasteStatus>(pr.status)});
        while (client.pasteIn_.size() > 16)
            client.pasteIn_.pop_front();
        break;
    }
    case ReliableApp::MediaInfo: {
        MediaInfoMsg info;
        if (!parseMediaInfo(msg, info))
            break;
        {
            std::lock_guard lk(client.mediaMutex_);
            client.mediaInfo_ = info;
        }
        std::string codecs;
        if (info.codecCaps & kCodecCapHevc)
            codecs += "hevc ";
        if (info.codecCaps & kCodecCapH264)
            codecs += "h264";
        remoteflash::log::info("client: host media [%s], max %u fps, %u Mbps ceiling, chroma caps 0x%x\n",
                               codecs.c_str(), static_cast<unsigned>(info.maxFps),
                               static_cast<unsigned>(info.maxBitrateMbps), static_cast<unsigned>(info.chromaCaps));
        break;
    }
    case ReliableApp::HostInfo: {
        HostInfoMsg info;
        if (!parseHostInfo(msg, info))
            break;
        {
            std::lock_guard lk(client.runtimeMutex_);
            client.runtimeInfo_.hostVersion = info.version;
            client.runtimeInfo_.hostCapture = info.capture;
            client.runtimeInfo_.hostEncoder = info.encoder;
            client.runtimeInfo_.hostIp = info.hostIp;
        }
        remoteflash::log::info("client: host info v%s, capture=%s, encoder=%s, ip=%s\n", info.version.c_str(),
                               info.capture.c_str(), info.encoder.c_str(), info.hostIp.c_str());
        break;
    }
    default: break;  // tx-only tags never arrive inbound
    }
}

void StreamClient::NetSession::pumpActiveSession(uint64_t now) {
    if (!active || !active->ch.encrypted) {
        // Never replay pre-session input once the channel is down: it may
        // contain secrets typed into the wrong window.
        std::lock_guard lk(client.inputMutex_);
        client.opIn_.clear();
        std::lock_guard lk2(client.moveMutex_);
        client.moveDirty_ = false;
        return;
    }
    Candidate& c = *active;
    if (c.quiet)
        return;  // a path being handed over carries no application traffic

    // ------------------------------------------------------------------
    // Active-session business, in priority order (§2: input ahead of
    // everything, then authorization/config, clipboard, files).
    // ------------------------------------------------------------------

    // Local clipboard authorization toggle: publish an AllowUpdate.
    bool clipNow = false;
    uint64_t clipGeneration;
    {
        std::lock_guard lk(client.cfgMutex_);
        clipNow = client.cfgClipboard_;
        clipGeneration = client.cfgClipGeneration_;
    }
    if (clipGeneration != clipSeenGeneration) {
        clipSeenGeneration = clipGeneration;
        clipboardOn = clipNow;
        c.clipPngTx.reset();
        c.clipPngRx.reset();
        c.ch.rtx.discardPayloadTag(static_cast<uint8_t>(ReliableApp::ClipUpdate));
        ++localAllowRev;
        localAllow = computeAllow();
        uint8_t m[24];
        const size_t n = buildAllowUpdate(m, localAllowRev, localAllow);
        if (n)
            allowPending = std::vector<uint8_t>(m, m + n);
        // ANY revision change resets held input state on both sides.
        std::lock_guard lk(client.inputMutex_);
        client.opIn_.clear();
        updateEffective();
    }

    // Media config on change.
    uint64_t gen;
    {
        std::lock_guard lk(client.cfgMutex_);
        gen = client.cfgGeneration_;
    }
    if (gen != cfgSeenGeneration) {
        uint32_t mbps;
        int fps;
        uint8_t codec, chroma;
        {
            std::lock_guard lk(client.cfgMutex_);
            mbps = client.cfgBitrateMbps_;
            fps = client.cfgFps_;
            codec = client.cfgCodec_;
            chroma = client.cfgChroma_;
        }
        if (!configPending) {
            SessionConfigMsg cfg{configRev + 1, mbps, static_cast<uint16_t>(fps), codec, chroma};
            uint8_t m[32];
            const size_t n = buildSessionConfig(m, cfg);
            if (n) {
                configPending = std::vector<uint8_t>(m, m + n);
                configPendingGeneration = gen;
            }
        }
        if (configPending && c.ch.rtx.queue(*configPending)) {
            ++configRev;
            cfgSeenGeneration = configPendingGeneration;
            configPending.reset();
        }
    }

    // The single SessionOpen and the activation-time AllowUpdate ride the
    // reliable window as soon as it frees.
    if (pending == &c && openPending && c.ch.rtx.queue(*openPending))
        openPending.reset();
    if (allowPending && c.ch.rtx.queue(*allowPending))
        allowPending.reset();

    pumpInput(c);

    // Clipboard publishes and UI-confirmed results.
    {
        const AllowAuth auth{localAllowRev, c.host.revision()};
        if (clipboardOn && (client.effectiveAllow_.load() & kCapClipToHost)) {
            {
                std::lock_guard lk(client.clipMutex_);
                if (!client.clipOut_.empty() && c.ch.rtx.inFlight() < 6) {
                    auto item = std::move(client.clipOut_.front());
                    client.clipOut_.pop_front();
                    const uint64_t clock = clipClock.publish();
                    client.clipPublishClock_.store(clock);
                    c.clipPngTx.reset();
                    if (item.mode == static_cast<uint8_t>(ClipMode::Png)) {
                        if (c.host.snapshot().caps & kCapClipPng)
                            c.clipPngTx.begin(clock, auth, std::move(item.data));
                    } else {
                        std::vector<uint8_t> m(1 + kAllowAuthSize + 8 + 1 + item.data.size());
                        const size_t n =
                            buildClipUpdate(m, auth, clock, static_cast<ClipMode>(item.mode),
                                            {reinterpret_cast<const uint8_t*>(item.data.data()), item.data.size()});
                        if (n)
                            c.ch.rtx.queue({m.data(), n});
                    }
                }
            }
            c.clipPngTx.pump(c.ch.rtx, auth);
        }
        std::vector<uint8_t> res;
        bool haveRes = false;
        {
            std::lock_guard lk(client.resultMutex_);
            if (!client.clipResultOut_.empty()) {
                res = std::move(client.clipResultOut_.front());
                client.clipResultOut_.pop_front();
                haveRes = true;
            }
        }
        if (haveRes) {
            // Keep the repeated-result memory truthful for redelivered
            // versions of the same clock.
            if (res.size() == 1 + kClipResultBodySize) {
                ByteReader rr(res);
                rr.get<uint8_t>();
                const uint64_t clk = rr.get<uint64_t>();
                const uint8_t st = rr.get<uint8_t>();
                if (rr.ok() && clk == appliedClock)
                    appliedStatus = st;
            }
            c.ch.rtx.queue(res);
        }
    }

    // File upload pump: meta first; chunks only after the host accepted it and
    // the resume bitmap settled; at most 6 in flight so input/clipboard keep
    // window room.
    auto buildMeta = [&](FileSend& fs) {
        AllowAuth auth{localAllowRev, c.host.revision()};
        std::vector<uint8_t> m(1 + kAllowAuthSize + 18 + fs.name.size());
        ByteWriter w(m);
        w.put(static_cast<uint8_t>(ReliableApp::FileMeta));
        write(w, auth);
        w.put(fs.fileId);
        w.put(fs.chunkCount);
        w.put(fs.size);
        w.put(static_cast<uint16_t>(fs.name.size()));
        w.putBytes({reinterpret_cast<const uint8_t*>(fs.name.data()), fs.name.size()});
        if (!w.ok())
            return false;
        fs.metaMsg.assign(m.begin(), m.begin() + static_cast<long>(w.size()));
        return true;
    };

    if (!fileSend) {
        std::string next;
        {
            std::lock_guard lk(client.fileMutex_);
            if (!client.fileQueue_.empty()) {
                next = std::move(client.fileQueue_.front());
                client.fileQueue_.pop_front();
                client.fileQueueCount.store(static_cast<uint32_t>(client.fileQueue_.size()));
            }
        }
        if (!next.empty()) {
            std::ifstream in(next, std::ios::binary | std::ios::ate);
            if (in) {
                FileSend fs;
                fs.in = std::move(in);
                fs.size = static_cast<uint64_t>(fs.in.tellg());
                fs.in.seekg(0);
                fs.fileId = cryptoRandomUniform(std::numeric_limits<uint32_t>::max()) + 1;
                fs.chunkCount =
                    fs.size == 0 ? 0 : static_cast<uint32_t>((fs.size + kFileChunkSize - 1) / kFileChunkSize);
                fs.name = std::filesystem::path(next).filename().string();
                fs.name.resize(std::min(fs.name.size(), kFileMetaMaxName));
                fs.written.assign(FileSend::words(fs.chunkCount), 0);
                fs.hostHave.assign(FileSend::words(fs.chunkCount), 0);
                fs.lastProgressUs = now;
                if (buildMeta(fs)) {
                    {
                        std::lock_guard lk(client.fileMutex_);
                        client.fileActiveName_ = fs.name;
                    }
                    client.fileFailReason.store(kFileFailNone);
                    client.fileBytesDone.store(0);
                    client.fileBytesTotal.store(fs.size);
                    remoteflash::log::info("file transfer: sending %s (%llu bytes, %u chunks)\n", fs.name.c_str(),
                                           static_cast<unsigned long long>(fs.size), fs.chunkCount);
                    fileSend = std::move(fs);
                }
            } else {
                remoteflash::log::warn("file transfer: cannot open %s, skipped\n", next.c_str());
                client.fileFailReason.store(kFileFailOpen);
            }
        }
    }

    if (fileSend && now - fileSend->lastProgressUs > kFileProgressTimeoutUs)
        failFileTransfer("no progress", kFileFailTimeout);

    if (fileSend) {
        if (!fileSend->metaAccepted) {
            if (fileSend->metaMsg.empty() && !buildMeta(*fileSend))
                failFileTransfer("cannot build meta", kFileFailOpen);
            if (fileSend && !fileSend->metaQueued && c.ch.rtx.queue(fileSend->metaMsg)) {
                fileSend->metaQueued = true;
                fileSend->lastProgressUs = now;
            }
        } else {
            // A current host answers the accepted meta with FileResume almost
            // immediately. An older host never does, so start from zero after
            // a short grace period; duplicates are accepted by the host.
            if (!fileSend->resumeReceived && fileSend->chunkCount > 0 && now >= fileSend->resumeDeadlineUs) {
                fileSend->startWithoutResume();
                fileSend->lastProgressUs = now;
            }
            while (fileSend && fileSend->resumeReceived && c.ch.rtx.inFlight() < 6) {
                const bool retry = !fileSend->retryChunks.empty();
                uint32_t idx = 0;
                if (retry) {
                    idx = fileSend->retryChunks.front();
                    fileSend->retryChunks.pop_front();
                } else if (fileSend->chunkPos < fileSend->chunkOrder.size()) {
                    idx = fileSend->chunkOrder[fileSend->chunkPos++];
                } else {
                    break;
                }
                if (fileSend->isWritten(idx))
                    continue;
                const size_t len = fileSend->chunkLen(idx);
                std::vector<uint8_t> m(1 + kAllowAuthSize + 8 + len);
                ByteWriter w(m);
                AllowAuth auth{localAllowRev, c.host.revision()};
                w.put(static_cast<uint8_t>(ReliableApp::FileChunk));
                write(w, auth);
                w.put(fileSend->fileId);
                w.put(idx);
                fileSend->in.seekg(static_cast<std::streamoff>(static_cast<uint64_t>(idx) * kFileChunkSize));
                fileSend->in.read(reinterpret_cast<char*>(m.data() + 1 + kAllowAuthSize + 8),
                                  static_cast<std::streamsize>(len));
                if (static_cast<size_t>(fileSend->in.gcount()) != len) {
                    failFileTransfer("source shrank", kFileFailOpen);
                    break;
                }
                if (!w.ok()) {
                    if (retry)
                        fileSend->retryChunks.push_front(idx);
                    else
                        --fileSend->chunkPos;
                    break;
                }
                const auto id = c.ch.rtx.queue(std::span<const uint8_t>(m.data(), 1 + kAllowAuthSize + 8 + len));
                if (!id) {
                    if (retry)
                        fileSend->retryChunks.push_front(idx);
                    else
                        --fileSend->chunkPos;
                    break;  // window full: retry next tick
                }
                fileSend->chunkQueued[*id] = idx;
            }
        }
    }
    if (fileSend && fileSend->finished())
        completeFileTransfer();

    // Reliable emission: UDP retransmits until acked; TCP sends each
    // fragment once and relies on the transport.
    pumpReliable(c, now);
    if (now - lastReliableSweepUs > 5'000'000) {
        lastReliableSweepUs = now;
        c.ch.rrx.sweep(now);
    }

    pumpPointerMove(c);

    // Loss recovery: UDP only; TCP transport already recovered delivery.
    if (c.kind == Xport::Udp) {
        const int64_t rtt = client.stats.rttUs.load();
        const uint64_t rttHint = rtt > 0 ? static_cast<uint64_t>(rtt) : 10'000;
        const uint64_t frameTimeoutUs = std::clamp<uint64_t>(rttHint + 15'000, 20'000, 80'000);
        reassembler.expire(now, frameTimeoutUs);
        client.stats.lossEvents = reassembler.lossEvents();
        std::vector<NackRequest> nacks;
        reassembler.collectNacks(now, rttHint, nacks);
        for (const auto& req : nacks)
            if (sendMessage(c, Nack{req.frameId, req.fragCount, req.bitmap}))
                ++client.stats.nacksSent;
    }

    // Feedback every 500 ms; TCP reports keep the loss counters at zero.
    if (now - feedbackWindowStartUs >= 500'000) {
        Feedback f;
        f.windowMs = static_cast<uint32_t>((now - feedbackWindowStartUs) / 1000);
        f.packetsReceived = static_cast<uint32_t>(feedbackReceived);
        f.packetsLost = c.kind == Xport::Udp ? static_cast<uint32_t>(feedbackLost) : 0;
        const uint64_t losses = reassembler.lossEvents();
        f.framesLost = static_cast<uint32_t>(losses - feedbackLossBase);
        const int64_t rtt = client.stats.rttUs.load();
        f.rttUs = rtt > 0 ? static_cast<uint32_t>(rtt) : 0;
        // Clock-offset estimation needs a few low-noise RTT samples; until
        // then report latency as unknown rather than a fake congestion spike.
        f.latencyUs = pongSamples >= 3 ? static_cast<uint32_t>(client.stats.currentDecodedLatencyUs.load()) : 0;
        sendMessage(c, f);
        c.quality.noteMediaLoss(static_cast<uint32_t>(feedbackLost), static_cast<uint32_t>(feedbackReceived));
        feedbackWindowStartUs = now;
        feedbackReceived = feedbackLost = 0;
        feedbackLossBase = losses;
    }

    // Full-load path probe: an activated UDP session stuck without a
    // first frame while small packets still flow.
    if (c.kind == Xport::Udp && !firstFrameSeen && !pathProbe.running && !udpMediaStalled &&
        switchPhase == SwitchPhase::None && now - activatedAtUs > 2'000'000 && now - c.lastValidUs < 2'000'000 &&
        now > probeCooldownUs) {
        pathProbe.running = true;
        pathProbe.fullFailRounds = 0;
        pathProbe.id = 0;
    }
    if (pathProbe.running) {
        if (pathProbe.id == 0) {
            pathProbe.id =
                (static_cast<uint64_t>(cryptoRandomUniform(0x7FFFFFFFu)) << 32) | cryptoRandomUniform(0xFFFFFFFFu);
            if (pathProbe.id == 0)
                pathProbe.id = 1;
            pathProbe.sentAtUs = now;
            const int64_t rtt = client.stats.rttUs.load();
            pathProbe.waitUs = std::max<uint64_t>(500'000, 3 * std::max<int64_t>(rtt, 0));
            pathProbe.sawSent = false;
            pathProbe.sawData = false;
            sendMessage(c, ProbeRequestMsg{pathProbe.id});
        } else if (pathProbe.sawData) {
            pathProbe.running = false;
            remoteflash::log::info("client: full-load path ok, stall is media-side\n");
        } else if (now - pathProbe.sentAtUs >= pathProbe.waitUs) {
            if (!pathProbe.sawSent) {
                // Small packets are failing too: an ordinary outage, not
                // a full-load verdict. The auth-timeout path handles it.
                pathProbe.running = false;
                remoteflash::log::warn("client: probe inconclusive (small packets lost too)\n");
            } else if (++pathProbe.fullFailRounds >= 3) {
                pathProbe.running = false;
                if (tcpPlaneEnabled)
                    requestTcpFailover("full-load udp delivery failed 3 rounds");
                else
                    probeCooldownUs = now + 30'000'000;
            } else {
                pathProbe.id = 0;  // next round, fresh id
            }
        }
    }
}

}  // namespace remoteflash
