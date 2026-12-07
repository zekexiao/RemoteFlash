// Reliable application messages on top of the control channel: session
// negotiation, authorization updates, session config, clipboard versions and
// file uploads. These run only once a message is complete and ordered.

#include <algorithm>
#include <cstring>

#include "clipboard_sync.h"
#include "file_receiver.h"
#include "host_network_impl.h"
#include "remoteflash/log.h"
#include "remoteflash/session_state.h"
#include "shared_state.h"

void HostNetwork::handleSessionOpen(HostPath& p, std::vector<uint8_t>& msg) {
    SessionOpenMsg request;
    if (!parseSessionOpen(msg, request)) {
        dropPath(p, "malformed SessionOpen");
        return;
    }
    if (!allowWithinCaps(request.caps, request.allow)) {
        dropPath(p, "SessionOpen allow outside caps");
        return;
    }
    const auto verdict = slot.tryActivate(p.id, msg);
    if (verdict == ActivationVerdict::Ignored)
        return;
    if (verdict == ActivationVerdict::Error) {
        dropPath(p, "conflicting SessionOpen on the claiming candidate");
        return;
    }
    if (verdict == ActivationVerdict::Replay) {
        if (!slot.reply().empty())
            p.ch.rtx.queue(slot.reply());
        return;
    }
    if (!activatePath(p, request))
        return;
    sessionNonce = request.nonce;
    // Rotation happens once, when the host first accepts this candidate's
    // SessionOpen - not on the handshake proof.
    if (p.sessionUsedTemp) {
        p.sessionUsedTemp = false;
        p.altKeys.clear();
        if (const std::string rotated = passwords.rotateTempAfterUse(); !rotated.empty()) {
            remoteflash::log::consoleOnly("access password: %s", rotated.c_str());
            remoteflash::log::event("password", rotated.c_str());
        }
    }
    uint8_t reply[24];
    const size_t n = buildSessionOpen(reply, kHostCaps, hostAllow, request.nonce);
    if (!n) {
        dropPath(p, "cannot build SessionOpen reply");
        return;
    }
    slot.setReply({reply, n});
    p.ch.rtx.queue({reply, n});
    // Capabilities follow the SessionOpen reply in the same ordered stream, so
    // the client has them before it picks its first media requirement.
    uint8_t info[16];
    if (const size_t infoLen = buildMediaInfo(info, mediaInfo); infoLen)
        p.ch.rtx.queue({info, infoLen});
    flushPendingApps();
}

void HostNetwork::handleAllowUpdate(HostPath& p, std::vector<uint8_t>& msg) {
    AllowUpdateMsg upd;
    if (!parseAllowUpdate(msg, upd))
        return;
    if (&p != activePath) {
        if (!p.stagedAllow || upd.revision > p.stagedAllow->revision)
            p.stagedAllow = upd;
        return;
    }
    bool reset = false;
    const auto verdict = clientAuthz.applyUpdate(upd.revision, upd.allow, reset);
    if (verdict == NegotiationVerdict::ProtocolError) {
        terminatePath(p, "invalid AllowUpdate");
        return;
    }
    if (reset) {
        clearPendingInput();
        {
            std::lock_guard lk(clip.m);
            clip.incoming.clear();
            clip.outgoing.clear();
        }
        if (!(effective() & kCapFileUpload))
            closeIncomingFiles(files);
        flushPendingApps();
    }
}

