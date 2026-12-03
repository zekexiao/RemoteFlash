#include "host_network.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "clipboard_sync.h"
#include "cursor_shape.h"
#include "desktop.h"
#include "file_receiver.h"
#include "input_inject.h"
#include "passwords.h"
#include "shared_state.h"
#include "utf8_conv.h"
#include "remoteflash/auth_limiter.h"
#include "remoteflash/clock.h"
#include "remoteflash/log.h"
#include "remoteflash/nat_probe.h"
#include "remoteflash/packetizer.h"
#include "remoteflash/relay_protocol.h"
#include "remoteflash/relay_auth.h"
#include "remoteflash/secure_channel.h"
#include "remoteflash/session_state.h"

namespace {

// One transport-level candidate. The host may hold a UDP candidate and a TCP
// candidate at the same time; exactly one of them can claim the session slot.
struct HostPath {
    enum class Kind : uint8_t { Udp, Tcp };

    uint64_t id = 0;
    Kind kind = Kind::Udp;
    Endpoint udp{};
    uint32_t peerIp = 0;
    std::shared_ptr<TcpConn> tcp;

    KeyPair handshakeKeys;
    CryptoKey clientPublic{};
    SecureChannel ch;  // keys, sequences, replay windows, reliable streams
    struct AltKey {
        SessionKeys keys;
        bool isTemp = false;
    };
    std::vector<AltKey> altKeys;
    bool haveKeys = false;
    bool handshakeEstablished = false;
    bool sessionUsedTemp = false;
    int trialsLeft = 0;
    uint64_t handshakeStartedUs = 0;
    uint64_t lastPrincipalSwapUs = 0;
    uint64_t lastSwapLogUs = 0;

    uint8_t bindToken[remoteflash::relay::kTokenSize] = {};
    uint8_t bindMac[remoteflash::relay::kRelayTokenMacSize] = {};
    bool hasBindMac = false;

    Hello hello;
    uint64_t createdAtUs = 0;
    uint64_t lastHelloUs = 0;
    uint64_t lastValidUs = 0;
    std::optional<AllowUpdateMsg> stagedAllow;

    bool active = false;
    bool drop = false;

    // Control-record counters for the per-path quality estimate. tx is
    // advanced by sendTo(), rx by handleEncrypted(); Pong reports both so the
    // client can compute loss in each direction without extra messages.
    uint32_t txRecords = 0;
    uint32_t rxRecords = 0;
};

struct PendingApp {
    uint64_t receivedUs = 0;
    std::vector<uint8_t> msg;
};

constexpr size_t kPendingAppMax = 64;
constexpr size_t kPendingAppBytesMax = 256 * 1024;
constexpr uint64_t kPendingAppAgeUs = 5'000'000;

// A plaintext Hello carries no proof of its source, so replacing an
// authenticated client principal on a path needs both silence and a throttle.
// The interval gives a real client a full window to finish the handshake that
// just reset the path; without it, a spoofed Hello every two seconds could
// keep resetting the keys and starve the legitimate re-handshake forever.
constexpr uint64_t kPrincipalSwapSilenceUs = 2'000'000;
constexpr uint64_t kPrincipalSwapIntervalUs = 10'000'000;

// Every v3 host adapter supports all defined capabilities; local policy is
// carried by Allow, which starts fully enabled except that the controlling
// client's local switch still has to be on for its own bits.
constexpr uint32_t kHostCaps = remoteflash::kCapsDefined;
constexpr uint32_t kHostAllow = remoteflash::kCapsDefined;

// The host network state machine. Everything here runs on the UvSocket loop
// thread (receive callback, housekeeping timer and posted tasks), except
// run(), which owns the socket lifetime from the network thread.
class HostNetwork {
public:
    HostNetwork(UvSocket& sock, uint16_t hostPort, ClientState& state, SendStore& store, uint16_t session,
                std::atomic<uint64_t>& videoSeq, RECT monRect, Passwords& passwords, std::optional<Endpoint> relayEp,
                std::string deviceId, bool forceRelay, ClipboardState& clip, const HostIdentity& identity,
                std::string relayKey, std::vector<uint8_t> accountCert)
        : sock(sock),
          hostPort(hostPort),
          state(state),
          store(store),
          session(session),
          videoSeq(videoSeq),
          monRect(monRect),
          passwords(passwords),
          relayEp(std::move(relayEp)),
          deviceId(std::move(deviceId)),
          forceRelay(forceRelay),
          clip(clip),
          identity(identity),
          relayKey(std::move(relayKey)),
          accountCert(std::move(accountCert)) {}

    void run();

private:
    UvSocket& sock;
    const uint16_t hostPort;
    ClientState& state;
    SendStore& store;
    const uint16_t session;
    std::atomic<uint64_t>& videoSeq;
    const RECT monRect;
    Passwords& passwords;
    const std::optional<Endpoint> relayEp;
    std::string deviceId;
    const bool forceRelay;
    ClipboardState& clip;
    const HostIdentity& identity;
    std::string relayKey;              // deployment access key (empty: none)
    std::vector<uint8_t> accountCert;  // account-signed device certificate (empty: none)

