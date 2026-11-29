#include "stream_client.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <unordered_map>
#include <vector>

#include "remoteflash/log.h"
#include "remoteflash/clock.h"
#include "remoteflash/crypto.h"
#include "remoteflash/known_hosts.h"
#include "remoteflash/nat_probe.h"
#include "remoteflash/protocol.h"
#include "remoteflash/relay_protocol.h"
#include "remoteflash/reliable.h"
#include "remoteflash/replay_window.h"

namespace remoteflash {

namespace {

std::string knownHostsPath(const std::string& stateDir) {
    if (!stateDir.empty())
        return stateDir + "/known_hosts";
    if (const char* appdata = std::getenv("APPDATA"))
        return std::string(appdata) + "\\remoteflash\\known_hosts";
    return {};
}


}  // namespace

void StreamClient::netLoop() {
    // DNS belongs to the network thread: start() must not block the caller on
    // a slow resolver. Retry while the session is alive; a broadcast address is
    // a configuration error and parks the thread instead of retrying forever.
    auto sleepSlices = [&](uint64_t ms) {
        for (uint64_t slept = 0; run_ && slept < ms; slept += 50)
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint64_t>(50, ms - slept)));
    };
    if (!idMode_) {
        std::string lastResolveError;
        for (;;) {
            if (!run_)
                return;
            if (const auto ep = Endpoint::resolve(hostName_, hostPort_)) {
                if (ep->ip == 0xFFFFFFFFu) {
                    remoteflash::log::error("client: broadcast discovery was removed; specify a host address\n");
                    while (run_)
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    return;
                }
                host_ = *ep;
                break;
            }
            if (lastResolveError != hostName_) {
                lastResolveError = hostName_;
                remoteflash::log::error("client: cannot resolve %s:%u\n", hostName_.c_str(), hostPort_);
            }
            sleepSlices(2000);
        }
    }
    if (!relaySpec_.empty()) {
        std::string relayHost = relaySpec_;
        uint16_t relayPort = remoteflash::relay::kDefaultPort;
        if (const auto colon = relayHost.rfind(':'); colon != std::string::npos) {
            relayPort = static_cast<uint16_t>(std::atoi(relayHost.c_str() + colon + 1));
            relayHost.resize(colon);
        }
        std::string lastResolveError;
        for (;;) {
            if (!run_)
                return;
            if (const auto ep = Endpoint::resolve(relayHost, relayPort)) {
                relayEp_ = *ep;
                break;
            }
            if (lastResolveError != relayHost) {
                lastResolveError = relayHost;
                remoteflash::log::error("client: cannot resolve master %s\n", relaySpec_.c_str());
            }
            sleepSlices(2000);
        }
    }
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
    bool validSinceHandshake = false;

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
        std::string name;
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

    auto queueFileMeta = [&](FileSend& fs) {
        std::vector<uint8_t> meta(1 + 18 + fs.name.size());
        meta[0] = static_cast<uint8_t>(ReliableApp::FileMeta);
        std::memcpy(meta.data() + 1, &fs.fileId, 4);
        std::memcpy(meta.data() + 5, &fs.chunkCount, 4);
        std::memcpy(meta.data() + 9, &fs.size, 8);
        const uint16_t nameLen = static_cast<uint16_t>(fs.name.size());
        std::memcpy(meta.data() + 17, &nameLen, 2);
        std::memcpy(meta.data() + 19, fs.name.data(), nameLen);
        if (const auto id = rtx.queue(meta)) {
            fs.metaMsgId = *id;
            return true;
        }
        return false;
    };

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
    uint64_t pairedAtUs = 0;

    // NAT behavior probe: classified once at startup against the master; only
    // a symmetric verdict changes behavior (the hellos still go out, but the
    // classification is reported to the host, which stops punching when both
    // sides are symmetric). Forced relay never punches, so skip probing.
    NatProbe natProbe;
    bool natTypeLogged = false;
    if (relayEnabled_ && !forceRelay_)
        natProbe.start(relayEp_, nowUs());

    // Host identity verification. In rendezvous mode the master normally
    // supplies the host long-term public key with the pairing; a TOFU pin is
    // enough on its own, so a zero-key/downgraded lookup cannot bypass the
    // mandatory KeyReply signature. A mismatch against the pin aborts the
    // connection: either the host was reinstalled or the key supply chain is
    // compromised, and silently continuing is the one wrong answer.
    const std::string knownHosts = knownHostsPath(stateDir_);
    const auto pinnedHostKey = idMode_ ? loadHostKeyPin(knownHosts, deviceId_) : std::optional<std::array<uint8_t, 32>>{};
    std::optional<std::array<uint8_t, 32>> expectedHostKey = pinnedHostKey;
    bool hostKeySaved = false;
    bool pinOnlyWarned = false;
    uint64_t lastVersionErrorUs = 0;

    auto resetHandshake = [&] {
        encrypted = false;
        pairedAtUs = nowUs();
        keys = {};
        generateKeyPair(keyPair);
        if (fileSend) {
            fileSend->metaAcked = false;
            fileSend->metaMsgId = 0;
            fileSend->nextChunk = 0;
            fileSend->bytesAcked = 0;
            fileSend->msgChunk.clear();
            fileBytesDone.store(0);
        }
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
        if (!encrypted) {
            sock_.send(target, {plainOut, w.size()});
            return true;
        }
        uint8_t encryptedOut[1100];
        const size_t n = encryptDatagram(encryptedOut, {plainOut, w.size()}, keys.tx);
        if (n == 0)
            return false;
        sock_.send(target, {encryptedOut, n});
        return true;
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

    // Packet processing runs on the socket's loop thread; everything it
    // touches (keys, reassembler, path state) is single-threaded there,
    // exactly as it was on the manual poll thread. This function itself only
    // parks: the frame keeps the state alive for the callbacks.
    auto handlePacket = [&](const Endpoint& from, const uint8_t* buf, size_t n) {
    if (relayEnabled_ && from.ip == relayEp_.ip && natProbe.feed(from, buf, n))
        return;
    // Punch datagrams arrive straight from the host. Normally their source is
    // the endpoint PeerInfo already told us; when the host sits behind a
    // symmetric NAT the master-observed endpoint is useless and the punch
    // source is the ONLY endpoint that works - adopt it. Restricted to the
    // same IP as the PeerInfo endpoint so random noise cannot redirect hellos;
    // worst case for a spoofed punch is hellos going nowhere.
    if (!forceRelay_ && idMode_ && hostDirectEp && n >= remoteflash::relay::kPunchSize &&
        remoteflash::relay::isControl(buf, n) &&
        static_cast<remoteflash::relay::Type>(buf[4]) == remoteflash::relay::Type::Punch) {
        if (from.ip == hostDirectEp->ip && from != *hostDirectEp) {
            hostDirectEp = from;
            punchUntilUs = nowUs() + 15'000'000;
            remoteflash::log::info("client: adopted punch source %s (symmetric host NAT)\n", from.toString().c_str());
        }
        return;
    }
    // Relay control replies are plaintext pairing hints, not remoteflash
    // traffic; intercept them before the datagram size gate.
    if (relayEnabled_ && n >= remoteflash::relay::kHeaderSize + 1 && from == relayEp_ &&
        remoteflash::relay::isControl(buf, n)) {
        if (!forceRelay_ && static_cast<remoteflash::relay::Type>(buf[4]) == remoteflash::relay::Type::PeerInfo &&
            n >= remoteflash::relay::kPeerInfoSize) {
            Endpoint ep;
            std::memcpy(&ep.ip, buf + 5, 4);
            ep.port = static_cast<uint16_t>((buf[9] << 8) | buf[10]);
            hostDirectEp = ep;
            punchUntilUs = nowUs() + 15'000'000;
            remoteflash::log::info("client: hole punching towards %s\n", ep.toString().c_str());
        } else if (static_cast<remoteflash::relay::Type>(buf[4]) == remoteflash::relay::Type::LookupReply) {
            const auto status = static_cast<remoteflash::relay::Status>(buf[5]);
            if (status == remoteflash::relay::Status::Ok && n >= remoteflash::relay::kLookupReplyOkSize) {
                Endpoint fwd;
                std::memcpy(&fwd.ip, buf + 6 + remoteflash::relay::kTokenSize, 4);
                fwd.port = static_cast<uint16_t>((buf[6 + remoteflash::relay::kTokenSize + 4] << 8) |
                                                 buf[6 + remoteflash::relay::kTokenSize + 5]);
                std::memcpy(pairToken, buf + 6, remoteflash::relay::kTokenSize);
                forwarderEp = fwd;
                lastBindUs = 0;  // bind immediately on the next hello
                std::optional<std::array<uint8_t, 32>> suppliedKey;
                if (n >= remoteflash::relay::kLookupReplyOkV2Size) {
                    std::array<uint8_t, 32> key{};
                    std::memcpy(key.data(), buf + 6 + remoteflash::relay::kTokenSize + 6, key.size());
                    static const std::array<uint8_t, 32> zero{};
                    if (key != zero)
                        suppliedKey = key;
                }
                if (decideHostKey(pinnedHostKey, suppliedKey, expectedHostKey) == HostKeyDecision::Refuse) {
                    remoteflash::log::error(
                        "client: host identity key CHANGED for id %s - reinstalled host or compromised "
                        "key supply; refusing to connect (delete %s to reset the pin)\n",
                        deviceId_.c_str(), knownHosts.c_str());
                    stats.failReason = kSessionFailHostKeyChanged;
                    run_ = false;
                    return;
                }
                if (!suppliedKey && pinnedHostKey && !pinOnlyWarned) {
                    pinOnlyWarned = true;
                    remoteflash::log::warn("master supplied no identity key; verifying against the pinned key\n");
                }
                pairedAtUs = nowUs();
                if (pathMode != PathMode::Relay || host_ != fwd) {
                    host_ = fwd;
                    pathMode = PathMode::Relay;
                    remoteflash::log::info("client: paired through forwarder %s\n", fwd.toString().c_str());
                }
            } else if (pathMode == PathMode::LookupWait) {
                pathMode = PathMode::Direct;
                directStartUs = nowUs();
            }
        }
        return;
    }
    if (n < kPacketHeaderSize)
        return;

    if (!encrypted) {
        constexpr size_t kKeyReplySize = static_cast<int>(kPacketHeaderSize) + 1 + 2 * kHandshakeKeySize + 1;
        const bool fromKnown = from == host_ || (hostDirectEp && from == *hostDirectEp);
        if (!fromKnown || (n != static_cast<size_t>(kKeyReplySize) &&
                           n != static_cast<size_t>(kKeyReplySize) + kHandshakeSignatureSize))
            return;
        ByteReader r({buf, n});
        const PacketHeader ph = readPacketHeader(r);
        if (!r.ok() || ph.channel != Channel::Control ||
            static_cast<ControlType>(r.get<uint8_t>()) != ControlType::KeyReply)
            return;
        const KeyReply reply = readKeyReply(r);
        if (!r.ok() || !r.rest().empty() || reply.clientPublicKey != keyPair.publicKey)
            return;
        if (reply.version != kProtocolVersion) {
            stats.failReason = kSessionFailVersionMismatch;
            const uint64_t now = nowUs();
            if (now - lastVersionErrorUs >= 5'000'000) {
                lastVersionErrorUs = now;
                remoteflash::log::error("protocol version mismatch: host v%u, client v%u - upgrade both endpoints\n",
                              reply.version, kProtocolVersion);
            }
            return;
        }
        if (expectedHostKey) {
            // Rendezvous mode: the master vouched for an identity key, so the
            // signature over the handshake transcript is mandatory. Anything
            // less is either a downgrade attempt or a misbehaving host.
            uint8_t transcript[kHandshakeTranscriptSize];
            buildHandshakeTranscript(transcript, reply);
            if (!reply.hasSignature ||
                !identityVerify(reply.signature.data(), {transcript, sizeof(transcript)}, expectedHostKey->data())) {
                stats.failReason = kSessionFailBadSignature;
                remoteflash::log::warn("client: rejected KeyReply with missing/invalid host signature\n");
                return;
            }
            if (!hostKeySaved) {
                hostKeySaved = true;
                saveHostKeyPin(knownHosts, deviceId_, *expectedHostKey);
            }
        }
        if (!deriveClientSessionKeys(keys, keyPair, reply.serverPublicKey, password_))
            return;
        if (hostDirectEp && from == *hostDirectEp && host_ != from) {
            host_ = from;
            remoteflash::log::info("client: upgraded to direct P2P path\n");
        }
        encrypted = true;
        lastValidUs = nowUs();
        validSinceHandshake = false;
        reassembler = Reassembler();
        session.reset();
        nextVideoSeq = 0;
        controlReplay.reset();
        videoReplay.reset();
        decoderNeedsKey_ = true;
        return;
    }

    if (from != host_ && !(hostDirectEp && from == *hostDirectEp))
        return;
    const size_t plainLen = decryptDatagram(plain, {buf, n}, keys.rx);
    if (!plainLen)
        return;
    if (from != host_) {
        // AEAD-valid traffic on the punched path proves the direct route:
        // only the real host can produce it, so adopt the endpoint.
        host_ = from;
        remoteflash::log::info("client: upgraded to direct P2P path\n");
    }
    lastValidUs = nowUs();
    validSinceHandshake = true;
    if (stats.failReason.load() != 0)
        stats.failReason = kSessionFailNone;

    ByteReader r({plain, plainLen});
    const PacketHeader ph = readPacketHeader(r);
    if (!r.ok())
        return;
    if ((ph.channel == Channel::Control && !controlReplay.accept(ph.seq)) ||
        (ph.channel == Channel::Video && !videoReplay.accept(ph.seq)))
        return;

    if (ph.channel == Channel::Video) {
        const VideoHeader vh = readVideoHeader(r);
        if (!r.ok())
            return;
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
            return;
        ++feedbackReceived;
        stats.bytes += static_cast<uint64_t>(n);
        reassembler.push(vh, r.rest(), nowUs(), complete);
        stats.lossEvents = reassembler.lossEvents();
        if (complete.empty())
            return;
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
        case ControlType::Bye: {
            remoteflash::log::info("client: host closed the session\n");
            resetHandshake();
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
            auto completeMessage = rrx.onChunk(chunk.messageId, chunk.fragIndex, chunk.fragCount, chunk.payload, nowUs());
            // Ack immediately with the updated bitmap - even for duplicates
            // of completed messages, whose final acks may have been lost.
            uint8_t ack[32];
            const size_t an = writeReliableAck(ack, chunk.messageId, rrx.ackMask(chunk.messageId));
            if (an)
                sendPayload({ack, an});
            if (completeMessage && !completeMessage->empty() &&
                static_cast<ReliableApp>((*completeMessage)[0]) == ReliableApp::ClipboardText) {
                std::string text(reinterpret_cast<const char*>(completeMessage->data() + 1), completeMessage->size() - 1);
                if (text.size() <= kClipboardMaxBytes) {
                    bool clipboardEnabled = true;
                    {
                        std::lock_guard lk(cfgMutex_);
                        clipboardEnabled = cfgClipboard_;
                    }
                    if (clipboardEnabled) {
                        remoteflash::log::info("client: clipboard received %zu bytes from host\n", text.size());
                        std::lock_guard lk(clipMutex_);
                        clipIn_ = std::move(text);
                    }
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
    };

    // The poll loop's housekeeping pass becomes a repeating loop-timer: same
    // logic, same order, finer cadence than the 5 ms receive timeout allowed.
    sock_.setHousekeeping([&] {
    if (decoderNeedsKey_.exchange(false)) {
        // Whatever is still queued continues a chain the decoder has lost.
        std::lock_guard lk(queueMutex_);
        queue_.clear();
        reassembler.reset();
    }

    const uint64_t now = nowUs();
    if (natProbe.started() && !natProbe.done()) {
        Endpoint dest[2];
        uint8_t probes[2][remoteflash::relay::kNatProbeSize];
        if (const int count = natProbe.poll(now, dest, probes)) {
            for (int i = 0; i < count; ++i)
                sock_.send(dest[i], {probes[i], remoteflash::relay::kNatProbeSize});
        }
    }
    if (natProbe.done() && !natTypeLogged) {
        natTypeLogged = true;
        remoteflash::log::info("client: nat type: %s\n", natTypeName(natProbe.type()));
    }
    // A host restart means a new key pair. If authenticated traffic stops
    // authenticating/decrypting entirely, fall back to the plaintext Hello.
    if (encrypted && now - lastValidUs > 4'000'000) {
        // Host answered the handshake but nothing ever decrypted: wrong password.
        if (!validSinceHandshake)
            stats.failReason = kSessionFailAuth;
        resetHandshake();
    }
    if (!encrypted) {
        // Never replay pre-connection input after the secure channel comes
        // up; it may contain secrets typed into the wrong window.
        std::lock_guard lk(inputMutex_);
        inputIn_.clear();
    }

    // Relay rendezvous is id-mode only: look the device id up at the master,
    // retrying until the pairing comes back. IP mode has no rendezvous at
    // all - the password never leaves the end-to-end channel, so there is no
    // lookup key the master could legitimately know.
    if (relayEnabled_ && idMode_ && !encrypted) {
        const bool lookupExpired = pathMode == PathMode::LookupWait && now - lookupSentUs >= 2'000'000;
        if (pathMode == PathMode::Relay && now - pairedAtUs > 5'000'000) {
            pathMode = PathMode::LookupWait;
            lookupSentUs = 0;  // re-lookup immediately; the PairOffer may have been lost
        }
        if (lookupExpired) {
            uint8_t msg[24];
            const size_t sz = remoteflash::relay::writeLookupId(msg, deviceId_.c_str());
            sock_.send(relayEp_, {msg, sz});
            lookupSentUs = now;
            remoteflash::log::info("client: looking up device id at master\n");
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
        h.flags |= kHelloHasKey | kHelloHasVersion;
        h.publicKey = keyPair.publicKey;
        h.version = kProtocolVersion;
        if (const uint8_t caps = codecCaps_.load()) {
            h.flags |= kHelloHasCodecCaps;
            h.codecCaps = caps;
        }
        if (natProbe.done() && natProbe.type() != NatType::Unknown) {
            h.flags |= kHelloHasNatType;
            h.natType = static_cast<uint8_t>(natProbe.type());
        }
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
            sock_.send(*forwarderEp, {bind, bn});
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
        bool clipboardEnabled = true;
        {
            std::lock_guard lk(cfgMutex_);
            clipboardEnabled = cfgClipboard_;
        }
        if (!clipboardEnabled) {
            rtx.discardPayloadTag(static_cast<uint8_t>(ReliableApp::ClipboardText));
            std::lock_guard lk(clipMutex_);
            clipOut_.clear();
        }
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
            while (!textOut_.empty()) {
                const std::string& text = textOut_.front();
                std::vector<uint8_t> blob(1 + text.size());
                blob[0] = static_cast<uint8_t>(ReliableApp::TextInput);
                std::memcpy(blob.data() + 1, text.data(), text.size());
                if (rtx.queue(blob)) {
                    textOut_.pop_front();
                } else {
                    textOut_.clear();  // same drop policy; keystrokes must never stall the layer
                }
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
                    fs.fileId = cryptoRandomUniform(std::numeric_limits<uint32_t>::max()) + 1;
                    fs.size = size;
                    fs.chunkCount = size == 0 ? 0 : static_cast<uint32_t>((size + kFileChunkSize - 1) / kFileChunkSize);
                    fs.name = std::filesystem::path(next).filename().string();
                    fs.name.resize(std::min(fs.name.size(), kFileMetaMaxName));
                    if (queueFileMeta(fs)) {
                        {
                            std::lock_guard lk(fileMutex_);
                            fileActiveName_ = fs.name;
                        }
                        fileBytesDone.store(0);
                        fileBytesTotal.store(size);
                        remoteflash::log::info("file transfer: sending %s (%llu bytes, %u chunks)\n", fs.name.c_str(),
                                     static_cast<unsigned long long>(size), fs.chunkCount);
                        fileSend = std::move(fs);
                    }
                } else
                    remoteflash::log::warn("file transfer: cannot open %s, skipped\n", next.c_str());
            }
        }
        if (fileSend && !fileSend->metaAcked && fileSend->metaMsgId == 0)
            queueFileMeta(*fileSend);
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
                remoteflash::log::info("file transfer: upload complete\n");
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

    }, 2);

    if (!sock_.open(0, handlePacket)) {
        remoteflash::log::error("client: cannot open UDP socket\n");
        stats.failReason = kSessionFailSocket;
        run_ = false;
        return;
    }
    while (run_)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

    // Graceful disconnect: the host drops the session immediately instead of
    // waiting out the keepalive timeout, and - importantly - a reconnecting
    // client is not locked out by the previous session's encrypted state.
    // The socket close flushes queued sends before tearing down, so the Bye
    // copies still go out.
    if (encrypted) {
        for (int i = 0; i < 3; ++i)
            sendMessage(Bye{});
    }
    sock_.close();
}


}  // namespace remoteflash
