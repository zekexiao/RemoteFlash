#include "host_network.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "clipboard_sync.h"
#include "cursor_shape.h"
#include "device_id.h"
#include "file_receiver.h"
#include "input_inject.h"
#include "passwords.h"
#include "utf8_conv.h"
#include "shared_state.h"
#include "remoteflash/auth_limiter.h"
#include "remoteflash/log.h"
#include "remoteflash/clock.h"
#include "remoteflash/nat_probe.h"
#include "remoteflash/packetizer.h"
#include "remoteflash/relay_protocol.h"
#include "remoteflash/reliable.h"
#include "remoteflash/replay_window.h"

void networkThread(UvSocket& sock, uint16_t hostPort, ClientState& state, SendStore& store, uint16_t session,
                   std::atomic<uint64_t>& videoSeq, RECT monRect, Passwords& passwords, std::optional<Endpoint> relayEp,
                   std::string deviceId, bool forceRelay, ClipboardState& clip, const HostIdentity& identity) {
    uint8_t plain[kMaxDatagram + 64];
    uint64_t seq = 0;
    std::deque<uint32_t> seenIds;
    std::unordered_set<uint32_t> seenSet;
    SessionKeys keys;
    KeyPair handshakeKeys;
    CryptoKey clientPublic{};
    bool haveKeys = false;
    bool handshakeEstablished = false;
    int handshakeTrialsLeft = 0;
    uint64_t handshakeStartedUs = 0;
    AuthLimiter authLimiter;
    uint64_t lastVersionWarnUs = 0;
    // Alternate session keys, one per additional valid password. A password
    // is a key derivation input rather than a verifier, so the only way to learn which
    // password a client used is to try decrypting with each. Candidates are
    // few (temp + at most one permanent), and only the first encrypted packet
    // of a session ever takes the fallback path.
    struct PasswordCandidate {
        SessionKeys keys;
        bool isTemp = false;
    };
    std::vector<PasswordCandidate> altKeys;
    bool sessionUsedTemp = false;
    ReplayWindow controlReplay;

    auto sendPayload = [&](const Endpoint& to, std::span<const uint8_t> payload, bool encrypt) {
        uint8_t plainOut[1024];
        ByteWriter w(plainOut);
        write(w, PacketHeader{Channel::Control, 0, 0, seq++});
        w.putBytes(payload);
        if (!w.ok())
            return false;
        if (!encrypt) {
            sock.send(to, {plainOut, w.size()});
            return true;
        }
        if (!haveKeys)
            return false;
        uint8_t encryptedOut[1100];
        const size_t n = encryptDatagram(encryptedOut, {plainOut, w.size()}, keys.tx);
        if (n == 0)
            return false;
        sock.send(to, {encryptedOut, n});
        return true;
    };
    auto sendMessage = [&](const Endpoint& to, const auto& msg, bool encrypt) {
        uint8_t payload[256];
        ByteWriter w(payload);
        write(w, msg);
        return w.ok() && sendPayload(to, {payload, w.size()}, encrypt);
    };
    // Token-bound forwarding: the master pushes a PairOffer when a client
    // pairs with us, carrying the pairing token and the forwarder that will
    // carry the traffic. We present the token in Bind datagrams until the
    // session traffic itself keeps the binding alive.
    std::optional<Endpoint> forwarderEp;
    uint8_t pairToken[remoteflash::relay::kTokenSize] = {};
    uint64_t pairOfferUs = 0, lastBindUs = 0;
    struct PendingPairOffer {
        uint8_t token[remoteflash::relay::kTokenSize] = {};
        Endpoint forwarder{};
        uint64_t receivedUs = 0;
    };
    std::optional<PendingPairOffer> pendingPairOffer;
    auto liveSession = [&] {
        std::lock_guard lk(state.m);
        return state.endpoint && state.encrypted;
    };
    auto applyPairOffer = [&](const uint8_t* token, const Endpoint& fwd) {
        std::memcpy(pairToken, token, remoteflash::relay::kTokenSize);
        forwarderEp = fwd;
        pairOfferUs = nowUs();
        lastBindUs = 0;  // bind immediately
        remoteflash::log::info("paired via forwarder %s\n", fwd.toString().c_str());
    };

    // NAT behavior probe: classify once at startup so punch traffic can be
    // skipped when it cannot possibly help. Forced relay never punches, so
    // probing is pointless there.
    NatProbe natProbe;
    bool natTypeLogged = false;
    if (relayEp && !forceRelay)
        natProbe.start(*relayEp, nowUs());

    auto updateHello = [&](const Hello& h, const Endpoint& from) {
        std::lock_guard lk(state.m);
        if (state.endpoint != from) {
            // Hole punching: during the transition hellos arrive both relayed
            // and direct. The direct path always wins; relayed hellos must not
            // steal the endpoint back.
            const bool fromRelay = forwarderEp && from == *forwarderEp;
            const bool haveDirect = state.endpoint && !(forwarderEp && *state.endpoint == *forwarderEp);
            if (!(fromRelay && haveDirect)) {
                remoteflash::log::info("client connected: %s\r\n", from.toString().c_str());
                remoteflash::log::event("state", "connected");
                state.endpoint = from;
                state.keyRequested = true;
            }
        }
        state.lastHelloUs = nowUs();
        if (h.flags & kHelloHasCodecCaps)
            state.codecCaps = h.codecCaps;
        if (h.flags & kHelloHasNatType)
            state.clientNatType = h.natType;
        state.keyRequested |= (h.flags & kHelloRequestKeyFrame) != 0;
        state.lastFrameId = (h.flags & kHelloHasLastFrame) ? std::optional(h.lastFrameId) : std::nullopt;
    };

    uint64_t lastCursorPollUs = 0, lastCursorSendUs = 0;
    uint16_t lastCursorX = 0, lastCursorY = 0;
    uint8_t lastCursorVisible = 0xff, lastCursorShape = 0xff;
    auto pollCursor = [&] {
        const uint64_t now = nowUs();
        if (now - lastCursorPollUs < 33'000)
            return;
        lastCursorPollUs = now;
        Endpoint target;
        bool encrypted = false;
        {
            std::lock_guard lk(state.m);
            if (state.endpoint && state.encrypted) {
                target = *state.endpoint;
                encrypted = true;
            }
        }
        if (!encrypted)
            return;
        CURSORINFO cursorInfo{};
        cursorInfo.cbSize = sizeof(cursorInfo);
        if (!GetCursorInfo(&cursorInfo))
            return;
        const POINT pt = cursorInfo.ptScreenPos;
        const LONG w = std::max<LONG>(1, monRect.right - monRect.left - 1);
        const LONG h = std::max<LONG>(1, monRect.bottom - monRect.top - 1);
        const bool inside = pt.x >= monRect.left && pt.x < monRect.right && pt.y >= monRect.top && pt.y < monRect.bottom;
        const bool showing = (cursorInfo.flags & CURSOR_SHOWING) != 0;
        const LONG lx = std::clamp<LONG>(pt.x - monRect.left, 0, w);
        const LONG ly = std::clamp<LONG>(pt.y - monRect.top, 0, h);
        CursorPos pos;
        pos.x = static_cast<uint16_t>(static_cast<int64_t>(lx) * 65535 / w);
        pos.y = static_cast<uint16_t>(static_cast<int64_t>(ly) * 65535 / h);
        pos.visible = inside && showing ? 1 : 0;
        pos.shape = systemCursorShape(cursorInfo.hCursor);
        const bool changed = pos.x != lastCursorX || pos.y != lastCursorY || pos.visible != lastCursorVisible ||
                             pos.shape != lastCursorShape;
        if (!changed && now - lastCursorSendUs < 500'000)
            return;
        if (sendMessage(target, pos, true)) {
            lastCursorX = pos.x;
            lastCursorY = pos.y;
            lastCursorVisible = pos.visible;
            lastCursorShape = pos.shape;
            lastCursorSendUs = now;
        }
    };

    // Relay registration heartbeats ride the same periodic-task pattern as the
    // cursor poller, and must go out on this socket: a separate socket would
    // create a NAT mapping the relay cannot use to reach back in.
    uint64_t lastRegisterUs = 0;
    int consecutiveCollisions = 0;
    bool relayRegisteredEventSent = false;
    uint64_t lastDailyCheckUs = 0;
    auto sendRegistration = [&] {
        const uint64_t now = nowUs();
        if (now - lastDailyCheckUs >= 60'000'000) {
            lastDailyCheckUs = now;
            if (const std::string rotated = passwords.rotateTempIfStale(); !rotated.empty()) {
                remoteflash::log::consoleOnly("access password: %s", rotated.c_str());
                remoteflash::log::event("password", rotated.c_str());
            }
        }
        if (!relayEp)
            return;
        if (now - lastRegisterUs < 10'000'000)
            return;
        lastRegisterUs = now;
        uint8_t msg[64];
        const size_t n = identity.valid ? remoteflash::relay::writeRegisterV2(msg, deviceId.c_str(), identity.pk)
                                        : remoteflash::relay::writeRegister(msg, deviceId.c_str());
        sock.send(*relayEp, {msg, n});
    };

    // Relay control messages are the only non-remoteflash datagrams arriving at
    // this socket. A collision means another live machine owns our id; brief
    // collisions after our own reboot resolve themselves once the stale entry
    // expires, so only a persistent conflict makes us pick a fresh id.
    std::optional<Endpoint> punchEp;
    uint64_t punchUntilUs = 0, lastPunchUs = 0;
    auto handleRelayControl = [&](const uint8_t* data, size_t n) {
        if (n >= remoteflash::relay::kPairOfferSize && static_cast<remoteflash::relay::Type>(data[4]) == remoteflash::relay::Type::PairOffer) {
            Endpoint fwd;
            std::memcpy(&fwd.ip, data + 5 + remoteflash::relay::kTokenSize, 4);
            fwd.port = static_cast<uint16_t>((data[5 + remoteflash::relay::kTokenSize + 4] << 8) |
                                             data[5 + remoteflash::relay::kTokenSize + 5]);
            if (liveSession()) {
                PendingPairOffer pending;
                std::memcpy(pending.token, data + 5, remoteflash::relay::kTokenSize);
                pending.forwarder = fwd;
                pending.receivedUs = nowUs();
                pendingPairOffer = pending;  // newest wins
            } else {
                applyPairOffer(data + 5, fwd);
            }
            return;
        }
        if (!forceRelay && n >= remoteflash::relay::kPeerInfoSize && static_cast<remoteflash::relay::Type>(data[4]) == remoteflash::relay::Type::PeerInfo) {
            if (liveSession())
                return;
            // The relay just paired us with a client: punch towards its public
            // endpoint for a while so its direct hellos can pass our NAT.
            Endpoint ep;
            std::memcpy(&ep.ip, data + 5, 4);
            ep.port = static_cast<uint16_t>((data[9] << 8) | data[10]);
            punchEp = ep;
            punchUntilUs = nowUs() + 10'000'000;
            lastPunchUs = 0;
            remoteflash::log::info("hole punching towards %s\n", ep.toString().c_str());
            return;
        }
        if (n < remoteflash::relay::kRegisterAckSize || static_cast<remoteflash::relay::Type>(data[4]) != remoteflash::relay::Type::RegisterAck)
            return;
        if (static_cast<remoteflash::relay::Status>(data[5]) == remoteflash::relay::Status::IdCollision) {
            if (++consecutiveCollisions >= 5) {
                deviceId = generateDeviceId();
                persistDeviceId(deviceId);
                consecutiveCollisions = 0;
                lastRegisterUs = 0;  // re-register immediately with the new id
                remoteflash::log::info("device id: %s (regenerated after collision)\n", deviceId.c_str());
                remoteflash::log::event("device-id", deviceId.c_str());
            }
        } else {
            consecutiveCollisions = 0;
            if (!relayRegisteredEventSent) {
                relayRegisteredEventSent = true;
                remoteflash::log::event("relay", "registered");
            }
        }
    };

    auto sendPunch = [&] {
        if (!punchEp)
            return;
        // Punching is hopeless only when both sides sit behind symmetric
        // NATs: neither endpoint the master observed is reachable, and even
        // punch-source adoption cannot help because the client's own mapping
        // is destination-dependent too. In every other combination the
        // traffic is cheap insurance, so keep punching.
        if (natProbe.done() && natProbe.type() == NatType::Symmetric) {
            std::lock_guard lk(state.m);
            if (state.clientNatType == static_cast<uint8_t>(NatType::Symmetric))
                return;
        }
        const uint64_t now = nowUs();
        if (now > punchUntilUs) {
            punchEp.reset();
            return;
        }
        if (now - lastPunchUs < 500'000)
            return;
        lastPunchUs = now;
        uint8_t msg[8];
        const size_t n = remoteflash::relay::writePunch(msg);
        sock.send(*punchEp, {msg, n});
    };

    // Bind rides the same periodic-task pattern: fresh for 30 s after each
    // pair offer, then kept up while the session endpoint is the forwarder
    // (cheap insurance against forwarder restarts mid-session).
    auto sendBind = [&] {
        if (!forwarderEp)
            return;
        const uint64_t now = nowUs();
        bool sessionRelayed = false;
        {
            std::lock_guard lk(state.m);
            sessionRelayed = state.endpoint && *state.endpoint == *forwarderEp;
        }
        if (now - pairOfferUs >= 30'000'000 && !sessionRelayed)
            return;
        if (now - lastBindUs < 2'000'000)
            return;
        lastBindUs = now;
        uint8_t msg[24];
        const size_t n = remoteflash::relay::writeBind(msg, pairToken);
        sock.send(*forwarderEp, {msg, n});
    };

    // Reliable control layer: clipboard texts today, file transfer later.
    ReliableTx rtx;
    ReliableRx rrx;
    uint64_t lastReliableSweepUs = 0;
    std::unordered_map<uint32_t, IncomingFile> files;

    bool wasEncrypted = false;
    auto resetReliableSession = [&] {
        rtx.reset();
        rrx.reset();
        g_shared.clipEnabled.store(false);
        std::lock_guard lk(clip.m);
        clip.outgoing.clear();
        clip.incoming.clear();
    };
    auto pumpReliable = [&] {
        bool encrypted = false;
        {
            std::lock_guard lk(state.m);
            encrypted = state.encrypted;
        }
        if (!encrypted) {
            if (wasEncrypted)
                resetReliableSession();
            wasEncrypted = false;
            return;
        }
        if (!wasEncrypted) {
            // The first decrypted packet may itself be SessionConfig, so only
            // reset transport state here; permission is reset before a new
            // plaintext handshake and on the encrypted falling edge.
            wasEncrypted = true;
            rtx.reset();
            rrx.reset();
        }
        const uint64_t now = nowUs();
        {
            std::lock_guard lk(clip.m);
            if (!g_shared.clipEnabled.load()) {
                clip.outgoing.clear();
            } else while (!clip.outgoing.empty()) {
                const std::string& text = clip.outgoing.front();
                std::vector<uint8_t> blob(1 + text.size());
                blob[0] = static_cast<uint8_t>(ReliableApp::ClipboardText);
                std::memcpy(blob.data() + 1, text.data(), text.size());
                if (rtx.queue(blob)) {
                    remoteflash::log::info("clipboard: sending %zu bytes to client\n", text.size());
                    clip.outgoing.pop_front();
                }
                else {
                    clip.outgoing.clear();
                }
            }
        }
        Endpoint target;
        {
            std::lock_guard lk(state.m);
            if (state.endpoint)
                target = *state.endpoint;
        }
        if (!target.ip)
            return;
        rtx.poll(now, 0, [&](uint32_t id, uint16_t idx, uint16_t count, std::span<const uint8_t> payload) {
            uint8_t frag[1024];
            const size_t fn = writeReliableChunk(frag, id, idx, count, payload);
            if (fn)
                sendPayload(target, {frag, fn}, true);
        });
        if (now - lastReliableSweepUs > 5'000'000) {
            lastReliableSweepUs = now;
            rrx.sweep(now);
            for (auto it = files.begin(); it != files.end();) {
                if (now - it->second.lastTouchedUs > 60'000'000) {
                    if (it->second.received == it->second.chunkCount)
                        remoteflash::log::debug("file transfer: %s completion record expired\n", it->second.displayName.c_str());
                    else
                        remoteflash::log::warn("file transfer: %s incomplete, sender vanished - keeping partial file\n",
                                     it->second.displayName.c_str());
                    it->second.out.close();
                    it = files.erase(it);
                } else
                    ++it;
            }
        }
    };

    // Packet processing runs on the socket's loop thread; everything it
    // touches (keys, replay window, forwarder pairing, reliable pump state)
    // is single-threaded there, exactly as it was on the manual poll thread.
    auto handlePacket = [&](const Endpoint& from, const uint8_t* buf, size_t n) {
        if (relayEp && from.ip == relayEp->ip && natProbe.feed(from, buf, n))
            return;
        if (n >= 5 && relayEp && from == *relayEp && remoteflash::relay::isControl(buf, n)) {
            handleRelayControl(buf, n);
            return;
        }
        // Forced relay mode: never answer direct traffic, so no direct path
        // can ever form even if the peer tries to punch through. Relayed
        // traffic arrives from the forwarder, which pairing teaches us.
        if (forceRelay && relayEp && !(forwarderEp && from == *forwarderEp))
            return;
        if (n < kPacketHeaderSize + 1)
            return;
        ByteReader outer({buf, n});
        const PacketHeader outerHeader = readPacketHeader(outer);
        if (!outer.ok() || outerHeader.channel != Channel::Control)
            return;
        const auto outerPayload = outer.rest();
        if (outerPayload.empty())
            return;

        // The only plaintext message after startup is a key-carrying Hello.
        // Its length varies only with the one-byte optional fields, so
        // encrypted traffic cannot be mistaken for it.
        bool plaintextHello = false;
        Hello hello;
        constexpr int kPlaintextHelloSize = static_cast<int>(kPacketHeaderSize) + 1 + 1 + 4 + kHandshakeKeySize;
        // +1/+2/+3: codec caps, the NAT type byte and the protocol version are
        // one byte each. probe.rest().empty() rejects any trailing bytes the
        // flags did not account for, so a flagged hello missing its extra byte
        // (or an unflagged one carrying garbage) fails.
        if (n >= static_cast<size_t>(kPlaintextHelloSize) && n <= static_cast<size_t>(kPlaintextHelloSize) + 3 &&
            outerPayload[0] == static_cast<uint8_t>(ControlType::Hello)) {
            ByteReader probe(outerPayload);
            probe.get<uint8_t>();
            hello = readHello(probe);
            plaintextHello = probe.ok() && probe.rest().empty() && (hello.flags & kHelloHasKey) != 0;
        }
        if (plaintextHello) {
            bool alreadyEncrypted = false;
            {
                std::lock_guard lk(state.m);
                alreadyEncrypted = state.encrypted;
            }
            // While an encrypted session is live, plaintext key changes are
            // ignored; a returning client retries until the session timeout.
            if (!alreadyEncrypted) {
                const uint64_t now = nowUs();
                if (!(hello.flags & kHelloHasVersion) || hello.version != kProtocolVersion) {
                    if (now - lastVersionWarnUs >= 5'000'000) {
                        lastVersionWarnUs = now;
                        remoteflash::log::warn("client protocol version %u unsupported, host speaks %u\n",
                                     (hello.flags & kHelloHasVersion) ? hello.version : 0, kProtocolVersion);
                    }
                    if (hello.flags & kHelloHasVersion) {
                        KeyReply reply;
                        reply.serverPublicKey = {};
                        reply.clientPublicKey = hello.publicKey;
                        reply.version = kProtocolVersion;
                        sendMessage(from, reply, false);
                    }
                    return;
                }
                if (!authLimiter.allowHello(from.ip, now))
                    return;
                const bool sameHandshake = haveKeys && !handshakeEstablished && clientPublic == hello.publicKey;
                if (haveKeys && !handshakeEstablished && !sameHandshake && now - handshakeStartedUs < 2'000'000)
                    return;
                if (!sameHandshake) {
                    resetReliableSession();
                    if (!generateKeyPair(handshakeKeys))
                        return;
                    handshakeStartedUs = now;
                    altKeys.clear();
                    sessionUsedTemp = false;
                    bool derived = false;
                    for (const auto& candidate : passwords.validPasswords()) {
                        SessionKeys ck;
                        if (!deriveServerSessionKeys(ck, handshakeKeys, hello.publicKey, candidate.value))
                            continue;
                        if (!derived) {
                            keys = ck;
                            sessionUsedTemp = candidate.isTemp;
                            derived = true;
                        } else {
                            altKeys.push_back({ck, candidate.isTemp});
                        }
                    }
                    if (!derived)
                        return;
                    clientPublic = hello.publicKey;
                    haveKeys = true;
                    handshakeEstablished = false;
                    handshakeTrialsLeft = 3;
                    controlReplay.reset();
                    {
                        std::lock_guard lk(state.m);
                        state.encrypted = false;
                        state.txKey = keys.tx;
                    }
                }
                KeyReply reply{handshakeKeys.publicKey, clientPublic};
                if (identity.valid) {
                    // The transcript binds both ephemeral keys and the protocol
                    // version; the client verifies this against the identity key
                    // the master handed out, so the plaintext exchange cannot be MITMed.
                    uint8_t transcript[kHandshakeTranscriptSize];
                    buildHandshakeTranscript(transcript, reply);
                    reply.hasSignature =
                        identitySign(reply.signature.data(), {transcript, sizeof(transcript)}, identity.sk);
                }
                sendMessage(from, reply, false);
                updateHello(hello, from);
            }
            return;
        }

        if (!haveKeys)
            return;
        const uint64_t now = nowUs();
        if (!handshakeEstablished && authLimiter.blocked(from.ip, now))
            return;
        size_t plainLen = decryptDatagram(plain, {buf, n}, keys.rx);
        if (!plainLen && !altKeys.empty()) {
            // Perhaps the client authenticated with a different valid password
            // than the first candidate. Promote whichever key material decrypts.
            for (const auto& alt : altKeys) {
                const size_t altLen = decryptDatagram(plain, {buf, n}, alt.keys.rx);
                if (altLen) {
                    keys = alt.keys;
                    sessionUsedTemp = alt.isTemp;
                    plainLen = altLen;
                    break;
                }
            }
        }
        if (!plainLen) {
            if (!handshakeEstablished) {
                --handshakeTrialsLeft;
                if (const uint32_t secs = authLimiter.onFailure(from.ip, now); secs > 0)
                    remoteflash::log::warn("authentication failures from %s: handshakes blocked for %u s\n",
                                 from.toString().c_str(), secs);
                if (handshakeTrialsLeft <= 0) {
                    haveKeys = false;
                    keys = {};
                    altKeys.clear();
                    clientPublic = {};
                }
            }
            return;
        }
        if (!handshakeEstablished) {
            handshakeEstablished = true;
            authLimiter.onSuccess(from.ip);
        }
        {
            std::lock_guard lk(state.m);
            if (!state.encrypted)
                remoteflash::log::info("encrypted control channel established\r\n");
            state.encrypted = true;
            state.txKey = keys.tx;
        }
        if (sessionUsedTemp) {
            // In after-use mode the temporary password has now authenticated a
            // session, so it expires. Daily mode keeps it reusable until the
            // date changes. Already-derived session keys are unaffected either way.
            sessionUsedTemp = false;
            altKeys.clear();
            if (const std::string rotated = passwords.rotateTempAfterUse(); !rotated.empty()) {
                remoteflash::log::consoleOnly("access password: %s", rotated.c_str());
                remoteflash::log::event("password", rotated.c_str());
            }
        }

        ByteReader r({plain, plainLen});
        const PacketHeader ph = readPacketHeader(r);
        if (!r.ok() || ph.channel != Channel::Control || !controlReplay.accept(ph.seq))
            return;
        switch (static_cast<ControlType>(r.get<uint8_t>())) {
        case ControlType::Hello: {
            const Hello h = readHello(r);
            if (!r.ok())
                break;
            updateHello(h, from);
            break;
        }
        case ControlType::Ping: {
            const Ping p = readPing(r);
            if (!r.ok())
                break;
            sendMessage(from, Pong{p.clientTsUs, nowUs()}, true);
            break;
        }
        case ControlType::Bye: {
            {
                std::lock_guard lk(state.m);
                if (state.endpoint) {
                    remoteflash::log::info("client disconnected\n");
                    remoteflash::log::event("state", "listening");
                    state.endpoint.reset();
                }
                state.encrypted = false;
                state.txKey = {};
            }
            // Kill the session keys so the redundant copies of this very Bye
            // cannot resurrect the encrypted state: without this, copies 2/3
            // still decrypt, the generic pre-switch path re-arms
            // state.encrypted, and the reset above no longer runs because the
            // endpoint is already gone - an orphaned encrypted=true rejects
            // every future plaintext hello while the client timeout (which
            // requires an endpoint) never fires.
            haveKeys = false;
            keys = {};
            clientPublic = {};
            resetReliableSession();
            break;
        }
        case ControlType::Nack: {
            const Nack nack = readNack(r);
            if (nack.fragCount != 0)
                store.retransmit(nack.frameId, nack.fragCount, nack.bitmap, from, sock, session, videoSeq, keys.tx);
            break;
        }
        case ControlType::Feedback: {
            const Feedback f = readFeedback(r);
            if (!r.ok())
                break;
            std::lock_guard lk(state.m);
            state.feedback = f;
            ++state.feedbackSeq;
            break;
        }
        case ControlType::ReliableChunk: {
            const ReliableChunk chunk = readReliableChunk(r);
            if (!r.ok())
                break;
            auto complete = rrx.onChunk(chunk.messageId, chunk.fragIndex, chunk.fragCount, chunk.payload, nowUs());
            uint8_t ack[32];
            const size_t an = writeReliableAck(ack, chunk.messageId, rrx.ackMask(chunk.messageId));
            if (an)
                sendPayload(from, {ack, an}, true);
            if (complete && complete->size() >= 8 &&
                static_cast<ReliableApp>((*complete)[0]) == ReliableApp::SessionConfig) {
                // bitrateCapMbps(4) fpsCap(2) flags(1) after the tag
                uint32_t capMbps;
                uint16_t capFps;
                std::memcpy(&capMbps, complete->data() + 1, 4);
                std::memcpy(&capFps, complete->data() + 5, 2);
                const bool clipOn = ((*complete)[7] & 1) != 0;
                if (capMbps >= 1 && capMbps <= 100)
                    g_shared.clientCapBitrateMbps.store(capMbps);
                if (capFps >= 1 && capFps <= 240)
                    g_shared.clientCapFps.store(static_cast<int>(capFps));
                g_shared.clipEnabled.store(clipOn);
                if (!clipOn) {
                    rtx.reset();
                    std::lock_guard lk(clip.m);
                    clip.outgoing.clear();
                    clip.incoming.clear();
                }
                remoteflash::log::info("session config: bitrate cap %u Mbps, fps cap %u, clipboard %s\n", capMbps,
                             static_cast<unsigned>(capFps), clipOn ? "on" : "off");
            }
            if (complete && !complete->empty() &&
                static_cast<ReliableApp>((*complete)[0]) == ReliableApp::FileMeta)
                handleFileMeta(files, std::span<const uint8_t>(complete->data() + 1, complete->size() - 1));
            if (complete && !complete->empty() &&
                static_cast<ReliableApp>((*complete)[0]) == ReliableApp::FileChunk)
                handleFileChunk(files, std::span<const uint8_t>(complete->data() + 1, complete->size() - 1));
            if (complete && !complete->empty() &&
                static_cast<ReliableApp>((*complete)[0]) == ReliableApp::TextInput) {
                std::string utf8(reinterpret_cast<const char*>(complete->data() + 1), complete->size() - 1);
                const std::wstring wide = utf8ToWide(utf8);
                if (!wide.empty())
                    injectUnicodeText(wide.data(), wide.size());
            }
            if (complete && !complete->empty() &&
                static_cast<ReliableApp>((*complete)[0]) == ReliableApp::ClipboardText) {
                std::string text(reinterpret_cast<const char*>(complete->data() + 1), complete->size() - 1);
                if (text.size() <= remoteflash::kClipboardMaxBytes) {
                    remoteflash::log::info("clipboard: received %zu bytes from client\n", text.size());
                    std::lock_guard lk(clip.m);
                    clip.incoming.push_back(std::move(text));
                    while (clip.incoming.size() > 4)
                        clip.incoming.pop_front();
                }
            }
            break;
        }
        case ControlType::ReliableAck: {
            const uint32_t messageId = r.get<uint32_t>();
            const uint64_t bitmap = r.get<uint64_t>();
            if (!r.ok())
                break;
            rtx.onAck(messageId, bitmap);
            break;
        }
        case ControlType::Input: {
            const unsigned count = r.get<uint8_t>();
            for (unsigned i = 0; i < count; ++i) {
                const InputEvent e = readEvent(r);
                if (!r.ok())
                    break;
                if (seenSet.count(e.id))
                    continue;
                seenSet.insert(e.id);
                seenIds.push_back(e.id);
                if (e.type == InputType::MouseButton)
                    ++g_inpButtons;
                else if (e.type == InputType::Key)
                    ++g_inpKeys;
                else
                    ++g_inpMoves;
                injectInput(e, monRect);
            }
            while (seenIds.size() > 512) {
                seenSet.erase(seenIds.front());
                seenIds.pop_front();
            }
            break;
        }
        default:
            break;
        }
    };

    // The poll loop's housekeeping pass becomes a repeating loop-timer: same
    // functions, same order, finer cadence than the 10 ms receive timeout
    // used to allow.
    sock.setHousekeeping([&] {
        if (natProbe.started() && !natProbe.done()) {
            Endpoint dest[2];
            uint8_t probes[2][remoteflash::relay::kNatProbeSize];
            if (const int count = natProbe.poll(nowUs(), dest, probes)) {
                for (int i = 0; i < count; ++i)
                    sock.send(dest[i], {probes[i], remoteflash::relay::kNatProbeSize});
            }
        }
        if (natProbe.done() && !natTypeLogged) {
            natTypeLogged = true;
            remoteflash::log::info("nat type: %s\n", natTypeName(natProbe.type()));
        }
        if (pendingPairOffer) {
            const uint64_t now = nowUs();
            if (now - pendingPairOffer->receivedUs >= 30'000'000) {
                pendingPairOffer.reset();
            } else if (!liveSession()) {
                applyPairOffer(pendingPairOffer->token, pendingPairOffer->forwarder);
                pendingPairOffer.reset();
            }
        }
        pollCursor();
        sendRegistration();
        sendPunch();
        sendBind();
        pumpReliable();
    }, 2);

    if (!sock.open(hostPort, handlePacket)) {
        remoteflash::log::error("cannot bind UDP port %u\n", hostPort);
        g_shared.run = false;
        return;
    }
    remoteflash::log::info("listening on UDP %u\n", hostPort);
    remoteflash::log::event("state", "listening");
    while (g_shared.run)
        Sleep(50);
    Endpoint byeTarget;
    {
        std::lock_guard lk(state.m);
        if (state.endpoint && state.encrypted)
            byeTarget = *state.endpoint;
    }
    if (byeTarget.ip && haveKeys) {
        for (int i = 0; i < 3; ++i)
            sendMessage(byeTarget, Bye{}, true);
    }
    sock.close();
}
