#include "stream_client.h"

#include <algorithm>

#include <unknwn.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
}

#include "remoteflash/clock.h"
#include "remoteflash/crypto.h"
#include "remoteflash/protocol.h"
#include "remoteflash/relay_protocol.h"
#include "remoteflash/reliable.h"
#include "remoteflash/replay_window.h"

namespace remoteflash {

bool StreamClient::start(const std::string& host, uint16_t port, std::string pin, std::function<void()> onFrame,
                         const std::string& relay, const std::string& id, bool forceRelay) {
    forceRelay_ = forceRelay;
    stop();
    idMode_ = !id.empty();
    deviceId_ = id;
    if (pin.empty() || !cryptoInit() || !sock_.open(0)) {
        std::fprintf(stderr, "client: invalid PIN or crypto/socket initialization failed\n");
        return false;
    }
    // ID mode rendezvous purely through the relay; there is no direct address.
    std::optional<Endpoint> ep;
    if (!idMode_) {
        ep = Endpoint::resolve(host, port);
        if (!ep) {
            std::fprintf(stderr, "client: cannot resolve %s:%u\n", host.c_str(), port);
            return false;
        }
        if (ep->ip == 0xFFFFFFFFu) {
            std::fprintf(stderr, "client: broadcast discovery was removed; specify a host address\n");
            return false;
        }
    }
    relayEnabled_ = false;
    if (!relay.empty()) {
        std::string relayHost = relay;
        uint16_t relayPort = remoteflash::relay::kDefaultPort;
        if (const auto colon = relayHost.rfind(':'); colon != std::string::npos) {
            relayPort = static_cast<uint16_t>(std::atoi(relayHost.c_str() + colon + 1));
            relayHost.resize(colon);
        }
        const auto rep = Endpoint::resolve(relayHost, relayPort);
        if (!rep) {
            std::fprintf(stderr, "client: cannot resolve master %s\n", relay.c_str());
            return false;
        }
        relayEp_ = *rep;
        relayEnabled_ = true;
    }
    if (forceRelay_ && !relayEnabled_) {
        std::fprintf(stderr, "client: forced relay mode requires a discovery server\n");
        return false;
    }
    if (idMode_ && !relayEnabled_) {
        std::fprintf(stderr, "client: connecting by device id requires a discovery server\n");
        return false;
    }
    host_ = ep.value_or(Endpoint{});
    pin_ = std::move(pin);
    onFrame_ = std::move(onFrame);
    run_ = true;
    net_ = std::thread(&StreamClient::netLoop, this);
    dec_ = std::thread(&StreamClient::decodeLoop, this);
    return true;
}

void StreamClient::stop() {
    if (!run_.exchange(false))
        return;
    queueCv_.notify_all();
    net_.join();
    dec_.join();
    sock_.close();
    queue_.clear();
    frames.take();
}

void StreamClient::setDevice(void* d3d11Device) {
    auto* unk = static_cast<IUnknown*>(d3d11Device);
    unk->AddRef();
    if (auto* old = static_cast<IUnknown*>(device_.exchange(d3d11Device)))
        old->Release();
    decoderNeedsKey_ = true;
}

void StreamClient::postMouseMove(float x, float y) {
    InputEvent e;
    e.type = InputType::MouseMove;
    e.x = static_cast<uint16_t>(std::clamp(x, 0.0f, 1.0f) * 65535.0f);
    e.y = static_cast<uint16_t>(std::clamp(y, 0.0f, 1.0f) * 65535.0f);
    std::lock_guard lk(inputMutex_);
    inputIn_.push_back(e);
}

void StreamClient::postMouseButton(int button, bool down, float x, float y) {
    InputEvent e;
    e.type = InputType::MouseButton;
    e.x = static_cast<uint16_t>(std::clamp(x, 0.0f, 1.0f) * 65535.0f);
    e.y = static_cast<uint16_t>(std::clamp(y, 0.0f, 1.0f) * 65535.0f);
    e.button = static_cast<uint8_t>(button);
    e.down = down ? 1 : 0;
    std::lock_guard lk(inputMutex_);
    inputIn_.push_back(e);
}

void StreamClient::postWheel(int deltaY) {
    InputEvent e;
    e.type = InputType::Wheel;
    e.wheel = static_cast<int16_t>(std::clamp(deltaY, -1200, 1200));
    std::lock_guard lk(inputMutex_);
    inputIn_.push_back(e);
}

void StreamClient::postKey(int scan, bool down) {
    InputEvent e;
    e.type = InputType::Key;
    e.scan = static_cast<uint16_t>(scan);
    e.down = down ? 1 : 0;
    std::lock_guard lk(inputMutex_);
    inputIn_.push_back(e);
}

void StreamClient::postClipboardText(std::string text) {
    if (text.empty() || text.size() > kClipboardMaxBytes)
        return;
    {
        std::lock_guard lk(cfgMutex_);
        if (!cfgClipboard_)
            return;  // user disabled clipboard sync for this session
    }
    std::lock_guard lk(clipMutex_);
    if (clipOut_.empty() || clipOut_.back() != text)
        clipOut_.push_back(std::move(text));
    while (clipOut_.size() > 4)
        clipOut_.pop_front();
}

void StreamClient::setSessionConfig(uint32_t bitrateCapMbps, int fpsCap, bool clipboardSync) {
    std::lock_guard lk(cfgMutex_);
    cfgBitrateMbps_ = bitrateCapMbps;
    cfgFps_ = fpsCap;
    cfgClipboard_ = clipboardSync;
    ++cfgGeneration_;
}

void StreamClient::sendFile(std::string path) {
    std::lock_guard lk(fileMutex_);
    fileQueue_.push_back(std::move(path));
    fileQueueCount.store(static_cast<uint32_t>(fileQueue_.size()));
}

std::string StreamClient::currentFileName() {
    std::lock_guard lk(fileMutex_);
    return fileActiveName_;
}

std::optional<std::string> StreamClient::fetchClipboardText() {
    std::lock_guard lk(clipMutex_);
    auto out = std::move(clipIn_);
    clipIn_.reset();
    return out;
}

void StreamClient::netLoop() {
    // Test hook: REMOTEFLASH_DROP_PERCENT=5 drops 5% of video packets.
    const int dropPercent = [] {
        const char* v = std::getenv("REMOTEFLASH_DROP_PERCENT");
        return v ? std::atoi(v) : 0;
    }();
    unsigned dropState = 1;
    Reassembler reassembler;
    std::vector<CompleteFrame> complete;
    std::optional<uint16_t> session;
    uint64_t nextVideoSeq = 0;
    uint8_t buf[kMaxDatagram + 64];
    uint8_t plain[kMaxDatagram + 64];
    uint64_t seq = 0, lastHelloUs = 0, lastKeyReqUs = 0, lastPingUs = 0;
    int64_t bestRttUs = std::numeric_limits<int64_t>::max();
    uint64_t feedbackWindowStartUs = nowUs();
    uint64_t feedbackReceived = 0, feedbackLost = 0, feedbackLossBase = 0;
    unsigned pongSamples = 0;

    KeyPair keyPair;
    generateKeyPair(keyPair);
    SessionKeys keys;
    bool encrypted = false;
    ReplayWindow controlReplay, videoReplay;
    uint64_t lastValidUs = nowUs();

    // Reliable control layer: carries clipboard text today, file transfer
    // later. Tx/Rx live on the net thread; the UI thread hands clipboard
    // texts in and out through mutex-protected queues.
    ReliableTx rtx;
    ReliableRx rrx;
    uint64_t lastReliableSweepUs = 0;
    bool reliableWasEncrypted = false;
    uint64_t cfgSentGeneration = 0;

    // File upload state machine, net thread only. Files go one at a time;
    // the meta message must be acked before chunks flow because reliable
    // messages complete out of order and the receiver would have nowhere to
    // put a chunk whose file it does not know yet.
    struct FileSend {
        std::ifstream in;
        uint32_t fileId = 0;
        uint64_t size = 0;
        uint32_t chunkCount = 0;
        uint32_t nextChunk = 0;
        uint32_t metaMsgId = 0;
        bool metaAcked = false;
        uint64_t bytesAcked = 0;
        std::unordered_map<uint32_t, uint32_t> msgChunk;  // reliable msg id -> chunk index
    };
    std::optional<FileSend> fileSend;
    uint32_t nextFileId = 1;

    // Path selection: try the direct route first, then fall back to the relay.
    enum class PathMode { Direct, LookupWait, Relay };
    PathMode pathMode = (idMode_ || forceRelay_) ? PathMode::LookupWait : PathMode::Direct;
    uint64_t directStartUs = nowUs();
    uint64_t lookupSentUs = 0;  // 0: a wait that has already expired, so the first lookup goes out immediately

    // Hole punching: once the relay tells us the host public endpoint, hellos
    // go both relayed and direct. Valid traffic on the direct path upgrades the
    // session; if the punch never lands (symmetric NAT) nothing changes.
    std::optional<Endpoint> hostDirectEp;
    uint64_t punchUntilUs = 0;

    // Token-bound forwarding: the master mints a pairing token at lookup time
    // and tells us which forwarder carries the traffic. We present the token
    // in Bind datagrams alongside the hellos; the forwarder pairs the first
    // two endpoints presenting the same token. Once the encrypted traffic
    // flows it keeps the binding alive by itself, but re-binding is cheap and
    // covers forwarder restarts mid-session.
    std::optional<Endpoint> forwarderEp;
    uint8_t pairToken[remoteflash::relay::kTokenSize] = {};
    uint64_t lastBindUs = 0;

    auto resetHandshake = [&] {
        encrypted = false;
        keys = {};
        generateKeyPair(keyPair);
        reassembler = Reassembler();
        session.reset();
        nextVideoSeq = 0;
        controlReplay.reset();
        videoReplay.reset();
        inputPending_.clear();
        decoderNeedsKey_ = true;
        stats.rttUs = -1;
        bestRttUs = std::numeric_limits<int64_t>::max();
        pongSamples = 0;
        lastValidUs = nowUs();
    };

    auto sendPayload = [&](std::span<const uint8_t> payload, std::optional<Endpoint> to = std::nullopt) {
        const Endpoint target = to.value_or(host_);
        uint8_t plainOut[1024];
        ByteWriter w(plainOut);
        write(w, PacketHeader{Channel::Control, 0, 0, seq++});
        w.putBytes(payload);
        if (!w.ok())
            return false;
        if (!encrypted)
            return sock_.sendTo(target, {plainOut, w.size()});
        uint8_t encryptedOut[1100];
        const size_t n = encryptDatagram(encryptedOut, {plainOut, w.size()}, keys.tx);
        return n != 0 && sock_.sendTo(target, {encryptedOut, n});
    };
    auto sendMessage = [&](const auto& msg, std::optional<Endpoint> to = std::nullopt) {
        uint8_t payload[256];
        ByteWriter w(payload);
        write(w, msg);
        return w.ok() && sendPayload({payload, w.size()}, to);
    };

    // Test hook: REMOTEFLASH_TEST_SEND_FILE=path queues one upload at startup.
    if (const char* testFile = std::getenv("REMOTEFLASH_TEST_SEND_FILE")) {
        std::lock_guard lk(fileMutex_);
        fileQueue_.push_back(testFile);
    }

    while (run_) {
        if (decoderNeedsKey_.exchange(false)) {
            // Whatever is still queued continues a chain the decoder has lost.
            std::lock_guard lk(queueMutex_);
            queue_.clear();
            reassembler.reset();
        }

        const uint64_t now = nowUs();
        // A host restart means a new key pair. If authenticated traffic stops
        // authenticating/decrypting entirely, fall back to the plaintext Hello.
        if (encrypted && now - lastValidUs > 4'000'000)
            resetHandshake();
        if (!encrypted) {
            // Never replay pre-connection input after the secure channel comes
            // up; it may contain secrets typed into the wrong window.
            std::lock_guard lk(inputMutex_);
            inputIn_.clear();
        }

        // Relay fallback: a direct path that stays unauthenticated for a few
        // seconds almost certainly cannot traverse the NAT. Look the PIN up at
        // the relay; on success every further datagram simply goes there.
        if (relayEnabled_ && !encrypted) {
            const bool directExpired = pathMode == PathMode::Direct && now - directStartUs >= 4'000'000;
            const bool lookupExpired = pathMode == PathMode::LookupWait && now - lookupSentUs >= 2'000'000;
            if ((idMode_ && lookupExpired) || (!idMode_ && directExpired)) {
                uint8_t msg[24];
                const size_t sz = idMode_ ? remoteflash::relay::writeLookupId(msg, deviceId_.c_str())
                                          : remoteflash::relay::writeLookupPin(msg, pin_.c_str());
                sock_.sendTo(relayEp_, {msg, sz});
                lookupSentUs = now;
                pathMode = PathMode::LookupWait;
                if (!idMode_)
                    std::fprintf(stderr, "client: direct path silent, looking up PIN at master\n");
                else
                    std::fprintf(stderr, "client: looking up device id at master\n");
            } else if (!idMode_ && lookupExpired) {
                pathMode = PathMode::Direct;
                directStartUs = now;
            }
        }

        const bool needKey = reassembler.needKeyFrame();
        // Key frame requests are throttled to the larger of 250 ms and two
        // RTTs: asking faster only multiplies the key frame flood on links
        // that are already congested, which is what created the stall in the
        // first place. The host applies its own cooldown on top of this.
        const int64_t rttForKey = stats.rttUs.load();
        const uint64_t keyReqIntervalUs =
            static_cast<uint64_t>(std::max<int64_t>(250'000, rttForKey > 0 ? 2 * rttForKey : 250'000));
        if (now - lastHelloUs >= 500'000 || (needKey && now - lastKeyReqUs >= keyReqIntervalUs)) {
            Hello h;
            h.flags |= kHelloHasKey;
            h.publicKey = keyPair.publicKey;
            if (needKey)
                h.flags |= kHelloRequestKeyFrame;
            if (const auto last = reassembler.lastDelivered()) {
                h.flags |= kHelloHasLastFrame;
                h.lastFrameId = *last;
            }
            sendMessage(h);
            if (hostDirectEp && now < punchUntilUs && *hostDirectEp != host_)
                sendMessage(h, *hostDirectEp);
            if (forwarderEp && host_ == *forwarderEp && now - lastBindUs >= 1'000'000) {
                uint8_t bind[24];
                const size_t bn = remoteflash::relay::writeBind(bind, pairToken);
                sock_.sendTo(*forwarderEp, {bind, bn});
                lastBindUs = now;
            }
            lastHelloUs = now;
            if (needKey)
                lastKeyReqUs = now;
        }
        if (encrypted && now - lastPingUs >= 1'000'000) {
            sendMessage(Ping{now});
            lastPingUs = now;
        }
        if (encrypted && now - feedbackWindowStartUs >= 500'000) {
            Feedback f;
            f.windowMs = static_cast<uint32_t>((now - feedbackWindowStartUs) / 1000);
            f.packetsReceived = static_cast<uint32_t>(feedbackReceived);
            f.packetsLost = static_cast<uint32_t>(feedbackLost);
            const uint64_t losses = reassembler.lossEvents();
            f.framesLost = static_cast<uint32_t>(losses - feedbackLossBase);
            const int64_t rtt = stats.rttUs.load();
            f.rttUs = rtt > 0 ? static_cast<uint32_t>(rtt) : 0;
            // Clock-offset estimation needs a few low-noise RTT samples. Until
            // then report latency as unknown rather than as a fake congestion spike.
            f.latencyUs = pongSamples >= 3 ? static_cast<uint32_t>(stats.currentDecodedLatencyUs.load()) : 0;
            sendMessage(f);
            feedbackWindowStartUs = now;
            feedbackReceived = feedbackLost = 0;
            feedbackLossBase = losses;
        }

        if (encrypted && !reliableWasEncrypted) {
            // A fresh session must not inherit retransmissions or
            // half-received messages from the previous one. The host loses
            // any session config along with the session, so force a resend.
            rtx.reset();
            rrx.reset();
            cfgSentGeneration = 0;
        }
        reliableWasEncrypted = encrypted;
        if (encrypted) {
            // Reliable control traffic: drain queued clipboard texts into the
            // layer, then emit whatever fragments are due (initial bursts and
            // retransmissions of what the peer has not acked yet).
            {
                std::lock_guard lk(clipMutex_);
                while (!clipOut_.empty()) {
                    const std::string& text = clipOut_.front();
                    std::vector<uint8_t> blob(1 + text.size());
                    blob[0] = static_cast<uint8_t>(ReliableApp::ClipboardText);
                    std::memcpy(blob.data() + 1, text.data(), text.size());
                    if (rtx.queue(blob))
                        clipOut_.pop_front();
                    else
                        clipOut_.clear();  // layer full or oversized: drop rather than stall input
                }
            }
            // Session configuration: send when it changed since the last send.
            {
                uint32_t mbps;
                int fps;
                bool clip;
                uint64_t gen;
                {
                    std::lock_guard lk(cfgMutex_);
                    mbps = cfgBitrateMbps_;
                    fps = cfgFps_;
                    clip = cfgClipboard_;
                    gen = cfgGeneration_;
                }
                if (gen != cfgSentGeneration && gen != 0) {
                    std::vector<uint8_t> msg(8);
                    msg[0] = static_cast<uint8_t>(ReliableApp::SessionConfig);
                    std::memcpy(msg.data() + 1, &mbps, 4);
                    const uint16_t f16 = static_cast<uint16_t>(fps);
                    std::memcpy(msg.data() + 5, &f16, 2);
                    msg[7] = clip ? 1 : 0;
                    if (rtx.queue(msg))
                        cfgSentGeneration = gen;
                }
            }

            // File transfer pump.
            if (!fileSend) {
                std::string next;
                {
                    std::lock_guard lk(fileMutex_);
                    if (!fileQueue_.empty()) {
                        next = std::move(fileQueue_.front());
                        fileQueue_.pop_front();
                        fileQueueCount.store(static_cast<uint32_t>(fileQueue_.size()));
                    }
                }
                if (!next.empty()) {
                    std::ifstream in(next, std::ios::binary | std::ios::ate);
                    if (in) {
                        const uint64_t size = static_cast<uint64_t>(in.tellg());
                        FileSend fs;
                        fs.in = std::move(in);
                        fs.in.seekg(0);
                        fs.fileId = nextFileId++;
                        fs.size = size;
                        fs.chunkCount = size == 0 ? 0 : static_cast<uint32_t>((size + kFileChunkSize - 1) / kFileChunkSize);
                        // FileMeta: tag fileId(4) chunkCount(4) fileSize(8) nameLen(2) name
                        const std::string name = std::filesystem::path(next).filename().string();
                        const uint16_t nameLen = static_cast<uint16_t>(std::min(name.size(), kFileMetaMaxName));
                        std::vector<uint8_t> meta(1 + 18 + nameLen);
                        meta[0] = static_cast<uint8_t>(ReliableApp::FileMeta);
                        std::memcpy(meta.data() + 1, &fs.fileId, 4);
                        std::memcpy(meta.data() + 5, &fs.chunkCount, 4);
                        std::memcpy(meta.data() + 9, &fs.size, 8);
                        std::memcpy(meta.data() + 17, &nameLen, 2);
                        std::memcpy(meta.data() + 19, name.data(), nameLen);
                        if (const auto id = rtx.queue(meta)) {
                            fs.metaMsgId = *id;
                            {
                                std::lock_guard lk(fileMutex_);
                                fileActiveName_ = name;
                            }
                            fileBytesDone.store(0);
                            fileBytesTotal.store(size);
                            std::fprintf(stderr, "file transfer: sending %s (%llu bytes, %u chunks)\n", name.c_str(),
                                         static_cast<unsigned long long>(size), fs.chunkCount);
                            fileSend = std::move(fs);
                        }
                    } else
                        std::fprintf(stderr, "file transfer: cannot open %s, skipped\n", next.c_str());
                }
            }
            if (fileSend && fileSend->metaAcked) {
                while (fileSend->nextChunk < fileSend->chunkCount && rtx.inFlight() < 6) {
                    const uint32_t idx = fileSend->nextChunk;
                    const size_t len = idx == fileSend->chunkCount - 1
                                           ? static_cast<size_t>(fileSend->size - static_cast<uint64_t>(idx) * kFileChunkSize)
                                           : kFileChunkSize;
                    std::vector<uint8_t> msg(1 + 8 + len);
                    msg[0] = static_cast<uint8_t>(ReliableApp::FileChunk);
                    std::memcpy(msg.data() + 1, &fileSend->fileId, 4);
                    std::memcpy(msg.data() + 5, &idx, 4);
                    fileSend->in.seekg(static_cast<std::streamoff>(static_cast<uint64_t>(idx) * kFileChunkSize));
                    fileSend->in.read(reinterpret_cast<char*>(msg.data() + 9), static_cast<std::streamsize>(len));
                    if (static_cast<size_t>(fileSend->in.gcount()) != len)
                        break;  // file shrank under us; completion never fires and the transfer stalls out
                    if (const auto id = rtx.queue(msg)) {
                        fileSend->msgChunk[*id] = idx;
                        ++fileSend->nextChunk;
                    } else
                        break;
                }
                if (fileSend->nextChunk == fileSend->chunkCount && fileSend->msgChunk.empty()) {
                    std::fprintf(stderr, "file transfer: upload complete\n");
                    fileSend.reset();
                    {
                        std::lock_guard lk(fileMutex_);
                        fileActiveName_.clear();
                    }
                    fileBytesDone.store(0);
                    fileBytesTotal.store(0);
                }
            }
            rtx.poll(now, stats.rttUs.load(), [&](uint32_t id, uint16_t idx, uint16_t count, std::span<const uint8_t> payload) {
                uint8_t frag[1024];
                const size_t fn = writeReliableChunk(frag, id, idx, count, payload);
                if (fn)
                    sendPayload({frag, fn});
            });
            if (now - lastReliableSweepUs > 5'000'000) {
                lastReliableSweepUs = now;
                rrx.sweep(now);
            }

            // Give up on frames that even a retransmit cannot save anymore, and
            // ask for the missing fragments of the frames we are waiting for.
            {
                const int64_t rtt = stats.rttUs.load();
                const uint64_t rttHint = rtt > 0 ? static_cast<uint64_t>(rtt) : 10'000;
                const uint64_t frameTimeoutUs = std::clamp<uint64_t>(rttHint + 15'000, 20'000, 80'000);
                const uint64_t t = nowUs();
                reassembler.expire(t, frameTimeoutUs);
                stats.lossEvents = reassembler.lossEvents();
                std::vector<NackRequest> nacks;
                reassembler.collectNacks(t, rttHint, nacks);
                for (const auto& req : nacks) {
                    uint8_t payload[256];
                    ByteWriter w(payload);
                    write(w, Nack{req.frameId, req.fragCount, req.bitmap});
                    if (w.ok() && sendPayload({payload, w.size()}))
                        ++stats.nacksSent;
                }
            }

            // Input events: mouse moves go out once (a newer one replaces them),
            // everything else rides along three times instead of waiting for a
            // retransmit round trip.
            {
                {
                    std::lock_guard lk(inputMutex_);
                    while (!inputIn_.empty()) {
                        InputEvent e = inputIn_.front();
                        inputIn_.pop_front();
                        e.id = nextInputId_++;
                        bool merged = false;
                        if (e.type == InputType::MouseMove) {
                            for (auto it = inputPending_.rbegin(); it != inputPending_.rend(); ++it) {
                                if (it->ev.type == InputType::MouseMove && it->sends == 0) {
                                    it->ev = e;
                                    merged = true;
                                    break;
                                }
                            }
                        }
                        if (!merged)
                            inputPending_.push_back({e, 0});
                    }
                }
                uint8_t payload[640];
                ByteWriter w(payload);
                w.put(static_cast<uint8_t>(ControlType::Input));
                const size_t countPos = w.size();
                w.put(static_cast<uint8_t>(0));
                size_t count = 0;
                for (auto& p : inputPending_) {
                    const int limit = p.ev.type == InputType::MouseMove ? 1 : 3;
                    if (p.sends >= limit)
                        continue;
                    if (count >= 40)
                        break;
                    writeEvent(w, p.ev);
                    ++p.sends;
                    ++count;
                }
                if (count) {
                    payload[countPos] = static_cast<uint8_t>(count);
                    if (w.ok())
                        sendPayload({payload, w.size()});
                }
                while (!inputPending_.empty()) {
                    const auto& p = inputPending_.front();
                    if (p.sends < (p.ev.type == InputType::MouseMove ? 1 : 3))
                        break;
                    inputPending_.pop_front();
                }
                if (inputPending_.size() > 64)
                    inputPending_.erase(inputPending_.begin(), inputPending_.end() - 64);
            }
        }

        Endpoint from;
        const int n = sock_.recvFrom(from, buf, 5);
        // Relay control replies are plaintext pairing hints, not remoteflash
        // traffic; intercept them before the datagram size gate.
        if (relayEnabled_ && n >= static_cast<int>(remoteflash::relay::kHeaderSize) + 1 && from == relayEp_ &&
            remoteflash::relay::isControl(buf, static_cast<size_t>(n))) {
            if (!forceRelay_ && static_cast<remoteflash::relay::Type>(buf[4]) == remoteflash::relay::Type::PeerInfo &&
                n >= static_cast<int>(remoteflash::relay::kPeerInfoSize)) {
                Endpoint ep;
                std::memcpy(&ep.ip, buf + 5, 4);
                ep.port = static_cast<uint16_t>((buf[9] << 8) | buf[10]);
                hostDirectEp = ep;
                punchUntilUs = nowUs() + 15'000'000;
                std::fprintf(stderr, "client: hole punching towards %s\n", ep.toString().c_str());
            } else if (static_cast<remoteflash::relay::Type>(buf[4]) == remoteflash::relay::Type::LookupReply) {
                const auto status = static_cast<remoteflash::relay::Status>(buf[5]);
                if (status == remoteflash::relay::Status::Ok && n >= static_cast<int>(remoteflash::relay::kLookupReplyOkSize)) {
                    Endpoint fwd;
                    std::memcpy(&fwd.ip, buf + 6 + remoteflash::relay::kTokenSize, 4);
                    fwd.port = static_cast<uint16_t>((buf[6 + remoteflash::relay::kTokenSize + 4] << 8) |
                                                     buf[6 + remoteflash::relay::kTokenSize + 5]);
                    std::memcpy(pairToken, buf + 6, remoteflash::relay::kTokenSize);
                    forwarderEp = fwd;
                    lastBindUs = 0;  // bind immediately on the next hello
                    if (pathMode != PathMode::Relay || host_ != fwd) {
                        host_ = fwd;
                        pathMode = PathMode::Relay;
                        std::fprintf(stderr, "client: paired through forwarder %s\n", fwd.toString().c_str());
                    }
                } else if (pathMode == PathMode::LookupWait) {
                    pathMode = PathMode::Direct;
                    directStartUs = nowUs();
                }
            }
            continue;
        }
        if (n < static_cast<int>(kPacketHeaderSize))
            continue;

        if (!encrypted) {
            constexpr int kKeyReplySize = static_cast<int>(kPacketHeaderSize) + 1 + 2 * kHandshakeKeySize;
            const bool fromKnown = from == host_ || (hostDirectEp && from == *hostDirectEp);
            if (!fromKnown || n != kKeyReplySize)
                continue;
            ByteReader r({buf, static_cast<size_t>(n)});
            const PacketHeader ph = readPacketHeader(r);
            if (!r.ok() || ph.channel != Channel::Control ||
                static_cast<ControlType>(r.get<uint8_t>()) != ControlType::KeyReply)
                continue;
            const KeyReply reply = readKeyReply(r);
            if (!r.ok() || !r.rest().empty() || reply.clientPublicKey != keyPair.publicKey)
                continue;
            if (!deriveClientSessionKeys(keys, keyPair, reply.serverPublicKey, pin_))
                continue;
            if (hostDirectEp && from == *hostDirectEp && host_ != from) {
                host_ = from;
                std::fprintf(stderr, "client: upgraded to direct P2P path\n");
            }
            encrypted = true;
            lastValidUs = nowUs();
            reassembler = Reassembler();
            session.reset();
            nextVideoSeq = 0;
            controlReplay.reset();
            videoReplay.reset();
            decoderNeedsKey_ = true;
            continue;
        }

        if (from != host_ && !(hostDirectEp && from == *hostDirectEp))
            continue;
        const size_t plainLen = decryptDatagram(plain, {buf, static_cast<size_t>(n)}, keys.rx);
        if (!plainLen)
            continue;
        if (from != host_) {
            // AEAD-valid traffic on the punched path proves the direct route:
            // only the real host can produce it, so adopt the endpoint.
            host_ = from;
            std::fprintf(stderr, "client: upgraded to direct P2P path\n");
        }
        lastValidUs = nowUs();

        ByteReader r({plain, plainLen});
        const PacketHeader ph = readPacketHeader(r);
        if (!r.ok())
            continue;
        if ((ph.channel == Channel::Control && !controlReplay.accept(ph.seq)) ||
            (ph.channel == Channel::Video && !videoReplay.accept(ph.seq)))
            continue;

        if (ph.channel == Channel::Video) {
            const VideoHeader vh = readVideoHeader(r);
            if (!r.ok())
                continue;
            if (session != ph.session) {
                // The host restarted: its frame ids start over.
                session = ph.session;
                reassembler = Reassembler();
                nextVideoSeq = ph.seq;
            }
            if (ph.seq > nextVideoSeq) {
                const uint64_t gap = ph.seq - nextVideoSeq;
                stats.packetsLost += gap;
                feedbackLost += gap;
            }
            nextVideoSeq = std::max(nextVideoSeq, ph.seq + 1);
            dropState = dropState * 1103515245 + 12345;
            if (dropPercent && int((dropState >> 16) % 100) < dropPercent)
                continue;
            ++feedbackReceived;
            stats.bytes += static_cast<uint64_t>(n);
            reassembler.push(vh, r.rest(), nowUs(), complete);
            stats.lossEvents = reassembler.lossEvents();
            if (complete.empty())
                continue;
            {
                std::lock_guard lk(queueMutex_);
                for (auto& f : complete) {
                    if (queue_.size() >= kMaxBacklog) {
                        queue_.clear();
                        reassembler.reset();
                        ++stats.backlogDrops;
                        break;
                    }
                    queue_.push_back(std::move(f));
                }
            }
            complete.clear();
            queueCv_.notify_one();
        } else if (ph.channel == Channel::Control) {
            switch (static_cast<ControlType>(r.get<uint8_t>())) {
            case ControlType::Pong: {
                const Pong p = readPong(r);
                if (!r.ok())
                    break;
                const uint64_t t = nowUs();
                const int64_t rtt = static_cast<int64_t>(t - p.clientTsUs);
                stats.rttUs = rtt;
                ++pongSamples;
                // Only samples near the minimum RTT give a trustworthy offset.
                // Unlike the previous slowly-rising acceptance bar, this does not
                // eventually accept congested samples and misinterpret queueing as
                // clock error; genuinely clean samples still track clock drift.
                bestRttUs = std::min(bestRttUs, rtt);
                if (rtt <= bestRttUs + std::max<int64_t>(1'000, bestRttUs / 4)) {
                    clockOffsetUs_ = static_cast<int64_t>(p.hostTsUs) - static_cast<int64_t>(p.clientTsUs + rtt / 2);
                }
                break;
            }
            case ControlType::CursorPos: {
                const CursorPos pos = readCursorPos(r);
                if (!r.ok())
                    break;
                stats.cursorX = pos.x;
                stats.cursorY = pos.y;
                stats.cursorVisible = pos.visible != 0;
                stats.cursorShape = pos.shape;
                break;
            }
            case ControlType::ReliableChunk: {
                const ReliableChunk chunk = readReliableChunk(r);
                if (!r.ok())
                    break;
                auto complete = rrx.onChunk(chunk.messageId, chunk.fragIndex, chunk.fragCount, chunk.payload, nowUs());
                // Ack immediately with the updated bitmap - even for duplicates
                // of completed messages, whose final acks may have been lost.
                uint8_t ack[32];
                const size_t an = writeReliableAck(ack, chunk.messageId, rrx.ackMask(chunk.messageId));
                if (an)
                    sendPayload({ack, an});
                if (complete && !complete->empty() &&
                    static_cast<ReliableApp>((*complete)[0]) == ReliableApp::ClipboardText) {
                    std::string text(reinterpret_cast<const char*>(complete->data() + 1), complete->size() - 1);
                    if (text.size() <= kClipboardMaxBytes) {
                        std::fprintf(stderr, "client: clipboard received %zu bytes from host\n", text.size());
                        std::lock_guard lk(clipMutex_);
                        clipIn_ = std::move(text);
                    }
                }
                break;
            }
            case ControlType::ReliableAck: {
                const uint32_t messageId = r.get<uint32_t>();
                const uint64_t bitmap = r.get<uint64_t>();
                if (!r.ok())
                    break;
                if (const auto done = rtx.onAck(messageId, bitmap); done && fileSend) {
                if (*done == fileSend->metaMsgId && !fileSend->metaAcked)
                    fileSend->metaAcked = true;
                else if (const auto it = fileSend->msgChunk.find(*done); it != fileSend->msgChunk.end()) {
                    const uint32_t idx = it->second;
                    const size_t len = idx == fileSend->chunkCount - 1
                                           ? static_cast<size_t>(fileSend->size - static_cast<uint64_t>(idx) * kFileChunkSize)
                                           : kFileChunkSize;
                    fileSend->bytesAcked += len;
                    fileBytesDone.store(fileSend->bytesAcked);
                    fileSend->msgChunk.erase(it);
                }
            }
                break;
            }
            default:
                break;
            }
        }
    }

    // Graceful disconnect: the host drops the session immediately instead of
    // waiting out the keepalive timeout, and - importantly - a reconnecting
    // client is not locked out by the previous session's encrypted state.
    if (encrypted) {
        for (int i = 0; i < 3; ++i)
            sendMessage(Bye{});
    }
}


void StreamClient::decodeLoop() {
    VideoDecoder decoder;
    void* decoderDevice = nullptr;

    while (run_) {
        CompleteFrame in;
        {
            std::unique_lock lk(queueMutex_);
            queueCv_.wait_for(lk, std::chrono::milliseconds(50), [&] { return !queue_.empty() || !run_; });
            if (!run_)
                break;
            if (queue_.empty())
                continue;
            in = std::move(queue_.front());
            queue_.pop_front();
        }

        void* device = device_.load();
        if (!device)
            continue;  // renderer not up yet; the stream restarts on a key frame
        if (!decoder.ready() || decoder.codec() != in.codec || decoderDevice != device) {
            if (in.type != FrameType::Key || !decoder.init(in.codec, device)) {
                decoderNeedsKey_ = true;
                continue;
            }
            decoderDevice = device;
        }

        const uint64_t t0 = nowUs();
        std::shared_ptr<DecodedFrame> out;
        if (!decoder.decode(in, out)) {
            decoder.close();
            decoderNeedsKey_ = true;
            continue;
        }
        if (!out)
            continue;
        const uint64_t t1 = nowUs();
        ++stats.framesDecoded;
        stats.videoWidth = out->frame->width;
        stats.videoHeight = out->frame->height;
        stats.decodeTimeUs += t1 - t0;
        const int64_t latency = static_cast<int64_t>(t1) - static_cast<int64_t>(toLocalUs(out->captureTsUs));
        const uint64_t latencyUs = static_cast<uint64_t>(std::max<int64_t>(latency, 0));
        stats.decodedLatencyUs += latencyUs;
        const uint64_t smooth = stats.currentDecodedLatencyUs.load();
        stats.currentDecodedLatencyUs = smooth ? (smooth * 7 + latencyUs) / 8 : latencyUs;
        frames.put(std::move(out));
        if (onFrame_)
            onFrame_();
    }

    decoder.close();
    if (auto* dev = static_cast<IUnknown*>(device_.exchange(nullptr)))
        dev->Release();
}

}  // namespace remoteflash
