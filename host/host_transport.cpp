// UDP receive path: candidate lookup/rebinding, the plaintext handshake and
// the encrypted control channel. Everything above this layer sees decrypted
// control records or complete reliable application messages.

#include <algorithm>

#include "cursor_shape.h"
#include "host_network_impl.h"
#include "remoteflash/clock.h"
#include "remoteflash/log.h"

namespace {

// The reply that belongs to the Hello this path committed to. The ciphertext
// and the key digest both come from the committed handshake, so resending it
// after a lost datagram cannot hand the client a second, conflicting secret.
remoteflash::KeyReply makeKeyReply(const HostPath& p, const remoteflash::IdentityKey& identity) {
    remoteflash::KeyReply reply;
    reply.ciphertext = p.ciphertext;
    reply.clientKeyHash = remoteflash::handshakeKeyHash(p.clientPublic);
    reply.version = remoteflash::kProtocolVersion;
    remoteflash::signKeyReply(reply, p.clientPublic, identity);
    return reply;
}

}  // namespace

void HostNetwork::sendKeyReply(HostPath& p, const KeyReply& reply) {
    std::array<uint8_t, kKeyReplySignedBodySize> body{};
    const size_t n = writeKeyReplyBody(body.data(), reply);
    if (!n)
        return;
    const uint8_t count = handshakePartCount(n);
    for (uint8_t i = 0; i < count; ++i) {
        const size_t off = static_cast<size_t>(i) * kHandshakeChunkSize;
        const size_t len = handshakeSliceLength(i, n);
        sendMessage(p, HandshakePart{ControlType::KeyReply, i, count, {body.data() + off, len}}, false);
    }
}

void HostNetwork::updateHelloMeta(HostPath& p, const Hello& h) {
    p.hello = h;
    p.lastHelloUs = nowUs();
    if (&p != activePath && activePath)
        return;
    std::lock_guard lk(state.m);
    state.codecCaps = h.codecCaps;
    state.clientNatType = h.natType;
    state.lastHelloUs = p.lastHelloUs;
    state.lastFrameId = (h.flags & kHelloHasLastFrame) ? std::optional<uint32_t>(h.lastFrameId) : std::nullopt;
    if (h.flags & kHelloRequestKeyFrame)
        state.keyRequested = true;
}

bool HostNetwork::allowPrincipalSwap(HostPath& p, uint64_t now) {
    if (now - p.lastPrincipalSwapUs < kPrincipalSwapIntervalUs) {
        // Log at most every five seconds: the source is unauthenticated, so a
        // spammer must not turn this into a log amplification channel.
        if (now - p.lastSwapLogUs >= 5'000'000) {
            p.lastSwapLogUs = now;
            remoteflash::log::warn("path %llu: client re-handshake with a new key throttled\n",
                                   static_cast<unsigned long long>(p.id));
        }
        return false;
    }
    p.lastPrincipalSwapUs = now;
    return true;
}