void HostNetwork::dispatchApp(HostPath& p, std::vector<uint8_t>& msg) {
    if (msg.empty())
        return;
    const auto tag = static_cast<ReliableApp>(msg[0]);
    if (tag == ReliableApp::SessionOpen) {
        handleSessionOpen(p, msg);
        return;
    }
    if (tag == ReliableApp::AllowUpdate) {
        handleAllowUpdate(p, msg);
        return;
    }
    if (&p != activePath)
        return;  // candidates may handshake, but never execute business
    switch (tag) {
    case ReliableApp::SessionConfig: {
        SessionConfigMsg cfg;
        if (!parseSessionConfig(msg, cfg))
            return;
        if (cfg.revision <= lastConfigRev)
            return;
        lastConfigRev = cfg.revision;
        // Full overwrite: every field replaces the previous requirement, so a
        // value that becomes 0 really removes the cap instead of freezing it.
        const uint32_t bitrate = cfg.bitrateCapMbps <= 1000 ? cfg.bitrateCapMbps : 0;
        const int fps = cfg.fpsCap <= 240 ? cfg.fpsCap : 0;
        const uint8_t codec = cfg.codec <= static_cast<uint8_t>(Codec::Hevc) ? cfg.codec : kMediaCodecAuto;
        const uint8_t chroma = cfg.chroma <= kMediaChromaGray ? cfg.chroma : kMediaChromaAuto;
        g_shared.clientCapBitrateMbps.store(bitrate);
        g_shared.clientCapFps.store(fps);
        g_shared.clientCodecPref.store(codec);
        g_shared.clientChromaPref.store(chroma);
        const char* codecName = codec == kMediaCodecAuto ? "auto" : codec == 0 ? "h264" : "hevc";
        const char* chromaName = chroma == kMediaChromaAuto     ? "auto"
                                 : chroma == kMediaChromaYuv444 ? "444"
                                 : chroma == kMediaChromaGray   ? "gray"
                                                                : "420";
        remoteflash::log::info("session config: %u Mbps cap, %d fps cap, codec %s, chroma %s\n", bitrate, fps,
                               codecName, chromaName);
        return;
    }
    case ReliableApp::ClipResult: {
        ClipResultMsg res;
        if (!parseClipResult(msg, res))
            return;
        if (res.status != static_cast<uint8_t>(ClipStatus::Applied))
            remoteflash::log::warn("clipboard: client could not apply clock %llu (status %u)\n",
                                   static_cast<unsigned long long>(res.clock), res.status);
        return;
    }
    case ReliableApp::InputOp: {
        InputOpMsg op;
        if (!parseInputOp(msg, op))
            return;
        std::vector<std::vector<uint8_t>> executed;
        if (!inputPipe.push(
                op.seq, msg, nowUs(), [this](uint64_t s, const std::vector<uint8_t>& m) { return gate(s, m); },
                executed)) {
            terminatePath(p, "input sequencing failure");
            return;
        }
        for (const auto& m : executed)
            executeOp(m);
        lastConsumedSeq = std::max(lastConsumedSeq, inputPipe.nextSeq() - 1);
        applyPendingMove();
        return;
    }
    case ReliableApp::ClipUpdate: handleClipUpdate(msg); return;
    case ReliableApp::FileMeta: handleFileMessage(msg, true); return;
    case ReliableApp::FileChunk: handleFileMessage(msg, false); return;
    default: return;  // tx-only tags never arrive inbound
    }
}

void HostNetwork::flushPendingApps() {
    if (pendingApps.empty() || !activePath)
        return;
    auto pending = std::move(pendingApps);
    pendingApps.clear();
    for (auto& item : pending)
        dispatchApp(*activePath, item.msg);
}

bool HostNetwork::stashFuture(const std::vector<uint8_t>& msg, uint64_t now) {
    size_t bytes = msg.size();
    for (const auto& p : pendingApps)
        bytes += p.msg.size();
    if (pendingApps.size() >= kPendingAppMax || bytes > kPendingAppBytesMax ||
        (!pendingApps.empty() && now - pendingApps.front().receivedUs > kPendingAppAgeUs)) {
        if (activePath)
            terminatePath(*activePath, "authorization staging overflow");
        return false;
    }
    pendingApps.push_back({now, msg});
    return true;
}

void HostNetwork::handleFileMessage(std::vector<uint8_t>& msg, bool meta) {
    FileOpResult r;
    AllowAuth auth{};
    if (msg.size() >= 1 + kAllowAuthSize) {
        ByteReader ar({msg.data() + 1, msg.size() - 1});
        read(ar, auth);
        r.status = FileStatus::Rejected;
        if (msg.size() >= 1 + kAllowAuthSize + 4)
            std::memcpy(&r.fileId, msg.data() + 1 + kAllowAuthSize, 4);
        if (meta) {
            r.part = kFileResultMetaPart;
        } else if (msg.size() >= 1 + kAllowAuthSize + 8) {
            std::memcpy(&r.part, msg.data() + 1 + kAllowAuthSize + 4, 4);
        }
    }
    if (auth.senderAllowRev > clientAuthz.revision()) {
        stashFuture(msg, nowUs());
        return;
    }
    if (auth.senderAllowRev < clientAuthz.revision() || auth.receiverAllowRev < hostAllowRev) {
        r.status = FileStatus::Rejected;
    } else if (!(effective() & kCapFileUpload)) {
        r.status = FileStatus::Rejected;
    } else {
        r = meta ? handleFileMeta(files, sessionNonce, {msg.data() + 1, msg.size() - 1})
                 : handleFileChunk(files, sessionNonce, {msg.data() + 1, msg.size() - 1});
    }
    if (!activePath)
        return;
    uint8_t out[32];
    const size_t n = buildFileResult(out, r.fileId, r.part, r.status);
    if (n)
        activePath->ch.rtx.queue({out, n});
    if (meta && r.status == FileStatus::Accepted)
        queueFileResume(*activePath, r.fileId);
}