    uint32_t effective();
    bool sendTo(HostPath& p, std::span<const uint8_t> payload, bool encrypt);
    template <typename Msg>
    bool sendMessage(HostPath& p, const Msg& msg, bool encrypt = true);
    void clearPendingInput();
    void resetPathKeys(HostPath& p);
    void endActiveSession(const char* why, bool announce = true);
    void dropPath(HostPath& p, const char* why);
    void terminatePath(HostPath& p, const char* why);
    bool activatePath(HostPath& p, const SessionOpenMsg& request);
    void updateHelloMeta(HostPath& p, const Hello& h);
    void processHello(HostPath& p, const Endpoint* from, const Hello& h);
    bool allowPrincipalSwap(HostPath& p, uint64_t now);
    void queuePasteResult(uint64_t seq, PasteStatus status);
    PasteStatus doPaste(uint64_t clock);
    void applyPendingMove();
    void executeOp(const std::vector<uint8_t>& msg);
    InputPipeline::Verdict gate(uint64_t seq, const std::vector<uint8_t>& msg);
    void runInputPipeline(uint64_t now);
    bool stashFuture(const std::vector<uint8_t>& msg, uint64_t now);
    void queueClipResult(uint64_t clock, ClipStatus status);
    void handleFileMessage(std::vector<uint8_t>& msg, bool meta);
    void handleClipUpdate(std::vector<uint8_t>& msg);
    void handleSessionOpen(HostPath& p, std::vector<uint8_t>& msg);
    void handleAllowUpdate(HostPath& p, std::vector<uint8_t>& msg);
    void dispatchApp(HostPath& p, std::vector<uint8_t>& msg);
    void flushPendingApps();
    void handlePointerMove(HostPath& p, const PointerMoveMsg& move);
    void handleEncrypted(HostPath& p, const Endpoint* from, const uint8_t* data, size_t n, size_t plainLen);
    void handleSessionRecord(HostPath& p, const uint8_t* data, size_t n, const Endpoint* from);
    void handlePairOffer(const uint8_t* token, const uint8_t* mac, const Endpoint& fwd, bool tcp);
    void sendBind();
    void sendPunch();
    void sendRegistration();
    void handleRegisterAck(remoteflash::relay::Status status);
    size_t writeRegistration(std::span<uint8_t> out);
    void handleRelayControl(const uint8_t* data, size_t n);
    void handleMasterTcpRecord(const uint8_t* rec, size_t n);
    void ensureMasterTcp();
    void handleUdp(const Endpoint& from, const uint8_t* data, size_t n);
    HostPath* pathForSource(const Endpoint& from);
    HostPath* rebindPath(const Endpoint& from, const uint8_t* data, size_t n);
    HostPath* createUdpPath(const Endpoint& from);
    void pollCursor();
    void pumpReliable(HostPath& p, uint64_t now);
    void pumpClipboard(HostPath& p);
    void housekeeping();

    uint8_t plain[kMaxDatagram + 64];
    uint8_t wire[kMaxDatagram + 64];

    std::vector<std::shared_ptr<HostPath>> paths;
    HostPath* activePath = nullptr;
    uint64_t nextPathId = 1;
    uint64_t sessionNonce = 0;  // client-chosen, from the accepted SessionOpen

    HostActivationSlot slot;
    RemoteAuthz clientAuthz;
    uint32_t hostAllow = kHostAllow;
    uint64_t hostAllowRev = 1;
    uint64_t lastConfigRev = 0;

    InputPipeline inputPipe;
    uint64_t lastConsumedSeq = 0;
    uint64_t lastPointerSeq = 0;
    std::optional<PointerMoveMsg> pendingMove;
    std::unordered_map<uint32_t, IncomingFile> files;
    std::deque<PendingApp> pendingApps;

    ClipClock clipClock{ClipOrigin::Host};
    uint64_t currentClipClock = 0;       // last published/applied (clock, origin)
    uint8_t currentClipOrigin = 0;
    uint8_t currentClipStatus = 0;

    NatProbe natProbe;
    bool natTypeLogged = false;

    AuthLimiter authLimiter;
    uint64_t lastVersionWarnUs = 0;
    uint64_t lastClipSweepUs = 0;
    std::atomic<bool> shuttingDown{false};

    // Relay state.
    std::optional<Endpoint> forwarderEp;
    uint8_t pairToken[remoteflash::relay::kTokenSize] = {};
    uint8_t pairMac[remoteflash::relay::kRelayTokenMacSize] = {};
    bool hasPairMac = false;
    uint64_t pairOfferUs = 0;
    uint64_t lastBindUs = 0;
    uint64_t lastRegisterUs = 0;
    std::optional<remoteflash::relay::Status> lastRegisterStatus;
    uint64_t lastDailyCheckUs = 0;
    std::optional<Endpoint> punchEp;
    uint64_t punchUntilUs = 0, lastPunchUs = 0;

    std::shared_ptr<TcpConn> masterTcp;
    bool masterReady = false;
    uint64_t lastTcpRegisterUs = 0;
    uint64_t masterRetryUs = 0;