void HostNetwork::processHello(HostPath& p, const Endpoint* from, const Hello& h) {
    const uint64_t now = nowUs();
    // A plaintext Hello without the handshake key is not actionable: the client
    // only drops the key once it considers the channel up, and from then on its
    // Hello rides inside the channel. Ignoring the keyless form keeps an
    // unauthenticated source from steering a half-established path.
    if (!(h.flags & kHelloHasKey))
        return;
    // A Hello is plaintext, so its source address is unauthenticated. Only let
    // it move the path's *reply* endpoint while it belongs to the handshake
    // this path already committed to (or before any keys exist). A different
    // principal must never be able to redirect our replies to an address of
    // its choice: otherwise one forged datagram could take over the control
    // channel of a path that is still handshaking, and a live session that
    // went quiet for two seconds could be steered away from its real client.
    // Rate limiting and logging still follow the true source below, so a
    // forged Hello keeps spending its own budget instead of the real peer's.
    // Each UDP path is keyed by its source endpoint, so a Hello cannot move a
    // path to an address of its choosing. `peerIp` only feeds the auth
    // limiter and logs.
    if (from) {
        p.peerIp = from->ip;
        p.udp = *from;
    }
    if (h.version != kProtocolVersion) {
        if (now - lastVersionWarnUs >= 5'000'000) {
            lastVersionWarnUs = now;
            remoteflash::log::warn("client protocol version %u unsupported, host speaks %u\n",
                                   static_cast<unsigned>(h.version), kProtocolVersion);
        }
        // No ciphertext: the client only reads the version and reports the
        // mismatch instead of failing the decapsulation later.
        KeyReply reply;
        reply.clientKeyHash = handshakeKeyHash(h.publicKey);
        reply.version = kProtocolVersion;
        sendKeyReply(p, reply);
        return;
    }
    if (!p.ch.encrypted && p.haveKeys && p.handshakeEstablished && p.clientPublic == h.publicKey) {
        // KeyReply may have been lost; the same handshake still deserves
        // an answer, and there is no new state to derive.
        sendKeyReply(p, makeKeyReply(p, identity));
        updateHelloMeta(p, h);
        return;
    }
    if (p.ch.encrypted) {
        if (p.clientPublic == h.publicKey) {
            updateHelloMeta(p, h);
            return;
        }
        // A live encrypted path is never replaced by a plaintext key
        // change; a quiet path may re-handshake after the auth timeout.
        if (now - p.lastValidUs < kPrincipalSwapSilenceUs)
            return;
        if (!allowPrincipalSwap(p, now))
            return;
        resetPathKeys(p);
        if (p.active) {
            std::lock_guard lk(state.m);
            state.encrypted = false;
        }
    } else if (p.haveKeys && p.clientPublic != h.publicKey) {
        if (now - p.handshakeStartedUs < kPrincipalSwapSilenceUs)
            return;
        if (!allowPrincipalSwap(p, now))
            return;
        resetPathKeys(p);
    }
    if (!authLimiter.allowHello(p.peerIp, now))
        return;
    if (!p.haveKeys) {
        // Encapsulate once: every password candidate has to be derived from
        // the same ciphertext, otherwise the client only ever decrypts one.
        CryptoKey shared;
        HandshakeCiphertext ciphertext;
        if (!handshakeEncapsulate(ciphertext, shared, h.publicKey))
            return;
        p.handshakeStartedUs = now;
        p.altKeys.clear();
        p.sessionUsedTemp = false;
        bool derived = false;
        for (const auto& candidate : passwords.validPasswords()) {
            SessionKeys ck;
            if (!deriveServerSessionKeys(ck, shared, candidate.value))
                continue;
            if (!derived) {
                p.ch.keys = ck;
                p.sessionUsedTemp = candidate.isTemp;
                derived = true;
            } else {
                p.altKeys.push_back({ck, candidate.isTemp});
            }
        }
        if (!derived)
            return;
        p.clientPublic = h.publicKey;
        p.ciphertext = ciphertext;
        p.haveKeys = true;
        p.handshakeEstablished = false;
        p.trialsLeft = 3;
        p.ch.resetStreams();
        // The endpoint is not adopted here when the key changed: this Hello's
        // source may be whoever forced the reset. The real peer's next Hello
        // carries the same key and then updates the address (one round trip).
    }
    sendKeyReply(p, makeKeyReply(p, identity));
    updateHelloMeta(p, h);
}