// Tells the client which chunks are already on disk. Older clients ignore it
// and resend everything; duplicate chunks are accepted.
void HostNetwork::queueFileResume(HostPath& p, uint32_t fileId) {
    const auto it = files.find(fileId);
    if (it == files.end())
        return;
    const IncomingFile& f = it->second;
    const std::vector<uint8_t> bitmap = f.received ? incomingFileBitmap(f) : std::vector<uint8_t>();
    size_t off = 0;
    do {
        const size_t len = std::min(kFileResumeSliceBytes, bitmap.size() - off);
        std::vector<uint8_t> msg(1 + kFileResumeHeaderSize + len);
        const size_t n = buildFileResume(msg, fileId, static_cast<uint32_t>(off), off + len == bitmap.size(),
                                         {bitmap.data() + off, len});
        if (!n || !p.ch.rtx.queue({msg.data(), n}))
            remoteflash::log::warn("file transfer: cannot queue resume bitmap for %s\n", f.displayName.c_str());
        off += len;
    } while (off < bitmap.size());
}

void HostNetwork::handleClipUpdate(std::vector<uint8_t>& msg) {
    ClipUpdateMsg update;
    if (!parseClipUpdate(msg, update))
        return;
    if (update.auth.senderAllowRev > clientAuthz.revision()) {
        stashFuture(msg, nowUs());
        return;
    }
    ClipStatus status = ClipStatus::Applied;
    bool apply = true;
    if (update.auth.senderAllowRev < clientAuthz.revision() || update.auth.receiverAllowRev < hostAllowRev) {
        status = ClipStatus::Stale;
        apply = false;
    } else if (!(effective() & kCapClipToHost)) {
        status = ClipStatus::Denied;
        apply = false;
    }
    if (apply && currentClipClock != 0) {
        if (update.clock == currentClipClock && currentClipOrigin == ClipOrigin::Client) {
            status = static_cast<ClipStatus>(currentClipStatus);  // repeat the earlier result
            apply = false;
        } else if (!ClipClock::newer(update.clock, ClipOrigin::Client, currentClipClock, currentClipOrigin)) {
            status = ClipStatus::Stale;  // the local clipboard is already newer
            apply = false;
        }
    }
    if (apply) {
        clipClock.observeRemote(update.clock);
        currentClipClock = update.clock;
        currentClipOrigin = ClipOrigin::Client;
        currentClipStatus = static_cast<uint8_t>(ClipStatus::Applied);
        std::lock_guard lk(clip.m);
        clip.incoming.push_back({update.clock, update.mode,
                                 std::string(reinterpret_cast<const char*>(update.data.data()), update.data.size())});
        while (clip.incoming.size() > 4)
            clip.incoming.pop_front();
        remoteflash::log::info("clipboard: received clock %llu mode %u (%zu bytes)\n",
                               static_cast<unsigned long long>(update.clock), update.mode, update.data.size());
        return;  // ClipResult follows after the OS write
    }
    queueClipResult(update.clock, status);
}

void HostNetwork::queueClipResult(uint64_t clock, ClipStatus status) {
    if (!activePath)
        return;
    uint8_t m[32];
    const size_t n = buildClipResult(m, clock, status);
    if (n)
        activePath->ch.rtx.queue({m, n});
}

void HostNetwork::pumpClipboard(HostPath& p) {
    if (&p != activePath)
        return;
    const uint32_t eff = effective();
    for (;;) {
        LocalClip item;
        {
            std::lock_guard lk(clip.m);
            if (clip.outgoing.empty())
                break;
            item = std::move(clip.outgoing.front());
            clip.outgoing.pop_front();
        }
        if (!(eff & kCapClipFromHost))
            continue;  // local authorization off: no version ever leaves
        const uint64_t clock = clipClock.publish();
        currentClipClock = clock;
        currentClipOrigin = ClipOrigin::Host;
        currentClipStatus = static_cast<uint8_t>(ClipStatus::Applied);
        std::vector<uint8_t> m(1 + kAllowAuthSize + 8 + 1 + item.utf8.size());
        const AllowAuth auth{hostAllowRev, clientAuthz.revision()};
        const size_t n = buildClipUpdate(m, auth, clock, static_cast<ClipMode>(item.mode),
                                         {reinterpret_cast<const uint8_t*>(item.utf8.data()), item.utf8.size()});
        if (n)
            p.ch.rtx.queue(std::span<const uint8_t>(m.data(), n));
    }
    for (;;) {
        ClipApplyResult result;
        {
            std::lock_guard lk(clip.m);
            if (clip.results.empty())
                break;
            result = clip.results.front();
            clip.results.pop_front();
        }
        uint8_t m[32];
        const size_t n = buildClipResult(m, result.clock, static_cast<ClipStatus>(result.status));
        if (n)
            p.ch.rtx.queue({m, n});
    }
}