    uint64_t lastCursorPollUs = 0, lastCursorSendUs = 0;
    uint16_t lastCursorX = 0, lastCursorY = 0;
    uint8_t lastCursorVisible = 0xff, lastCursorShape = 0xff;
};

uint32_t HostNetwork::effective() {
    if (!activePath)
        return 0;
    const AuthzSnapshot local{kHostCaps, hostAllow, hostAllowRev};
    return remoteflash::effectiveAllow(local, clientAuthz.snapshot());
}

bool HostNetwork::sendTo(HostPath& p, std::span<const uint8_t> payload, bool encrypt) {
    const size_t n = p.ch.sealControl(wire, payload, encrypt);
    if (!n)
        return false;
    const std::span<const uint8_t> out{wire, n};
    ++p.txRecords;
    if (p.kind == HostPath::Kind::Tcp)
        return p.tcp && p.tcp->sendRecord(out, /*priority=*/true) == TcpConn::SendResult::Accepted;
    if (!p.udp.ip)
        return false;
    sock.send(p.udp, out);
    return true;
}

template <typename Msg>
bool HostNetwork::sendMessage(HostPath& p, const Msg& msg, bool encrypt) {
    uint8_t payload[kMaxDatagram];
    ByteWriter w(payload);
    write(w, msg);
    return w.ok() && sendTo(p, {payload, w.size()}, encrypt);
}

void HostNetwork::clearPendingInput() {
    inputPipe.clearPending();
    pendingMove.reset();
    lastPointerSeq = 0;
    lastConsumedSeq = 0;
    injectReleaseAllHeld();
}

void HostNetwork::resetPathKeys(HostPath& p) {
    p.haveKeys = false;
    p.handshakeEstablished = false;
    p.clientPublic = {};
    p.ch.reset();
    p.altKeys.clear();
    p.sessionUsedTemp = false;
    p.stagedAllow.reset();
    p.trialsLeft = 0;
}

void HostNetwork::endActiveSession(const char* why, bool announce) {
    const bool hadSession = activePath != nullptr || slot.active();
    if (hadSession)
        remoteflash::log::info("session closed (%s)\n", why);
    injectReleaseAllHeld();
    inputPipe.reset();
    pendingMove.reset();
    lastPointerSeq = 0;
    lastConsumedSeq = 0;
    pendingApps.clear();
    closeIncomingFiles(files);
    clientAuthz.reset();
    hostAllow = kHostAllow;
    hostAllowRev = 1;
    lastConfigRev = 0;
    g_shared.clientCapBitrateMbps.store(0);
    g_shared.clientCapFps.store(0);
    slot.release();
    sessionNonce = 0;
    if (activePath)
        activePath->active = false;
    activePath = nullptr;
    {
        std::lock_guard lk(clip.m);
        clip.incoming.clear();
        clip.outgoing.clear();
        clip.results.clear();
        clip.appliedClock = 0;
        clip.appliedLocalGen = 0;
    }
    clipClock.reset();
    currentClipClock = 0;
    currentClipOrigin = 0;
    currentClipStatus = 0;
    {
        std::lock_guard lk(state.m);
        state.active = false;
        state.encrypted = false;
        state.sink = {};
        state.txKey = {};
        state.keyRequested = false;
        state.lastFrameId.reset();
        state.lastHelloUs = 0;
    }
    if (hadSession && announce)
        remoteflash::log::event("state", "listening");
}

void HostNetwork::dropPath(HostPath& p, const char* why) {
    if (p.drop)
        return;
    remoteflash::log::info("path %llu dropped (%s)\n", static_cast<unsigned long long>(p.id), why);
    p.drop = true;
    if (p.active)
        endActiveSession(why);  // candidates never disturb an active session
    if (p.tcp) {
        auto conn = p.tcp;
        p.tcp.reset();
        conn->close();  // always runs on the UDP loop thread
    }
}

void HostNetwork::terminatePath(HostPath& p, const char* why) {
    if (p.ch.encrypted) {
        for (int i = 0; i < 3; ++i)
            sendMessage(p, Bye{});
    }
    dropPath(p, why);
}

bool HostNetwork::activatePath(HostPath& p, const SessionOpenMsg& request) {
    activePath = &p;
    p.active = true;
    clientAuthz.reset();
    const auto verdict = clientAuthz.installInitial(request.caps, request.allow);
    if (verdict != NegotiationVerdict::Installed && verdict != NegotiationVerdict::Duplicate) {
        endActiveSession("invalid SessionOpen authorization");
        return false;
    }
    if (p.stagedAllow) {
        bool reset = false;
        clientAuthz.applyUpdate(p.stagedAllow->revision, p.stagedAllow->allow, reset);
        p.stagedAllow.reset();
    }
    hostAllow = kHostAllow;
    hostAllowRev = 1;
    inputPipe.reset();
    lastConsumedSeq = 0;
    lastPointerSeq = 0;
    pendingMove.reset();
    clipClock.reset();
    {
        std::lock_guard lk(state.m);
        state.active = true;
        state.encrypted = p.ch.encrypted;
        state.txKey = p.ch.keys.tx;
        state.sink = {};
        if (p.kind == HostPath::Kind::Tcp)
            state.sink.tcp = p.tcp;
        else
            state.sink.udp = p.udp;
        state.codecCaps = p.hello.codecCaps;
        state.clientNatType = p.hello.natType;
        state.lastFrameId =
            (p.hello.flags & kHelloHasLastFrame) ? std::optional<uint32_t>(p.hello.lastFrameId) : std::nullopt;
        state.lastHelloUs = nowUs();
        state.keyRequested = true;
    }
    // Standby paths stay alive: the client scores them and moves the session
    // with SwitchPath instead of paying a fresh rendezvous and handshake.
    // Paths from another principal can never carry this session's nonce, and
    // the standby cap below bounds the resources they can hold.
    for (auto& other : paths) {
        if (other.get() == &p || other->drop)
            continue;
        other->active = false;
        other->ch.rtx.reset();  // queued app replies belong to the previous epoch
    }
    const uint32_t eff = effective();
    remoteflash::log::info("session activated over %s, effective allow 0x%x\n",
                           p.kind == HostPath::Kind::Tcp ? "tcp" : "udp", eff);
    remoteflash::log::event("state", "connected");
    return true;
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
        KeyReply reply;
        reply.clientPublicKey = h.publicKey;
        reply.version = kProtocolVersion;
        sendMessage(p, reply, false);
        return;
    }
    if (!p.ch.encrypted && p.haveKeys && p.handshakeEstablished && p.clientPublic == h.publicKey) {
        // KeyReply may have been lost; the same handshake still deserves
        // an answer, and there is no new state to derive.
        KeyReply reply{p.handshakeKeys.publicKey, p.clientPublic};
        if (identity.valid) {
            uint8_t transcript[kHandshakeTranscriptSize];
            buildHandshakeTranscript(transcript, reply);
            reply.hasSignature = identitySign(reply.signature.data(), {transcript, sizeof(transcript)}, identity.sk);
        }
        sendMessage(p, reply, false);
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
        if (!generateKeyPair(p.handshakeKeys))
            return;
        p.handshakeStartedUs = now;
        p.altKeys.clear();
        p.sessionUsedTemp = false;
        bool derived = false;
        for (const auto& candidate : passwords.validPasswords()) {
            SessionKeys ck;
            if (!deriveServerSessionKeys(ck, p.handshakeKeys, h.publicKey, candidate.value))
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
        p.haveKeys = true;
        p.handshakeEstablished = false;
        p.trialsLeft = 3;
        p.ch.resetStreams();
        // The endpoint is not adopted here when the key changed: this Hello's
        // source may be whoever forced the reset. The real peer's next Hello
        // carries the same key and then updates the address (one round trip).
    }
    KeyReply reply{p.handshakeKeys.publicKey, p.clientPublic};
    if (identity.valid) {
        uint8_t transcript[kHandshakeTranscriptSize];
        buildHandshakeTranscript(transcript, reply);
        reply.hasSignature = identitySign(reply.signature.data(), {transcript, sizeof(transcript)}, identity.sk);
    }
    sendMessage(p, reply, false);
    updateHelloMeta(p, h);
}

void HostNetwork::queuePasteResult(uint64_t seq, PasteStatus status) {
    if (!activePath)
        return;
    uint8_t m[32];
    const size_t n = buildPasteResult(m, seq, status);
    if (n)
        activePath->ch.rtx.queue({m, n});
}

PasteStatus HostNetwork::doPaste(uint64_t clock) {
    if (!(effective() & kCapPasteVersioned))
        return PasteStatus::Denied;
    std::lock_guard lk(clip.m);
    if (clip.appliedClock != clock || clip.appliedLocalGen != clip.localGen)
        return PasteStatus::Stale;
    injectPasteShortcut();
    return PasteStatus::Committed;
}

void HostNetwork::applyPendingMove() {
    if (!pendingMove || !activePath)
        return;
    if (pendingMove->afterOp == 0 || pendingMove->afterOp <= lastConsumedSeq) {
        injectPointerMove(pendingMove->x, pendingMove->y, monRect);
        pendingMove.reset();
    }
}

void HostNetwork::executeOp(const std::vector<uint8_t>& msg) {
    InputOpMsg op;
    if (!parseInputOp(msg, op))
        return;
    if (op.kind == InputOpKind::Paste) {
        queuePasteResult(op.seq, doPaste(op.clock));
        return;
    }
    injectInputOp(op, monRect);
    if (op.kind == InputOpKind::Button || op.kind == InputOpKind::Wheel) {
        lastPointerSeq = std::max(lastPointerSeq, op.pointerSeq);
        if (pendingMove && pendingMove->pointerSeq <= op.pointerSeq)
            pendingMove.reset();
        applyPendingMove();
    }
}

InputPipeline::Verdict HostNetwork::gate(uint64_t seq, const std::vector<uint8_t>& msg) {
    (void)seq;
    InputOpMsg op;
    if (!parseInputOp(msg, op))
        return InputPipeline::Verdict::ConsumeStale;
    if (op.kind == InputOpKind::ReleaseAll)
        return InputPipeline::Verdict::Execute;  // cleanup is always allowed
    if (op.auth.senderAllowRev > clientAuthz.revision())
        return InputPipeline::Verdict::Wait;  // AllowUpdate not here yet
    if (op.auth.receiverAllowRev > hostAllowRev)
        return InputPipeline::Verdict::Wait;
    if (op.auth.senderAllowRev < clientAuthz.revision() || op.auth.receiverAllowRev < hostAllowRev)
        return InputPipeline::Verdict::ConsumeStale;  // consume in order, never execute
    uint32_t required = 0;
    switch (op.kind) {
    case InputOpKind::Key: required = kCapKeyPhysical; break;
    case InputOpKind::CommitText:
    case InputOpKind::Edit: required = kCapTextEdit; break;
    case InputOpKind::Button:
    case InputOpKind::Wheel: required = kCapPointer; break;
    case InputOpKind::Paste: required = kCapPasteVersioned; break;
    default: break;
    }
    return (effective() & required) ? InputPipeline::Verdict::Execute : InputPipeline::Verdict::ConsumeStale;
}

void HostNetwork::runInputPipeline(uint64_t now) {
    std::vector<std::vector<uint8_t>> executed;
    bool fatal = false;
    inputPipe.tick(now, [this](uint64_t s, const std::vector<uint8_t>& m) { return gate(s, m); }, executed, fatal);
    if (fatal) {
        if (activePath)
            terminatePath(*activePath, "input sequence gap");
        return;
    }
    for (const auto& msg : executed)
        executeOp(msg);
    lastConsumedSeq = std::max(lastConsumedSeq, inputPipe.nextSeq() - 1);
    applyPendingMove();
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

void HostNetwork::queueClipResult(uint64_t clock, ClipStatus status) {
    if (!activePath)
        return;
    uint8_t m[32];
    const size_t n = buildClipResult(m, clock, status);
    if (n)
        activePath->ch.rtx.queue({m, n});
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
        r = meta ? handleFileMeta(files, {msg.data() + 1, msg.size() - 1})
                 : handleFileChunk(files, {msg.data() + 1, msg.size() - 1});
    }
    if (!activePath)
        return;
    uint8_t out[32];
    const size_t n = buildFileResult(out, r.fileId, r.part, r.status);
    if (n)
        activePath->ch.rtx.queue({out, n});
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
        if (cfg.bitrateCapMbps >= 1 && cfg.bitrateCapMbps <= 1000)
            g_shared.clientCapBitrateMbps.store(cfg.bitrateCapMbps);
        if (cfg.fpsCap >= 1 && cfg.fpsCap <= 240)
            g_shared.clientCapFps.store(static_cast<int>(cfg.fpsCap));
        remoteflash::log::info("session config: bitrate cap %u Mbps, fps cap %u\n", cfg.bitrateCapMbps,
                               static_cast<unsigned>(cfg.fpsCap));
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

void HostNetwork::handlePointerMove(HostPath& p, const PointerMoveMsg& move) {
    if (&p != activePath)
        return;
    if (move.auth.senderAllowRev != clientAuthz.revision() || move.auth.receiverAllowRev != hostAllowRev)
        return;
    if (!(effective() & kCapPointer))
        return;
    if (move.pointerSeq <= lastPointerSeq)
        return;
    lastPointerSeq = move.pointerSeq;
    if (move.afterOp == 0 || move.afterOp <= lastConsumedSeq) {
        injectPointerMove(move.x, move.y, monRect);
        if (pendingMove && pendingMove->pointerSeq <= move.pointerSeq)
            pendingMove.reset();
    } else if (!pendingMove || move.pointerSeq >= pendingMove->pointerSeq) {
        pendingMove = move;
    }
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
        const Hello h = readHello(r);
        if (r.ok())
            updateHelloMeta(p, h);  // metadata only; keys are already live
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
            endActiveSession("path switch", /*announce=*/false);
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
        if (n != kHelloDatagramSize || data[kPacketHeaderSize] != static_cast<uint8_t>(ControlType::Hello))
            return false;
        ByteReader r({data + kPacketHeaderSize, n - kPacketHeaderSize});
        if (static_cast<ControlType>(r.get<uint8_t>()) != ControlType::Hello)
            return false;
        const Hello h = readHello(r);
        if (!r.ok() || !r.rest().empty())
            return false;
        processHello(p, from, h);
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

// ------------------------------------------------------------------
// Relay registration, pairing and forwarding
// ------------------------------------------------------------------
void HostNetwork::handlePairOffer(const uint8_t* token, const uint8_t* mac, const Endpoint& fwd, bool tcp) {
    // An active session no longer defers a new pairing offer: a standby TCP
    // path is exactly what lets the client compare transports and switch
    // without a new rendezvous.
    remoteflash::log::info("pair offer (%s) via %s\n", tcp ? "tcp" : "udp", fwd.toString().c_str());
    if (!tcp) {
        std::memcpy(pairToken, token, remoteflash::relay::kTokenSize);
        hasPairMac = mac != nullptr;
        if (hasPairMac)
            std::memcpy(pairMac, mac, remoteflash::relay::kRelayTokenMacSize);
        forwarderEp = fwd;
        pairOfferUs = nowUs();
        lastBindUs = 0;
        remoteflash::log::info("paired via udp forwarder %s\n", fwd.toString().c_str());
        return;
    }
    // TCP forwarder session: close an unused candidate first, then dial.
    for (auto& other : paths) {
        if (other->kind == HostPath::Kind::Tcp && !other->drop && !other->active) {
            other->drop = true;
            if (other->tcp) {
                auto conn = other->tcp;
                other->tcp.reset();
                conn->close();
            }
        }
    }
    auto path = std::make_shared<HostPath>();
    path->id = nextPathId++;
    path->kind = HostPath::Kind::Tcp;
    path->udp = fwd;
    path->peerIp = fwd.ip;
    path->createdAtUs = nowUs();
    path->lastValidUs = path->createdAtUs;
    std::memcpy(path->bindToken, token, remoteflash::relay::kTokenSize);
    path->hasBindMac = mac != nullptr;
    if (path->hasBindMac)
        std::memcpy(path->bindMac, mac, remoteflash::relay::kRelayTokenMacSize);
    auto conn = std::make_shared<TcpConn>();
    path->tcp = conn;
    paths.push_back(path);
    std::weak_ptr<HostPath> weak = path;
    const bool ok = conn->start(
        fwd,
        [&, weak, conn, fwd] {
            sock.post([&, weak, conn, fwd] {
                if (shuttingDown.load())
                    return;
                auto p = weak.lock();
                if (!p || p->drop || p->tcp != conn)
                    return;
                uint8_t b[64];
                const size_t bn = remoteflash::relay::writeBind(b, p->bindToken, p->hasBindMac ? p->bindMac : nullptr);
                conn->sendRecord({b, bn}, /*priority=*/true);
                remoteflash::log::info("tcp candidate %llu bound to forwarder %s\n",
                                       static_cast<unsigned long long>(p->id), fwd.toString().c_str());
            });
        },
        [&, weak](const uint8_t* rec, size_t rn) {
            std::vector<uint8_t> copy(rec, rec + rn);
            sock.post([&, weak, copy = std::move(copy)] {
                if (shuttingDown.load())
                    return;
                if (auto p = weak.lock(); p && !p->drop)
                    handleSessionRecord(*p, copy.data(), copy.size(), nullptr);
            });
        },
        [&, weak, conn] {
            sock.post([&, weak, conn] {
                if (shuttingDown.load()) {
                    conn->close();
                    return;
                }
                auto p = weak.lock();
                if (p && p->tcp == conn)
                    dropPath(*p, "tcp connection closed");
                else
                    conn->close();
            });
        });
    if (!ok) {
        path->drop = true;
        remoteflash::log::warn("cannot dial tcp forwarder %s\n", fwd.toString().c_str());
    }
}

void HostNetwork::sendBind() {
    if (!forwarderEp)
        return;
    const uint64_t now = nowUs();
    // The relay slot must stay warm while any live path uses the forwarder,
    // not just while the session runs on it: it is a measured standby.
    bool relayPathAlive = false;
    for (const auto& p : paths)
        if (!p->drop && p->kind == HostPath::Kind::Udp && p->udp == *forwarderEp)
            relayPathAlive = true;
    if (now - pairOfferUs >= 30'000'000 && !relayPathAlive)
        return;
    if (now - lastBindUs < 2'000'000)
        return;
    lastBindUs = now;
    uint8_t msg[64];
    const size_t n = remoteflash::relay::writeBind(msg, pairToken, hasPairMac ? pairMac : nullptr);
    sock.send(*forwarderEp, {msg, n});
}

void HostNetwork::sendPunch() {
    if (!punchEp)
        return;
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
}

size_t HostNetwork::writeRegistration(std::span<uint8_t> out) {
    namespace relay = remoteflash::relay;
    size_t n = relay::writeRegister(out.data(), deviceId.c_str(), identity.pk);
    if (!accountCert.empty()) {
        if (accountCert.size() != relay::kDeviceCertSize ||
            out.size() < relay::kRegisterAccountSize + relay::kRegisterProofSize)
            return 0;
        n = relay::appendAccountAuth(out.data(), n, accountCert.data(), accountCert.size());
        randombytes_buf(out.data() + n, relay::kRegisterProofNonceSize);
        n += relay::kRegisterProofNonceSize;
        if (!identitySign(out.data() + n, out.first(n), identity.sk))
            return 0;
        return n + kIdentitySignatureSize;
    }
    if (!relayKey.empty())
        n = relay::appendAccessKeyAuth(out.data(), n, relayKey);
    return n;
}

void HostNetwork::sendRegistration() {
    const uint64_t now = nowUs();
    if (now - lastDailyCheckUs >= 60'000'000) {
        lastDailyCheckUs = now;
        if (const std::string rotated = passwords.rotateTempIfStale(); !rotated.empty()) {
            remoteflash::log::consoleOnly("access password: %s", rotated.c_str());
            remoteflash::log::event("password", rotated.c_str());
        }
    }
    if (!relayEp || !identity.valid)
        return;
    if (now - lastRegisterUs >= 10'000'000) {
        lastRegisterUs = now;
        uint8_t msg[remoteflash::relay::kRegisterAccountSize + remoteflash::relay::kRegisterProofSize];
        if (const size_t n = writeRegistration(msg))
            sock.send(*relayEp, {msg, n});
    }
    if (masterReady && masterTcp && now - lastTcpRegisterUs >= 10'000'000) {
        lastTcpRegisterUs = now;
        uint8_t msg[remoteflash::relay::kRegisterAccountSize + remoteflash::relay::kRegisterProofSize];
        if (const size_t n = writeRegistration(msg))
            masterTcp->sendRecord({msg, n});
    }
}

void HostNetwork::handleRegisterAck(remoteflash::relay::Status status) {
    // Registration replies are advisory until the master transport authenticates them.
    using Status = remoteflash::relay::Status;
    if (lastRegisterStatus == status)
        return;
    switch (status) {
    case Status::IdCollision:
        remoteflash::log::warn("master reported a device ID collision; retrying registration\n");
        break;
    case Status::Unauthorized:
        remoteflash::log::error("master rejected the relay credential; verify the relay key or device enrollment\n");
        remoteflash::log::event("relay", "unauthorized");
        break;
    case Status::IdMismatch:
        remoteflash::log::error("device id is bound to another host identity on the master\n");
        remoteflash::log::event("relay", "id-mismatch");
        break;
    case Status::Ok: remoteflash::log::event("relay", "registered"); break;
    default: return;
    }
    lastRegisterStatus = status;
}

void HostNetwork::handleRelayControl(const uint8_t* data, size_t n) {
    if (n >= remoteflash::relay::kPairOfferSize &&
        static_cast<remoteflash::relay::Type>(data[4]) == remoteflash::relay::Type::PairOffer) {
        const bool hasMac = n >= remoteflash::relay::kPairOfferMacSize;
        size_t off = 5 + remoteflash::relay::kTokenSize;
        const uint8_t* mac = nullptr;
        if (hasMac) {
            mac = data + off;
            off += remoteflash::relay::kRelayTokenMacSize;
        }
        Endpoint fwd;
        std::memcpy(&fwd.ip, data + off, 4);
        fwd.port = static_cast<uint16_t>((data[off + 4] << 8) | data[off + 5]);
        handlePairOffer(data + 5, mac, fwd, false);
        return;
    }
    if (!forceRelay && n >= remoteflash::relay::kPeerInfoSize &&
        static_cast<remoteflash::relay::Type>(data[4]) == remoteflash::relay::Type::PeerInfo) {
        if (activePath)
            return;
        Endpoint ep;
        std::memcpy(&ep.ip, data + 5, 4);
        ep.port = static_cast<uint16_t>((data[9] << 8) | data[10]);
        punchEp = ep;
        punchUntilUs = nowUs() + 10'000'000;
        lastPunchUs = 0;
        remoteflash::log::info("hole punching towards %s\n", ep.toString().c_str());
        return;
    }
    if (n != remoteflash::relay::kRegisterAckSize ||
        static_cast<remoteflash::relay::Type>(data[4]) != remoteflash::relay::Type::RegisterAck)
        return;
    handleRegisterAck(static_cast<remoteflash::relay::Status>(data[5]));
}

void HostNetwork::handleMasterTcpRecord(const uint8_t* rec, size_t n) {
    if (n < remoteflash::relay::kHeaderSize + 1 || !remoteflash::relay::isControl(rec, n))
        return;
    const auto type = static_cast<remoteflash::relay::Type>(rec[4]);
    if (type == remoteflash::relay::Type::PairOffer && n >= remoteflash::relay::kPairOfferSize) {
        const bool hasMac = n >= remoteflash::relay::kPairOfferMacSize;
        size_t off = 5 + remoteflash::relay::kTokenSize;
        const uint8_t* mac = nullptr;
        if (hasMac) {
            mac = rec + off;
            off += remoteflash::relay::kRelayTokenMacSize;
        }
        Endpoint fwd;
        std::memcpy(&fwd.ip, rec + off, 4);
        fwd.port = static_cast<uint16_t>((rec[off + 4] << 8) | rec[off + 5]);
        handlePairOffer(rec + 5, mac, fwd, true);
    } else if (type == remoteflash::relay::Type::RegisterAck && n == remoteflash::relay::kRegisterAckSize) {
        handleRegisterAck(static_cast<remoteflash::relay::Status>(rec[5]));
    }
}

void HostNetwork::ensureMasterTcp() {
    if (!relayEp || !identity.valid || masterTcp)
        return;
    const uint64_t now = nowUs();
    if (now < masterRetryUs)
        return;
    auto conn = std::make_shared<TcpConn>();
    masterTcp = conn;
    const Endpoint dest = *relayEp;
    const bool ok = conn->start(
        dest,
        [&, conn] {
            sock.post([&, conn] {
                if (shuttingDown.load())
                    return;
                if (masterTcp != conn)
                    return;
                masterReady = true;
                lastTcpRegisterUs = 0;
                remoteflash::log::info("registered with master over tcp\n");
            });
        },
        [&, conn](const uint8_t* rec, size_t n) {
            std::vector<uint8_t> copy(rec, rec + n);
            sock.post([&, conn, copy = std::move(copy)] {
                if (shuttingDown.load())
                    return;
                if (masterTcp == conn)
                    handleMasterTcpRecord(copy.data(), copy.size());
            });
        },
        [&, conn] {
            sock.post([&, conn] {
                if (shuttingDown.load()) {
                    conn->close();
                    return;
                }
                masterReady = false;
                if (masterTcp == conn)
                    masterTcp.reset();
                conn->close();
                masterRetryUs = nowUs() + 2'000'000;
            });
        });
    if (!ok) {
        masterTcp.reset();
        masterRetryUs = now + 2'000'000;
    }
}

// ------------------------------------------------------------------
// UDP receive
// ------------------------------------------------------------------
void HostNetwork::handleUdp(const Endpoint& from, const uint8_t* data, size_t n) {
    if (relayEp && from.ip == relayEp->ip && natProbe.feed(from, data, n))
        return;
    if (n >= 5 && relayEp && from == *relayEp && remoteflash::relay::isControl(data, n)) {
        handleRelayControl(data, n);
        return;
    }
    if (forceRelay && relayEp && !(forwarderEp && from == *forwarderEp))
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

void HostNetwork::housekeeping() {
    const uint64_t now = nowUs();
    if (natProbe.started() && !natProbe.done()) {
        Endpoint dest[2];
        uint8_t probes[2][remoteflash::relay::kNatProbeSize];
        if (const int count = natProbe.poll(now, dest, probes))
            for (int i = 0; i < count; ++i)
                sock.send(dest[i], {probes[i], remoteflash::relay::kNatProbeSize});
    }
    if (natProbe.done() && !natTypeLogged) {
        natTypeLogged = true;
        remoteflash::log::info("nat type: %s\n", natTypeName(natProbe.type()));
    }
    ensureMasterTcp();
    sendRegistration();
    sendPunch();
    sendBind();
    // Input injection and cursor polling are desktop-scoped: on the
    // lock/UAC desktop this thread has to be attached to it or every
    // SendInput silently lands nowhere. Throttled internally.
    followInputDesktop();
    pollCursor();

    for (auto& p : paths) {
        if (p->drop)
            continue;
        if (p->active) {
            if (now - p->lastValidUs > kClientTimeoutUs) {
                dropPath(*p, "client timed out");
                continue;
            }
        } else if (p->ch.encrypted ? (now - p->lastValidUs > 45'000'000) : (now - p->createdAtUs > 15'000'000)) {
            dropPath(*p, "candidate expired");
            continue;
        }
        pumpReliable(*p, now);
    }

    if (activePath) {
        runInputPipeline(now);
        pumpClipboard(*activePath);
        if (now - lastClipSweepUs > 5'000'000) {
            lastClipSweepUs = now;
            activePath->ch.rrx.sweep(now);
            for (auto it = files.begin(); it != files.end();) {
                if (now - it->second.lastTouchedUs > 60'000'000) {
                    if (it->second.received == it->second.chunkCount)
                        remoteflash::log::debug("file transfer: %s completion record expired\n",
                                                it->second.displayName.c_str());
                    else
                        remoteflash::log::warn("file transfer: %s incomplete, sender vanished - keeping partial file\n",
                                               it->second.displayName.c_str());
                    it->second.out.close();
                    it = files.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    // Drop expired authorization staging.
    while (!pendingApps.empty() && now - pendingApps.front().receivedUs > kPendingAppAgeUs)
        pendingApps.pop_front();

    paths.erase(std::remove_if(paths.begin(), paths.end(), [](const auto& p) { return p->drop; }), paths.end());
}

void HostNetwork::run() {
    if (relayEp && !forceRelay)
        natProbe.start(*relayEp, nowUs());

    sock.setHousekeeping([this] { housekeeping(); }, 2);

    if (!sock.open(hostPort,
                   [this](const Endpoint& from, const uint8_t* data, size_t n) { handleUdp(from, data, n); })) {
        remoteflash::log::error("cannot bind UDP port %u\n", hostPort);
        g_shared.run = false;
        return;
    }
    remoteflash::log::info("listening on UDP %u\n", hostPort);
    remoteflash::log::event("state", "listening");
    while (g_shared.run)
        Sleep(50);

    // Session state and TcpConn::close() belong to the UDP loop thread. Closing
    // from here raced the housekeeping pass and the posted onClosed tasks,
    // which close the same connections on the loop thread.
    std::promise<void> shutdownDone;
    sock.post([&] {
        shuttingDown.store(true);
        if (activePath && activePath->ch.encrypted) {
            for (int i = 0; i < 3; ++i)
                sendMessage(*activePath, Bye{});
        }
        if (masterTcp) {
            auto conn = masterTcp;
            masterTcp.reset();
            conn->close();
        }
        for (auto& p : paths) {
            if (p->tcp) {
                auto conn = p->tcp;
                p->tcp.reset();
                conn->close();
            }
        }
        shutdownDone.set_value();
    });
    shutdownDone.get_future().wait();
    sock.close();
}

}  // namespace

void networkThread(UvSocket& sock, uint16_t hostPort, ClientState& state, SendStore& store, uint16_t session,
                   std::atomic<uint64_t>& videoSeq, RECT monRect, Passwords& passwords, std::optional<Endpoint> relayEp,
                   std::string deviceId, bool forceRelay, ClipboardState& clip, const HostIdentity& identity,
                   std::string relayKey, std::vector<uint8_t> accountCert) {
    HostNetwork net(sock, hostPort, state, store, session, videoSeq, monRect, passwords, std::move(relayEp),
                    std::move(deviceId), forceRelay, clip, identity, std::move(relayKey), std::move(accountCert));
    net.run();
}