void HostNetwork::handleEncrypted(HostPath& p, const Endpoint* from, const uint8_t* data, size_t n, size_t plainLen) {
    const bool moved = from && p.udp != *from;
    if (moved) {
        ByteReader header({plain, plainLen});
        if (!p.ch.ctrlReplay.wouldAdvance(readPacketHeader(header).seq))
            return;
    }
    ByteReader r({plain, plainLen});
    if (!p.ch.acceptInner(r, Channel::Control))
        return;
    if (moved) {
        p.udp = *from;
        p.peerIp = from->ip;
        if (&p == activePath) {
            std::lock_guard lk(state.m);
            state.sink.udp = *from;
        }
        remoteflash::log::info("path %llu moved to %s (nat rebinding)\n", static_cast<unsigned long long>(p.id),
                               from->toString().c_str());
    }
    ++p.rxRecords;
    p.lastValidUs = nowUs();
    if (&p == activePath) {
        std::lock_guard lk(state.m);
        if (!state.encrypted) {
            state.encrypted = true;
            state.txKey = p.ch.keys.tx;
        }
    }
    switch (static_cast<ControlType>(r.get<uint8_t>())) {
    case ControlType::Hello: {
        const uint8_t index = r.get<uint8_t>();
        const uint8_t count = r.get<uint8_t>();
        if (!r.ok())
            break;
        // Metadata only; keys are already live, and the key itself is gone
        // from the Hello by now.
        const auto body = p.helloAsm.push(index, count, helloBodySizeForCount(count), r.rest());
        if (!body)
            break;
        if (const auto h = parseHelloBody(*body))
            updateHelloMeta(p, *h);
        break;
    }
    case ControlType::Ping: {
        const Ping ping = readPing(r);
        if (!r.ok())
            break;
        // hostTxRecords counts this Pong as the next record, so the client can
        // compare it against its own receive counter without an off-by-one.
        sendMessage(p, Pong{ping.clientTsUs, nowUs(), ping.seq, p.txRecords + 1, p.rxRecords});
        break;
    }
    case ControlType::SwitchPath: {
        const SwitchPathMsg m = readSwitchPath(r);
        if (!r.ok())
            break;
        const bool accepted = m.nonce != 0 && m.nonce == sessionNonce;
        if (accepted && &p != activePath) {
            HostPath* old = activePath;
            // Keep the old path alive as a standby so the client can move back
            // if the new one turns out worse. The app epoch restarts with the
            // SessionOpen that follows.
            endActiveSession("path switch", /*announce=*/false, /*keepFiles=*/true);
            if (old)
                old->ch.rtx.reset();
            remoteflash::log::info("session handed over to path %llu\n", static_cast<unsigned long long>(p.id));
        }
        sendMessage(p, SwitchAckMsg{m.nonce, static_cast<uint8_t>(accepted ? kSwitchAccepted : kSwitchIgnored)});
        break;
    }
    case ControlType::Bye: dropPath(p, "client bye"); break;
    case ControlType::Feedback: {
        const Feedback f = readFeedback(r);
        if (!r.ok())
            break;
        if (&p == activePath) {
            std::lock_guard lk(state.m);
            state.feedback = f;
            ++state.feedbackSeq;
        }
        break;
    }
    case ControlType::Nack: {
        const Nack nack = readNack(r);
        if (r.ok() && &p == activePath && p.kind == HostPath::Kind::Udp) {
            VideoSink sink;
            sink.udp = p.udp;
            store.retransmit(nack.frameId, nack.fragCount, nack.bitmap, sink, sock, session, videoSeq, p.ch.keys.tx);
        }
        break;
    }
    case ControlType::ReliableChunk: {
        const ReliableChunk chunk = readReliableChunk(r);
        if (!r.ok())
            break;
        auto complete = p.ch.receiveChunk(chunk, nowUs(), [&](std::span<const uint8_t> ack) { sendTo(p, ack, true); });
        if (complete && !complete->empty())
            dispatchApp(p, *complete);
        break;
    }
    case ControlType::ReliableAck: {
        const uint32_t id = r.get<uint32_t>();
        const uint64_t bitmap = r.get<uint64_t>();
        if (r.ok())
            p.ch.rtx.onAck(id, bitmap);
        break;
    }
    case ControlType::PointerMove: {
        const PointerMoveMsg move = readPointerMove(r);
        if (r.ok())
            handlePointerMove(p, move);
        break;
    }
    case ControlType::ProbeRequest: {
        const ProbeRequestMsg req = readProbeRequest(r);
        if (!r.ok() || &p != activePath || p.kind != HostPath::Kind::Udp)
            break;
        uint8_t payload[kMaxDatagram];
        const size_t full = writeProbeData({payload, sizeof(payload)}, req.id);
        if (full && sendTo(p, {payload, full}, true)) {
            uint8_t small[32];
            ByteWriter w(small);
            write(w, ProbeSentMsg{req.id});
            if (w.ok())
                sendTo(p, {small, w.size()}, true);
        }
        break;
    }
    case ControlType::ProbeAck: break;
    default: break;
    }
    (void)data;
    (void)n;
}

void HostNetwork::handleSessionRecord(HostPath& p, const uint8_t* data, size_t n, const Endpoint* from) {
    if (p.drop || n < kPacketHeaderSize + 1)
        return;
    ByteReader peek({data, kPacketHeaderSize});
    const PacketHeader ph = readPacketHeader(peek);
    if (!peek.ok() || ph.channel != Channel::Control)
        return;  // v3: no video from the client
    const auto plaintextHello = [&]() -> bool {
        if (isLegacyHello(data, n)) {
            // An old client: answer in the shape its parser expects, with our
            // version, so it can say "upgrade the host" instead of timing out.
            LegacyKeyReply legacy;
            std::memcpy(legacy.clientKey.data(), data + kPacketHeaderSize + 1 + 1 + 4, kLegacyHandshakeKeySize);
            legacy.version = kProtocolVersion;
            sendMessage(p, legacy, false);
            return true;
        }
        // The slice length is fixed by the shape its count selects. Accepting
        // only that exact length keeps an encrypted record whose first
        // ciphertext byte happens to be the Hello type from being read as a
        // partial key, while still allowing both slices of a keyed Hello (the
        // second one is shorter than a full datagram).
        if (n < kPacketHeaderSize + 1 + kHandshakePartHeaderSize || n > kHandshakePartDatagramSize)
            return false;
        ByteReader r({data + kPacketHeaderSize, n - kPacketHeaderSize});
        if (static_cast<ControlType>(r.get<uint8_t>()) != ControlType::Hello)
            return false;
        const uint8_t index = r.get<uint8_t>();
        const uint8_t count = r.get<uint8_t>();
        if (!r.ok())
            return false;
        if (count == 0 || count > 2 || index >= count)
            return false;
        const size_t total = helloBodySizeForCount(count);
        if (handshakeSliceLength(index, total) == 0 || r.rest().size() != handshakeSliceLength(index, total))
            return false;
        const auto body = p.helloAsm.push(index, count, total, r.rest());
        if (!body)
            return true;
        if (const auto h = parseHelloBody(*body))
            processHello(p, from, *h);
        return true;
    };
    if (!p.ch.encrypted && plaintextHello())
        return;
    if (!p.haveKeys)
        return;
    const uint64_t now = nowUs();
    if (authLimiter.blocked(p.peerIp, now))
        return;
    size_t plainLen = p.ch.decrypt(plain, {data, n});
    if (!plainLen && !p.altKeys.empty()) {
        for (const auto& alt : p.altKeys) {
            const size_t altLen = decryptDatagram(plain, {data, n}, alt.keys.rx);
            if (altLen) {
                p.ch.keys = alt.keys;
                p.sessionUsedTemp = alt.isTemp;
                plainLen = altLen;
                break;
            }
        }
    }
    if (!plainLen) {
        // A re-handshake after the client dropped its keys arrives as a
        // plaintext Hello; accept it only once the old ciphertext path is
        // clearly dead, so stray traffic cannot reset a live session.
        if (p.ch.encrypted && now - p.lastValidUs >= kPrincipalSwapSilenceUs && plaintextHello())
            return;
        if (!p.handshakeEstablished) {
            --p.trialsLeft;
            if (const uint32_t secs = authLimiter.onFailure(p.peerIp, now); secs > 0)
                remoteflash::log::warn("authentication failures from 0x%08x: handshakes blocked for %u s\n", p.peerIp,
                                       secs);
            if (p.trialsLeft <= 0)
                resetPathKeys(p);
        }
        return;
    }
    if (!p.handshakeEstablished) {
        p.handshakeEstablished = true;
        authLimiter.onSuccess(p.peerIp);
    }
    p.ch.encrypted = true;
    handleEncrypted(p, from, data, n, plainLen);
}

void HostNetwork::handleUdp(const Endpoint& from, const uint8_t* data, size_t n) {
    if (relay.consumeProbe(from, data, n))
        return;
    if (relay.consumeControl(from, data, n))
        return;
    if (relay.blockedSource(from))
        return;
    if (n < kPacketHeaderSize + 1)
        return;
    HostPath* p = pathForSource(from);
    if (!p)
        p = rebindPath(from, data, n);
    if (!p)
        p = createUdpPath(from);
    if (!p)
        return;
    handleSessionRecord(*p, data, n, &from);
}

HostPath* HostNetwork::pathForSource(const Endpoint& from) {
    for (auto& p : paths)
        if (!p->drop && p->kind == HostPath::Kind::Udp && p->udp == from)
            return p.get();
    return nullptr;
}

// An authenticated record from an unknown source is a NAT rebinding or an
// interface switch. Find the existing path by its AEAD tag. The receive path
// moves the address only after accepting a new sequence number.
HostPath* HostNetwork::rebindPath(const Endpoint& from, const uint8_t* data, size_t n) {
    if (n < kPacketHeaderSize + kAeadTagSize + 1)
        return nullptr;
    for (auto& sp : paths) {
        HostPath& p = *sp;
        if (p.drop || p.kind != HostPath::Kind::Udp || !p.haveKeys || !p.udp.ip || p.udp == from)
            continue;
        if (!decryptDatagram(plain, {data, n}, p.ch.keys.rx))
            continue;
        return &p;
    }
    return nullptr;
}

HostPath* HostNetwork::createUdpPath(const Endpoint& from) {
    constexpr size_t kMaxUdpPaths = 4;
    size_t udpPaths = 0;
    HostPath* disposable = nullptr;
    for (auto& sp : paths) {
        if (sp->drop || sp->kind != HostPath::Kind::Udp)
            continue;
        ++udpPaths;
        // Only an unauthenticated candidate may be evicted: replacing a live
        // encrypted standby would let a spoofed source degrade the client.
        if (!sp->active && !sp->ch.encrypted && (!disposable || sp->lastValidUs < disposable->lastValidUs))
            disposable = sp.get();
    }
    if (udpPaths >= kMaxUdpPaths) {
        if (!disposable)
            return nullptr;
        dropPath(*disposable, "handshake slot evicted");
    }
    auto p = std::make_shared<HostPath>();
    p->id = nextPathId++;
    p->kind = HostPath::Kind::Udp;
    p->udp = from;
    p->peerIp = from.ip;
    p->createdAtUs = nowUs();
    p->lastValidUs = p->createdAtUs;
    paths.push_back(p);
    return p.get();
}

void HostNetwork::pollCursor() {
    if (!activePath || !activePath->ch.encrypted)
        return;
    const uint64_t now = nowUs();
    if (now - lastCursorPollUs < 33'000)
        return;
    lastCursorPollUs = now;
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
    if (sendMessage(*activePath, pos)) {
        lastCursorX = pos.x;
        lastCursorY = pos.y;
        lastCursorVisible = pos.visible;
        lastCursorShape = pos.shape;
        lastCursorSendUs = now;
    }
}

void HostNetwork::pumpReliable(HostPath& p, uint64_t now) {
    if (p.drop || !p.haveKeys)
        return;
    p.ch.pumpReliable(now, 0, p.kind == HostPath::Kind::Udp,
                      [&](std::span<const uint8_t> chunk) { return sendTo(p, chunk, true); });
}
