#include "stream_client.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "remoteflash/log.h"
#include "remoteflash/clock.h"
#include "remoteflash/crypto.h"
#include "remoteflash/known_hosts.h"
#include "remoteflash/nat_probe.h"
#include "remoteflash/path_quality.h"
#include "remoteflash/protocol.h"
#include "remoteflash/relay_protocol.h"
#include "remoteflash/relay_auth.h"
#include "remoteflash/reliable.h"
#include "remoteflash/secure_channel.h"
#include "remoteflash/session_state.h"
#include "remoteflash/uv_tcp.h"

namespace remoteflash {

namespace {

std::string knownHostsPath(const std::string& stateDir) {
    if (!stateDir.empty())
        return stateDir + "/known_hosts";
    if (const char* appdata = std::getenv("APPDATA"))
        return std::string(appdata) + "\\remoteflash\\known_hosts";
    return {};
}

// The host releases a silent client after 3 s (kClientTimeoutUs), so an active
// path that stops authenticating is already gone on the other side. Retrying
// the handshake on that address can never recover a NAT rebinding or an
// interface switch; the session has to go back through the master for a fresh
// token and PeerInfo. Give one in-flight exchange the benefit of the doubt,
// then tear the dead path down.
constexpr uint64_t kActivePathLossUs = 4'000'000;
// Pings run every second. Receiving media while replies stop arriving means
// only the client->host direction is dead; that is just as unusable.
constexpr uint64_t kHeartbeatLossUs = 5'000'000;

}  // namespace

// v3 client session core.
//
// All session state is single-threaded on the UDP socket's libuv loop; TCP
// records are marshalled in through UvSocket::post (or the parked frame's
// fallback queue when the UDP socket never came up at all).
//
// Path model: transport candidates race. UDP (relay-paired, optionally
// upgraded to punched-direct) starts first; 2 s without any bidirectional
// proof fires one TCP lookup. Proof = an authenticated Pong answering OUR
// Ping. The first proved candidate owns the single SessionOpen; the host's
// reply activates exactly one session and retires the rest. A full-load UDP
// probe (no first frame within the window) can then hand the live session
// over to a fresh TCP candidate: Bye on the old path, SessionOpen on the new.
// A live path that stops answering is never re-handshaken in place: the host
// has already timed it out, and after a NAT/interface change the address
// itself is gone. The epoch ends and rendezvous restarts for a fresh token,
// PeerInfo and punch.
// The client session state machine. Its state is single-threaded on the UDP
// socket's libuv loop (receive callback, housekeeping timer and posted tasks);
// run() owns the socket lifetime from the parked net thread, and becomes the
// session thread itself when the UDP socket never came up.
class StreamClient::NetSession {
public:
    NetSession(StreamClient& client, const Endpoint& hostEp, const Endpoint& masterUdp, const Endpoint& masterTcp)
        : client(client), hostEp(hostEp), masterUdp(masterUdp), masterTcp(masterTcp) {}

    void run();

private:
    StreamClient& client;
    Endpoint hostEp;     // IP-mode direct UDP target
    Endpoint masterUdp;  // rendezvous over UDP (also the NAT probe peer)
    Endpoint masterTcp;  // rendezvous over TCP (same address, TCP transport)

    // Test hook: REMOTEFLASH_DROP_PERCENT=5 drops 5% of video packets.
    const int dropPercent = [] {
        const char* v = std::getenv("REMOTEFLASH_DROP_PERCENT");
        return v ? std::atoi(v) : 0;
    }();
    // Test hook for the acceptance matrix's "UDP completely disabled" case:
    // device-id mode then has to reach the session over the TCP plane.
    const bool tcpOnly = std::getenv("REMOTEFLASH_TCP_ONLY") != nullptr;
    unsigned dropState = 1;

    // ------------------------------------------------------------------
    // Shared receive-side state
    // ------------------------------------------------------------------
    Reassembler reassembler;
    std::vector<CompleteFrame> complete;
    std::optional<uint16_t> videoSession;
    uint64_t nextVideoSeq = 0;
    uint8_t plain[kMaxDatagram + 64];
    int64_t bestRttUs = std::numeric_limits<int64_t>::max();
    uint64_t feedbackWindowStartUs = nowUs();
    uint64_t feedbackReceived = 0, feedbackLost = 0, feedbackLossBase = 0;
    unsigned pongSamples = 0;

    // ------------------------------------------------------------------
    // Candidates
    // ------------------------------------------------------------------
    enum class Xport : uint8_t { Udp, Tcp };

    struct Candidate {
        uint64_t id = 0;
        Xport xport = Xport::Udp;
        Endpoint udp{};  // UDP destination; TCP: the forwarder endpoint (display)
        std::shared_ptr<TcpConn> tcp;
        uint8_t bindToken[remoteflash::relay::kTokenSize] = {};
        uint8_t bindMac[remoteflash::relay::kRelayTokenMacSize] = {};
        bool hasBindMac = false;
        bool hasToken = false;
        bool tcpBound = false;  // Bind has been queued on the TCP stream
        KeyPair kp;
        std::optional<std::array<uint8_t, 32>> verifiedHostKey;
        SecureChannel ch;  // keys, sequences, replay windows, reliable streams
        bool proofed = false;  // authenticated Pong answered our Ping
        bool active = false;
        bool quiet = false;  // session moved away: no app traffic, keep probing
        bool drop = false;
        bool relay = false;  // UDP through the forwarder
        bool direct = false; // UDP to the punched host endpoint
        uint64_t createdAtUs = 0;
        uint64_t lastHelloUs = 0, lastValidUs = 0, lastPingUs = 0, lastBindUs = 0;
        uint64_t lastPongUs = 0;  // last authenticated Pong (bidirectional proof)
        uint64_t pingTs = 0;
        uint32_t pingSeq = 0;
        uint32_t txRecords = 0;  // control records sent on this path
        uint32_t rxRecords = 0;  // authenticated control records received
        PathQuality quality;
        uint64_t betterSinceUs = 0;    // challenger has held its lead since
        uint64_t cooldownUntilUs = 0;  // no switch onto this path before then
        bool validSinceKeys = false;
        RemoteAuthz host;  // the host's caps/allow/revision as we know them
        std::optional<AllowUpdateMsg> stagedAllow;  // updates before activation
        // Bind always targets the relay forwarder; c.udp then points there too
        // for a relay candidate, or at the punched endpoint for a direct one.
        std::optional<Endpoint> bindEp;
    };

    std::vector<std::shared_ptr<Candidate>> cands;
    uint64_t nextCandId = 1;
    Candidate* pending = nullptr;        // carries our SessionOpen, awaiting reply
    Candidate* active = nullptr;         // the activated session

    // Path switch: the client asks the host to release the live session on the
    // target path, then re-opens on that path. The old path stays alive as a
    // standby during the handover and afterwards.
    enum class SwitchPhase : uint8_t { None, WaitAck, WaitOpen };
    SwitchPhase switchPhase = SwitchPhase::None;
    Candidate* switchTarget = nullptr;
    uint64_t switchStartedUs = 0;
    uint64_t lastOpenSentUs = 0;
    uint64_t lastSwitchUs = 0;
    bool udpMediaStalled = false;  // full-load probe verdict for the live UDP path
    uint64_t lastTcpStandbyLookupUs = 0;
    uint64_t nextTcpStandbyUs = 0;
    // The client picks a nonce once; it is the session's identity across
    // re-activations, so a standby path can prove it belongs to this client.
    uint64_t sessionNonce = 0;
    uint64_t netChangeSeen = 0;
    uint64_t netSuspectUntilUs = 0;  // short loss windows right after a change
    // Acceptance hook: force one measured path switch after activation so the
    // SwitchPath/SessionOpen handover can be exercised on loopback. The value
    // is a delay in milliseconds (default 3000).
    const uint64_t forceSwitchAfterUs = [] {
        const char* v = std::getenv("REMOTEFLASH_FORCE_SWITCH");
        if (!v)
            return uint64_t{0};
        const long ms = std::atol(v);
        return static_cast<uint64_t>(ms > 0 ? ms : 3000) * 1000;
    }();
    bool forcedSwitchDone = false;

    uint64_t firstLookupUs = 0;
    uint64_t lastTicketCheckUs = 0;  // account ticket file poll
    uint64_t udpLookupSentUs = 0;  // 0: first lookup goes out immediately
    uint64_t udpPairedAtUs = 0;
    bool tcpRaceTriggered = false;
    uint64_t tcpLookupNextUs = 0;
    bool udpPathDead = false;
    bool tcpPlaneEnabled = false;  // set after UDP open attempt: id mode + relay

    // Identity pinning (TOFU), same semantics as v2.
    const std::string knownHosts = knownHostsPath(client.stateDir_);
    std::optional<std::array<uint8_t, 32>> pinnedHostKey =
        client.idMode_ ? loadHostKeyPin(knownHosts, client.deviceId_) : std::optional<std::array<uint8_t, 32>>{};
    std::optional<std::array<uint8_t, 32>> expectedHostKey = pinnedHostKey;
    uint64_t lastVersionErrorUs = 0;

    NatProbe natProbe;
    bool natTypeLogged = false;

    // ------------------------------------------------------------------
    // Local authorization / sequencing state
    // ------------------------------------------------------------------
    const uint32_t myCaps = kCapKeyPhysical | kCapTextEdit | kCapPointer | kCapClipToHost | kCapClipFromHost |
                            kCapPasteVersioned | kCapFileUpload;
    bool clipboardOn = true;
    uint64_t localAllowRev = 1;
    uint32_t localAllow = 0;
    ClipClock clipClock{ClipOrigin::Client};
    uint64_t appliedClock = 0;
    uint8_t appliedOrigin = 0;
    uint8_t appliedStatus = 0;
    uint64_t nextInputSeq = 1;
    uint64_t nextPointerSeq = 1;
    uint64_t lastButtonOpSeq = 0;
    uint64_t configRev = 0;
    uint64_t cfgSeenGeneration = 0;
    uint64_t lastKeyReqSentUs = 0;
    uint64_t lastReliableSweepUs = 0;
    std::optional<std::vector<uint8_t>> openPending;    // SessionOpen awaiting the rtx window
    std::optional<std::vector<uint8_t>> allowPending;   // AllowUpdate awaiting the window
    std::optional<std::vector<uint8_t>> configPending;  // SessionConfig awaiting the window
    uint64_t configPendingGeneration = 0;               // generation encoded in configPending
    std::vector<uint8_t> sessionOpenRequest;            // exact request for this session epoch
    struct FileSend {
        std::ifstream in;
        std::string name;
        uint32_t fileId = 0;
        uint64_t size = 0;
        uint32_t chunkCount = 0;
        uint32_t nextChunk = 0;
        std::vector<uint8_t> metaMsg;  // kept until the reliable layer accepts it
        bool metaAccepted = false;     // FileResult(part=meta, Accepted) arrived
        uint64_t bytesDone = 0;
        std::unordered_set<uint32_t> partsAccepted;   // host-confirmed chunk indices
        std::unordered_map<uint32_t, uint32_t> chunkQueued;  // reliable msg id -> chunk index
        bool finished() const {
            return metaAccepted && nextChunk == chunkCount && chunkQueued.empty() && partsAccepted.size() == chunkCount;
        }
    };
    std::optional<FileSend> fileSend;
    struct PathProbe {
        bool running = false;
        int fullFailRounds = 0;
        uint64_t id = 0;  // 0 = round not started yet
        uint64_t sentAtUs = 0;
        uint64_t waitUs = 0;
        bool sawSent = false;
        bool sawData = false;
    } pathProbe;
    uint64_t probeCooldownUs = 0;
    bool firstFrameSeen = false;
    uint64_t activatedAtUs = 0;
    // Consecutive handshakes that completed the key exchange but never carried
    // one authenticated record: the host is rejecting this credential.
    int unauthenticatedHandshakes = 0;
    // ------------------------------------------------------------------
    // Marshalling: TCP callbacks hop onto the single session thread.
    // ------------------------------------------------------------------
    std::mutex taskMutex;
    std::deque<std::function<void()>> fallbackTasks;
    bool udpAlive = false;
    // ------------------------------------------------------------------
    // TCP plane: transient master lookup jobs + forwarder candidates
    // ------------------------------------------------------------------
    struct MasterJob {
        std::shared_ptr<TcpConn> conn;
        uint64_t startedUs = 0;
    };
    std::vector<std::shared_ptr<MasterJob>> masterJobs;

    uint32_t computeAllow();
    void runOnLoop(std::function<void()> fn);
    void updateEffective();
    auto makeCandidate(Xport xp) -> std::shared_ptr<Candidate>;
    bool sendRecord(Candidate& c, std::span<const uint8_t> payload);
    template <typename Msg>
    bool sendMessage(Candidate& c, const Msg& msg);
    void resetCandidateKeys(Candidate& c);
    void closeCandidateTcp(Candidate& c);
    void killCandidate(Candidate& c);
    void purgeCandidates();
    bool tcpCandidateLive();
    bool anyUdpProofed();
    void deactivateSession(const char* why);
    void activateSession(Candidate& c);
    void noteUnauthenticatedHandshake();
    void dispatchReliable(Candidate& c, std::vector<uint8_t>& msg);
    void dispatchControlRecord(Candidate& c, const uint8_t* buf, size_t n);
    void handleVideoRecord(Candidate& c, const uint8_t* buf, size_t n);
    void handleSessionRecord(Candidate& c, const uint8_t* buf, size_t n);
    void startTcpCandidate(const uint8_t* token, const uint8_t* mac, const Endpoint& fwd);
    bool decodeLookupReply(const uint8_t* buf, size_t n, Endpoint& fwd, std::optional<std::array<uint8_t, 32>>& keyOpt,
                           const uint8_t*& mac);
    void handleMasterTcpRecord(const uint8_t* rec, size_t n);
    void startTcpLookup();
    void beginSwitch(Candidate& target, const char* why);
    void cancelSwitch(const char* why);
    void openOnPending();
    Candidate* bestStandby(uint64_t now);
    void publishPathStats();
    void requestTcpFailover(const char* why);
    void handleUdpLookupReply(const uint8_t* buf, size_t n);
    void handleUdp(const Endpoint& from, const uint8_t* buf, size_t n);
    void pumpReliable(Candidate& c, uint64_t now);
    void housekeeping();
};

uint32_t StreamClient::NetSession::computeAllow() {
    uint32_t a = kCapKeyPhysical | kCapTextEdit | kCapPointer | kCapFileUpload;
    if (clipboardOn)
        a |= kCapClipToHost | kCapClipFromHost | kCapPasteVersioned;
    return a;
}

void StreamClient::NetSession::runOnLoop(std::function<void()> fn) {
    if (udpAlive)
        client.sock_.post(std::move(fn));
    else {
        std::lock_guard lk(taskMutex);
        fallbackTasks.push_back(std::move(fn));
    }
}

void StreamClient::NetSession::updateEffective() {
    if (!active) {
        client.effectiveAllow_.store(0);
        return;
    }
    const AuthzSnapshot local{myCaps, localAllow, localAllowRev};
    client.effectiveAllow_.store(remoteflash::effectiveAllow(local, active->host.snapshot()));
}

auto StreamClient::NetSession::makeCandidate(Xport xp) -> std::shared_ptr<Candidate> {
    auto c = std::make_shared<Candidate>();
    c->id = nextCandId++;
    c->xport = xp;
    c->createdAtUs = nowUs();
    c->lastValidUs = c->createdAtUs;
    generateKeyPair(c->kp);
    cands.push_back(c);
    return c;
}

bool StreamClient::NetSession::sendRecord(Candidate& c, std::span<const uint8_t> payload) {
    if (c.drop)
        return false;
    uint8_t wire[kMaxDatagram + 64];
    const size_t n = c.ch.sealControl(wire, payload, c.ch.encrypted);
    if (!n)
        return false;
    ++c.txRecords;
    const std::span<const uint8_t> out{wire, n};
    if (c.xport == Xport::Udp) {
        if (udpPathDead)
            return false;
        client.sock_.send(c.udp, out);
        return true;
    }
    return c.tcp && c.tcp->sendRecord(out, /*priority=*/true) == TcpConn::SendResult::Accepted;
}

template <typename Msg>
bool StreamClient::NetSession::sendMessage(Candidate& c, const Msg& msg) {
    uint8_t payload[kMaxDatagram];
    ByteWriter w(payload);
    write(w, msg);
    return w.ok() && sendRecord(c, {payload, w.size()});
}

void StreamClient::NetSession::resetCandidateKeys(Candidate& c) {
    c.ch.reset();
    c.proofed = false;
    c.validSinceKeys = false;
    c.quality = PathQuality();
    generateKeyPair(c.kp);  // fresh handshake epoch
    c.lastHelloUs = 0;
    c.lastPingUs = 0;
    c.lastPongUs = 0;
    c.pingTs = 0;
    c.host.reset();
    c.stagedAllow.reset();
}

void StreamClient::NetSession::closeCandidateTcp(Candidate& c) {
    if (!c.tcp)
        return;
    auto tcp = c.tcp;
    c.tcp.reset();
    runOnLoop([tcp] { tcp->close(); });  // never inline: may run on the tcp loop thread
}

void StreamClient::NetSession::killCandidate(Candidate& c) {
    if (c.drop)
        return;
    remoteflash::log::info("client: dropping %s candidate %llu\n", c.xport == Xport::Tcp ? "tcp" : "udp",
                           static_cast<unsigned long long>(c.id));
    c.drop = true;
    if (&c == pending)
        pending = nullptr;
    if (&c == switchTarget) {
        switchTarget = nullptr;
        switchPhase = SwitchPhase::None;
        openPending.reset();
        if (active)
            active->quiet = false;  // the handover died: resume the old path
    }
    if (&c == active)
        deactivateSession("candidate dropped");
    closeCandidateTcp(c);
}

void StreamClient::NetSession::purgeCandidates() {
    for (auto it = cands.begin(); it != cands.end();) {
        if ((*it)->drop)
            it = cands.erase(it);
        else
            ++it;
    }
}

bool StreamClient::NetSession::tcpCandidateLive() {
    for (const auto& c : cands)
        if (c->xport == Xport::Tcp && !c->drop)
            return true;
    return false;
}

bool StreamClient::NetSession::anyUdpProofed() {
    for (const auto& c : cands)
        if (c->xport == Xport::Udp && !c->drop && c->proofed)
            return true;
    return false;
}

void StreamClient::NetSession::noteUnauthenticatedHandshake() {
    // The KeyReply is plaintext and signed, so the host is reachable and speaks
    // our protocol version; only the encrypted records go unanswered. Both
    // sides derive the session keys from the password, so this can only mean
    // the host holds a different one (a typo, or a temporary password that
    // rotated). Give one more handshake the benefit of the doubt for a one-way
    // loss burst, then stop instead of retrying forever: the same password
    // cannot start working, and every attempt spends the host's per-IP auth
    // budget (auth_limiter.h), which also locks out other clients behind the
    // same NAT. The platform layer reports failReason and stops the session.
    if (++unauthenticatedHandshakes < 2 || client.stats.failReason.load() != kSessionFailNone)
        return;
    remoteflash::log::error(
        "client: key exchange completes but the host authenticates nothing; wrong or rotated password\n");
    client.stats.failReason = kSessionFailAuth;
    client.run_ = false;
}

void StreamClient::NetSession::deactivateSession(const char* why) {
    remoteflash::log::info("client: session down (%s)\n", why);
    if (active) {
        active->active = false;
        active->quiet = false;
        resetCandidateKeys(*active);  // the old epoch can never resume
    }
    active = nullptr;
    pending = nullptr;
    switchPhase = SwitchPhase::None;
    switchTarget = nullptr;
    lastOpenSentUs = 0;
    client.stats.activated = false;
    client.stats.overTcp = false;
    client.stats.rttUs = -1;
    client.stats.pathKind = -1;
    client.stats.qualityScore = 0;
    client.stats.udpMediaStalled = false;
    firstFrameSeen = false;
    pathProbe = {};
    udpMediaStalled = false;
    nextInputSeq = 1;
    nextPointerSeq = 1;
    lastButtonOpSeq = 0;
    configRev = 0;
    cfgSeenGeneration = 0;
    appliedClock = 0;
    clipClock.reset();
    openPending.reset();
    allowPending.reset();
    configPending.reset();
    configPendingGeneration = 0;
    sessionOpenRequest.clear();
    localAllow = computeAllow();
    localAllowRev = 1;
    reassembler = Reassembler();
    videoSession.reset();
    nextVideoSeq = 0;
    client.decoderNeedsKey_ = true;
    bestRttUs = std::numeric_limits<int64_t>::max();
    pongSamples = 0;
    // A disconnected session goes back through the master: the pairing token
    // and both NAT mappings from the previous epoch may be gone. Look up
    // immediately; the TCP race restarts after the usual UDP head start.
    udpLookupSentUs = 0;
    udpPairedAtUs = 0;
    tcpLookupNextUs = 0;
    if (udpPathDead) {
        tcpRaceTriggered = true;
        firstLookupUs = nowUs();
    } else {
        tcpRaceTriggered = false;
        firstLookupUs = 0;
    }
    {
        std::lock_guard lk(client.inputMutex_);
        client.opIn_.clear();
    }
    updateEffective();
}

void StreamClient::NetSession::activateSession(Candidate& c) {
    if (!pinnedHostKey && c.verifiedHostKey) {
        pinnedHostKey = c.verifiedHostKey;
        expectedHostKey = pinnedHostKey;
        saveHostKeyPin(knownHosts, client.deviceId_, *pinnedHostKey);
        for (auto& other : cands) {
            if (other->ch.encrypted && other->verifiedHostKey != pinnedHostKey)
                killCandidate(*other);
        }
    }
    if (active && active != &c) {
        auto* old = active;
        old->active = false;
        old->quiet = false;
        old->ch.rtx.reset();  // abandoned app traffic; the path stays a standby
        remoteflash::log::info("client: session moved to the %s path\n",
                               c.xport == Xport::Tcp ? "tcp" : (c.direct ? "direct udp" : "relay udp"));
    }
    active = &c;
    c.active = true;
    c.quiet = false;
    pending = nullptr;
    openPending.reset();
    sessionOpenRequest.clear();
    if (switchTarget == &c)
        lastSwitchUs = nowUs();
    switchTarget = nullptr;
    switchPhase = SwitchPhase::None;
    lastOpenSentUs = 0;
    pathProbe = {};
    udpMediaStalled = false;
    client.stats.activated = true;
    client.stats.overTcp = c.xport == Xport::Tcp;
    client.stats.failReason = kSessionFailNone;
    unauthenticatedHandshakes = 0;
    activatedAtUs = nowUs();
    firstFrameSeen = false;
    nextInputSeq = 1;
    nextPointerSeq = 1;
    lastButtonOpSeq = 0;
    configRev = 0;
    cfgSeenGeneration = 0;
    appliedClock = 0;
    clipClock.reset();
    configPending.reset();
    configPendingGeneration = 0;
    reassembler = Reassembler();
    videoSession.reset();
    nextVideoSeq = 0;
    feedbackReceived = feedbackLost = 0;
    feedbackLossBase = reassembler.lossEvents();
    // A staged AllowUpdate may already have arrived in the activation
    // burst window; fold it in before publishing our own.
    if (c.stagedAllow) {
        bool reset = false;
        c.host.applyUpdate(c.stagedAllow->revision, c.stagedAllow->allow, reset);
        c.stagedAllow.reset();
    }
    // The host snapshot is installed now, so this is the first moment the
    // effective permission set is knowable. The host never publishes an
    // AllowUpdate of its own (its allow is fixed), so without this call
    // effectiveAllow_ stays at zero for the whole session: pointer moves,
    // host->client clipboard and the FFI clipboard writes would all be
    // silently denied.
    updateEffective();
    {
        uint8_t m[24];
        const size_t n = buildAllowUpdate(m, localAllowRev, localAllow);
        if (n)
            allowPending = std::vector<uint8_t>(m, m + n);
    }
    client.decoderNeedsKey_ = true;
    publishPathStats();
    remoteflash::log::info("client: session activated on candidate %llu (%s)\n", static_cast<unsigned long long>(c.id),
                           c.xport == Xport::Tcp ? "tcp" : (c.direct ? "direct udp" : "relay udp"));
    // Other proofed paths stay as standbys: they are the candidates a quality
    // switch or a network change picks from. Unproved candidates age out.
    // Media config is re-published by the housekeeping pump on the first
    // tick: cfgSeenGeneration was reset, so it cannot be stale.
}

// ------------------------------------------------------------------
// Reliable application-message dispatch (complete messages)
// ------------------------------------------------------------------
void StreamClient::NetSession::dispatchReliable(Candidate& c, std::vector<uint8_t>& msg) {
    switch (static_cast<ReliableApp>(msg[0])) {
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
        if (&c != active)
            break;
        ClipUpdateMsg clip;
        if (!parseClipUpdate(msg, clip))
            break;
        const uint32_t eff = client.effectiveAllow_.load();
        bool apply = true;
        uint8_t status = static_cast<uint8_t>(ClipStatus::Applied);
        if (clip.auth.senderAllowRev > c.host.revision() || clip.auth.receiverAllowRev > localAllowRev)
            break;  // future state: ignore outright
        if (clip.auth.senderAllowRev < c.host.revision() || clip.auth.receiverAllowRev < localAllowRev) {
            status = static_cast<uint8_t>(ClipStatus::Stale);
            apply = false;
        } else if (!(eff & kCapClipFromHost)) {
            status = static_cast<uint8_t>(ClipStatus::Denied);
            apply = false;
        }
        if (apply) {
            clipClock.observeRemote(clip.clock);
            const uint8_t origin = ClipOrigin::Host;
            if (appliedClock != 0 && !ClipClock::newer(clip.clock, origin, appliedClock, appliedOrigin)) {
                status = appliedStatus;  // already-applied version: repeat its result
                apply = false;
            } else if (clip.data.size() > kClipTextMaxBytes) {
                status = static_cast<uint8_t>(ClipStatus::Failed);
                apply = false;
            } else {
                appliedClock = clip.clock;
                appliedOrigin = origin;
                appliedStatus = static_cast<uint8_t>(ClipStatus::Applied);
                std::lock_guard lk(client.clipMutex_);
                client.clipIn_.push_back(
                    {clip.clock, clip.mode,
                     std::string(reinterpret_cast<const char*>(clip.data.data()), clip.data.size())});
                while (client.clipIn_.size() > 4)
                    client.clipIn_.pop_front();
                remoteflash::log::info("client: clipboard update clock %llu mode %u (%zu bytes)\n",
                                       static_cast<unsigned long long>(clip.clock), clip.mode, clip.data.size());
                if (clip.mode == static_cast<uint8_t>(ClipMode::Clear)) {
                    // Nothing for the UI to attempt: the result is now.
                    uint8_t m[32];
                    const size_t n = buildClipResult(m, clip.clock, ClipStatus::Applied);
                    if (n)
                        c.ch.rtx.queue({m, n});
                }
                // Text results come back after the UI applies the content.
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
        if (&c != active)
            break;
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
        if (&c != active || !fileSend)
            break;
        FileResultMsg res;
        if (!parseFileResult(msg, res))
            break;
        if (res.fileId != fileSend->fileId)
            break;
        auto abortUpload = [&](const char* why) {
            remoteflash::log::warn("file transfer: %s aborted (%s, status %u)\n", fileSend->name.c_str(), why,
                                   res.status);
            fileSend.reset();
            client.fileBytesDone.store(0);
            client.fileBytesTotal.store(0);
            std::lock_guard lk(client.fileMutex_);
            client.fileActiveName_.clear();
        };
        if (res.part == kFileResultMetaPart) {
            if (res.status == static_cast<uint8_t>(FileStatus::Accepted)) {
                fileSend->metaAccepted = true;
                if (fileSend->finished()) {
                    remoteflash::log::info("file transfer: upload complete (empty file)\n");
                    fileSend.reset();
                    client.fileBytesDone.store(0);
                    client.fileBytesTotal.store(0);
                    std::lock_guard lk(client.fileMutex_);
                    client.fileActiveName_.clear();
                }
            } else {
                abortUpload("meta refused");
            }
            break;
        }
        if (res.status != static_cast<uint8_t>(FileStatus::Accepted)) {
            abortUpload("chunk failed");
            break;
        }
        if (res.part < fileSend->chunkCount && fileSend->partsAccepted.insert(res.part).second) {
            const size_t len =
                res.part == fileSend->chunkCount - 1
                    ? static_cast<size_t>(fileSend->size - static_cast<uint64_t>(res.part) * kFileChunkSize)
                    : kFileChunkSize;
            fileSend->bytesDone += len;
            client.fileBytesDone.store(std::min<uint64_t>(fileSend->bytesDone, fileSend->size));
        }
        if (fileSend && fileSend->finished()) {
            remoteflash::log::info("file transfer: upload complete\n");
            fileSend.reset();
            std::lock_guard lk(client.fileMutex_);
            client.fileActiveName_.clear();
            client.fileBytesDone.store(0);
            client.fileBytesTotal.store(0);
        }
        break;
    }
    case ReliableApp::PasteResult: {
        if (&c != active)
            break;
        PasteResultMsg pr;
        if (!parsePasteResult(msg, pr))
            break;
        std::lock_guard lk(client.resultMutex_);
        client.pasteIn_.push_back({pr.seq, static_cast<PasteStatus>(pr.status)});
        while (client.pasteIn_.size() > 16)
            client.pasteIn_.pop_front();
        break;
    }
    default: break;  // tx-only tags never arrive inbound
    }
}

// ------------------------------------------------------------------
// Control record dispatcher (one complete decrypted-or-plaintext record)
// ------------------------------------------------------------------
void StreamClient::NetSession::dispatchControlRecord(Candidate& c, const uint8_t* buf, size_t n) {
    ByteReader outer({buf, n});
    const PacketHeader ph = readPacketHeader(outer);
    if (!outer.ok() || ph.channel != Channel::Control)
        return;

    if (!c.ch.encrypted) {
        // Before encryption only an exact-size KeyReply is legal.
        const bool sigForm = n == kPacketHeaderSize + 1 + 2 * kHandshakeKeySize + 1 + kHandshakeSignatureSize;
        if (n != kPacketHeaderSize + 1 + 2 * kHandshakeKeySize + 1 && !sigForm)
            return;
        ByteReader r(outer.rest());
        if (static_cast<ControlType>(r.get<uint8_t>()) != ControlType::KeyReply)
            return;
        const KeyReply reply = readKeyReply(r);
        if (!r.ok() || !r.rest().empty() || reply.clientPublicKey != c.kp.publicKey)
            return;
        if (reply.version != kProtocolVersion) {
            client.stats.failReason = kSessionFailVersionMismatch;
            const uint64_t now = nowUs();
            if (now - lastVersionErrorUs >= 5'000'000) {
                lastVersionErrorUs = now;
                remoteflash::log::error("protocol version mismatch: host v%u, client v%u - upgrade both endpoints\n",
                                        reply.version, kProtocolVersion);
            }
            killCandidate(c);
            return;
        }
        if (expectedHostKey) {
            uint8_t transcript[kHandshakeTranscriptSize];
            buildHandshakeTranscript(transcript, reply);
            if (!reply.hasSignature ||
                !identityVerify(reply.signature.data(), {transcript, sizeof(transcript)}, expectedHostKey->data())) {
                client.stats.failReason = kSessionFailBadSignature;
                remoteflash::log::warn("client: rejected KeyReply with missing/invalid host signature\n");
                client.run_ = false;  // identity failures end the connection
                return;
            }
            c.verifiedHostKey = expectedHostKey;
        }
        if (!deriveClientSessionKeys(c.ch.keys, c.kp, reply.serverPublicKey, client.password_))
            return;
        c.ch.encrypted = true;
        c.validSinceKeys = false;
        c.lastValidUs = nowUs();
        c.ch.resetStreams();
        remoteflash::log::info("client: encrypted channel up on candidate %llu\n",
                               static_cast<unsigned long long>(c.id));
        return;
    }

    const size_t plainLen = c.ch.decrypt(plain, {buf, n});
    if (!plainLen)
        return;
    ByteReader pr({plain, plainLen});
    if (!c.ch.acceptInner(pr, Channel::Control))
        return;
    ++c.rxRecords;
    c.lastValidUs = nowUs();
    c.validSinceKeys = true;
    unauthenticatedHandshakes = 0;
    if (&c == active && client.stats.failReason.load() != 0)
        client.stats.failReason = kSessionFailNone;

    ByteReader r(pr.rest());
    switch (static_cast<ControlType>(r.get<uint8_t>())) {
    case ControlType::Pong: {
        const Pong p = readPong(r);
        if (!r.ok() || p.seq != c.pingSeq || p.clientTsUs != c.pingTs)
            break;  // only the reply to OUR outstanding ping proves bidirectionality
        const uint64_t t = nowUs();
        const int64_t rtt = static_cast<int64_t>(t - p.clientTsUs);
        c.lastPongUs = t;
        c.quality.notePong(p.seq, static_cast<uint64_t>(std::max<int64_t>(rtt, 0)), t);
        c.quality.noteCounters(c.txRecords, p.hostRxRecords, p.hostTxRecords, c.rxRecords);
        if (&c == active) {
            client.stats.rttUs = rtt;
            publishPathStats();
        }
        ++pongSamples;
        bestRttUs = std::min(bestRttUs, rtt);
        if (rtt <= bestRttUs + std::max<int64_t>(1'000, bestRttUs / 4))
            client.clockOffsetUs_ = static_cast<int64_t>(p.hostTsUs) - static_cast<int64_t>(p.clientTsUs + rtt / 2);
        if (!c.proofed) {
            c.proofed = true;
            remoteflash::log::info("client: bidirectional proof on candidate %llu (%s)\n",
                                   static_cast<unsigned long long>(c.id),
                                   c.xport == Xport::Tcp ? "tcp" : (c.direct ? "direct udp" : "relay udp"));
            if (!pending && !active)
                pending = &c;
        }
        if (&c == pending && !openPending)
            openOnPending();
        break;
    }
    case ControlType::Bye: {
        if (&c == active) {
            remoteflash::log::info("client: host closed the session\n");
            resetCandidateKeys(c);
            deactivateSession("host bye");
        }
        break;
    }
    case ControlType::CursorPos: {
        if (&c != active)
            break;
        const CursorPos pos = readCursorPos(r);
        if (!r.ok())
            break;
        client.stats.cursorX = pos.x;
        client.stats.cursorY = pos.y;
        client.stats.cursorVisible = pos.visible != 0;
        client.stats.cursorShape = pos.shape;
        break;
    }
    case ControlType::ProbeSent: {
        const ProbeSentMsg m = readProbeSent(r);
        if (pathProbe.running && m.id == pathProbe.id)
            pathProbe.sawSent = true;
        break;
    }
    case ControlType::ProbeData: {
        const uint64_t pid = readProbeData(r);
        if (pathProbe.running && pid == pathProbe.id) {
            pathProbe.sawData = true;
            uint8_t ackbuf[32];
            ByteWriter aw(ackbuf);
            write(aw, ProbeAckMsg{pid});
            if (aw.ok())
                sendRecord(c, {ackbuf, aw.size()});
        }
        break;
    }
    case ControlType::SwitchAck: {
        const SwitchAckMsg a = readSwitchAck(r);
        if (!r.ok() || a.nonce != sessionNonce)
            break;
        if (switchPhase == SwitchPhase::WaitAck && switchTarget == &c) {
            // Accepted means the host released the old slot; ignored means
            // there was no session to release. Both lead to the same open,
            // which the retry timer covers if the slot is still held.
            switchPhase = SwitchPhase::WaitOpen;
            pending = &c;
            openOnPending();
        }
        break;
    }
    case ControlType::ReliableChunk: {
        if (&c != active && &c != pending)
            break;
        const ReliableChunk chunk = readReliableChunk(r);
        if (!r.ok())
            break;
        auto message = c.ch.receiveChunk(chunk, nowUs(), [&](std::span<const uint8_t> ack) { sendRecord(c, ack); });
        if (message && !message->empty())
            dispatchReliable(c, *message);
        break;
    }
    case ControlType::ReliableAck: {
        const uint32_t messageId = r.get<uint32_t>();
        const uint64_t bitmap = r.get<uint64_t>();
        if (!r.ok() || (&c != active && &c != pending))
            break;
        if (const auto done = c.ch.rtx.onAck(messageId, bitmap); done && &c == active && fileSend)
            fileSend->chunkQueued.erase(*done);  // frees a file window slot
        break;
    }
    default: break;
    }
}

void StreamClient::NetSession::handleVideoRecord(Candidate& c, const uint8_t* buf, size_t n) {
    if (&c != active || !c.ch.encrypted)
        return;
    const size_t plainLen = c.ch.decrypt(plain, {buf, n});
    if (!plainLen)
        return;
    ByteReader pr({plain, plainLen});
    const auto accepted = c.ch.acceptInner(pr, Channel::Video);
    if (!accepted)
        return;
    const PacketHeader& inner = *accepted;
    c.lastValidUs = nowUs();
    c.validSinceKeys = true;
    unauthenticatedHandshakes = 0;
    if (client.stats.failReason.load() != 0)
        client.stats.failReason = kSessionFailNone;
    const VideoHeader vh = readVideoHeader(pr);
    if (!pr.ok())
        return;
    if (videoSession != inner.session) {
        // The host restarted: its frame ids start over.
        videoSession = inner.session;
        reassembler = Reassembler();
        nextVideoSeq = inner.seq;
    }
    if (inner.seq > nextVideoSeq) {
        const uint64_t gap = inner.seq - nextVideoSeq;
        client.stats.packetsLost += gap;
        feedbackLost += gap;
    }
    nextVideoSeq = std::max(nextVideoSeq, inner.seq + 1);
    dropState = dropState * 1103515245 + 12345;
    if (dropPercent && c.xport == Xport::Udp && int((dropState >> 16) % 100) < dropPercent)
        return;
    ++feedbackReceived;
    client.stats.bytes += static_cast<uint64_t>(n);
    reassembler.push(vh, pr.rest(), nowUs(), complete);
    client.stats.lossEvents = reassembler.lossEvents();
    if (complete.empty())
        return;
    firstFrameSeen = true;
    pathProbe.running = false;  // a frame got through: the path is fine
    {
        std::lock_guard lk(client.queueMutex_);
        for (auto& f : complete) {
            if (client.queue_.size() >= kMaxBacklog) {
                client.queue_.clear();
                reassembler.reset();
                ++client.stats.backlogDrops;
                break;
            }
            client.queue_.push_back(std::move(f));
        }
    }
    complete.clear();
    client.queueCv_.notify_one();
}

void StreamClient::NetSession::handleSessionRecord(Candidate& c, const uint8_t* buf, size_t n) {
    if (n < kPacketHeaderSize + 1)
        return;
    ByteReader peek({buf, kPacketHeaderSize});
    const PacketHeader ph = readPacketHeader(peek);
    if (!peek.ok())
        return;
    if (ph.channel == Channel::Video)
        handleVideoRecord(c, buf, n);
    else
        dispatchControlRecord(c, buf, n);
}

void StreamClient::NetSession::startTcpCandidate(const uint8_t* token, const uint8_t* mac, const Endpoint& fwd) {
    if (tcpCandidateLive())
        return;  // one TCP standby is enough to compare against UDP
    auto sp = makeCandidate(Xport::Tcp);
    Candidate* raw = sp.get();
    std::memcpy(raw->bindToken, token, remoteflash::relay::kTokenSize);
    raw->hasToken = true;
    raw->hasBindMac = mac != nullptr;
    if (raw->hasBindMac)
        std::memcpy(raw->bindMac, mac, remoteflash::relay::kRelayTokenMacSize);
    raw->udp = fwd;
    auto tcp = std::make_shared<TcpConn>();
    raw->tcp = tcp;
    std::weak_ptr<Candidate> weak(sp);
    const Endpoint dest = fwd;
    const bool ok = tcp->start(
        dest,
        [&, weak, dest] {
            auto s = weak.lock();
            if (!s || s->drop || !s->tcp || !s->hasToken)
                return;
            uint8_t b[64];
            const size_t bn = remoteflash::relay::writeBind(b, s->bindToken, s->hasBindMac ? s->bindMac : nullptr);
            if (s->tcp->sendRecord({b, bn}, /*priority=*/true) == TcpConn::SendResult::Accepted) {
                s->tcpBound = true;  // Bind must be the stream's first record
                remoteflash::log::info("client: bound tcp candidate %llu to forwarder %s\n",
                                       static_cast<unsigned long long>(s->id), dest.toString().c_str());
            }
        },
        [&, weak](const uint8_t* rec, size_t rn) {
            auto s = weak.lock();
            if (!s)
                return;
            std::vector<uint8_t> copy(rec, rec + rn);
            runOnLoop([&, s, copy] {
                if (!s->drop)
                    handleSessionRecord(*s, copy.data(), copy.size());
            });
        },
        [&, weak] {
            auto s = weak.lock();
            if (!s)
                return;
            runOnLoop([&, s] {
                if (s->drop)
                    return;  // closed by us as part of the teardown
                remoteflash::log::info("client: tcp candidate %llu closed by the peer\n",
                                       static_cast<unsigned long long>(s->id));
                // An active TCP path that dies must not linger as a live
                // candidate: it would block the next TCP lookup for its TTL.
                killCandidate(*s);
            });
        });
    if (!ok) {
        remoteflash::log::warn("client: cannot start tcp connection to %s\n", fwd.toString().c_str());
        killCandidate(*raw);
    }
}

// Shared LookupReply validation. Keeping the zero-key rejection and the
// TOFU pin decision in one place prevents UDP/TCP policy drift.
bool StreamClient::NetSession::decodeLookupReply(const uint8_t* buf, size_t n, Endpoint& fwd,
                                                 std::optional<std::array<uint8_t, 32>>& keyOpt, const uint8_t*& mac) {
    mac = nullptr;
    const auto status = static_cast<remoteflash::relay::Status>(buf[5]);
    if (status == remoteflash::relay::Status::Unauthorized) {
        remoteflash::log::error(
            "client: master rejected the relay credential for id %s; check the relay key or sign in again\n",
            client.deviceId_.c_str());
        client.stats.failReason = kSessionFailAuth;
        client.run_ = false;
        return false;
    }
    if (status != remoteflash::relay::Status::Ok || n < remoteflash::relay::kLookupReplyOkSize)
        return false;  // NotFound / NoForwarder / malformed: retried on the lookup tick
    const bool hasMac = n >= remoteflash::relay::kLookupReplyOkMacSize;
    size_t off = 6 + remoteflash::relay::kTokenSize;
    if (hasMac) {
        mac = buf + off;
        off += remoteflash::relay::kRelayTokenMacSize;
    }
    std::memcpy(&fwd.ip, buf + off, 4);
    fwd.port = static_cast<uint16_t>((buf[off + 4] << 8) | buf[off + 5]);
    off += 6;
    std::array<uint8_t, 32> suppliedKey{};
    std::memcpy(suppliedKey.data(), buf + off, suppliedKey.size());
    static const std::array<uint8_t, 32> zero{};
    if (suppliedKey == zero) {
        remoteflash::log::error(
            "client: master returned no host identity key for id %s "
            "(v3 requires one - upgrade the master)\n",
            client.deviceId_.c_str());
        client.stats.failReason = kSessionFailBadSignature;
        client.run_ = false;
        return false;
    }
    keyOpt = suppliedKey;
    if (decideHostKey(pinnedHostKey, keyOpt, expectedHostKey) == HostKeyDecision::Refuse) {
        remoteflash::log::error(
            "client: host identity key CHANGED for id %s - reinstalled host or "
            "compromised key supply; refusing to connect (delete %s to reset the pin)\n",
            client.deviceId_.c_str(), knownHosts.c_str());
        client.stats.failReason = kSessionFailHostKeyChanged;
        client.run_ = false;
        return false;
    }
    return true;
}

void StreamClient::NetSession::handleMasterTcpRecord(const uint8_t* rec, size_t n) {
    if (n < remoteflash::relay::kHeaderSize + 1 || !remoteflash::relay::isControl(rec, n))
        return;
    if (static_cast<remoteflash::relay::Type>(rec[4]) != remoteflash::relay::Type::LookupReply)
        return;
    Endpoint fwd;
    std::optional<std::array<uint8_t, 32>> keyOpt;
    const uint8_t* mac = nullptr;
    if (!decodeLookupReply(rec, n, fwd, keyOpt, mac))
        return;
    startTcpCandidate(rec + 6, mac, fwd);
}

void StreamClient::NetSession::startTcpLookup() {
    if (!masterTcp.ip)
        return;
    auto job = std::make_shared<MasterJob>();
    job->startedUs = nowUs();
    job->conn = std::make_shared<TcpConn>();
    masterJobs.push_back(job);
    std::weak_ptr<MasterJob> jobWeak(job);
    std::shared_ptr<TcpConn> conn = job->conn;
    const std::string id = client.deviceId_;
    const std::string relayKey = client.relayKey_;
    const std::vector<uint8_t> accountTicket = client.accountTicketSnapshot();
    const bool ok = job->conn->start(
        masterTcp,
        [jobWeak, conn, id, relayKey, accountTicket] {
            auto job = jobWeak.lock();
            if (!job || job->conn != conn || !conn->connected())
                return;
            uint8_t rec[256];
            size_t n = remoteflash::relay::writeLookupId(rec, id.c_str());
            if (!accountTicket.empty())
                n = remoteflash::relay::appendAccountAuth(rec, n, accountTicket.data(), accountTicket.size());
            else if (!relayKey.empty())
                n = remoteflash::relay::appendAccessKeyAuth(rec, n, relayKey);
            conn->sendRecord({rec, n});
        },
        [&, jobWeak, conn](const uint8_t* rec, size_t n) {
            std::vector<uint8_t> copy(rec, rec + n);
            runOnLoop([&, jobWeak, conn, copy] {
                if (auto job = jobWeak.lock()) {
                    if (job->conn == conn)
                        std::erase(masterJobs, job);
                }
                conn->close();
                handleMasterTcpRecord(copy.data(), copy.size());
            });
        },
        [&, jobWeak, conn] {
            runOnLoop([&, jobWeak, conn] {
                if (auto job = jobWeak.lock()) {
                    if (job->conn == conn)
                        std::erase(masterJobs, job);
                }
                conn->close();
            });
        });
    if (!ok) {
        std::erase(masterJobs, job);
        remoteflash::log::warn("client: cannot dial master over tcp\n");
    } else {
        remoteflash::log::info("client: looking up device id over tcp\n");
    }
}

// ------------------------------------------------------------------
// Path switching
// ------------------------------------------------------------------
void StreamClient::NetSession::openOnPending() {
    if (!pending || !pending->ch.encrypted)
        return;
    // Every SessionOpen starts a fresh authorization epoch: revision 1 with
    // the current local allow. The bytes are kept for retries - the host
    // treats a different request from the same candidate as an error.
    if (sessionOpenRequest.empty()) {
        localAllow = computeAllow();
        localAllowRev = 1;
        uint8_t m[24];
        const size_t mn = buildSessionOpen(m, myCaps, localAllow, sessionNonce);
        if (!mn)
            return;
        sessionOpenRequest.assign(m, m + mn);
    }
    openPending = sessionOpenRequest;
    lastOpenSentUs = nowUs();
}

// The best live path other than the active one, by measured score. Only paths
// that answered recently and can actually carry the session qualify.
StreamClient::NetSession::Candidate* StreamClient::NetSession::bestStandby(uint64_t now) {
    Candidate* best = nullptr;
    int bestScore = 0;
    for (auto& cand : cands) {
        Candidate& c = *cand;
        if (c.drop || &c == active || !c.proofed || !c.ch.encrypted)
            continue;
        if (c.cooldownUntilUs > now || !c.quality.usable(now) || c.quality.pongCount() < 3)
            continue;
        const int score = rankedPathScore(c.quality.score(), c.direct, c.xport == Xport::Tcp);
        if (!best || score > bestScore) {
            best = &c;
            bestScore = score;
        }
    }
    return best;
}

void StreamClient::NetSession::beginSwitch(Candidate& target, const char* why) {
    if (switchPhase != SwitchPhase::None || target.drop || !target.proofed || !target.ch.encrypted)
        return;
    if (&target == active)
        return;
    const uint64_t now = nowUs();
    switchTarget = &target;
    switchStartedUs = now;
    sessionOpenRequest.clear();  // new epoch: build with the current allow
    if (active)
        active->quiet = true;  // no app traffic while the session is in flight
    if (!active) {
        // Nothing to release: the host slot is free (or will time out) and the
        // SessionOpen retry below covers the race.
        switchPhase = SwitchPhase::WaitOpen;
        pending = &target;
        openOnPending();
        remoteflash::log::info("client: opening session on %s path (%s)\n",
                               target.xport == Xport::Tcp ? "tcp" : (target.direct ? "direct udp" : "relay udp"), why);
        return;
    }
    switchPhase = SwitchPhase::WaitAck;
    remoteflash::log::info("client: switching session to the %s path (%s, q%d vs q%d)\n",
                           target.xport == Xport::Tcp ? "tcp" : (target.direct ? "direct udp" : "relay udp"), why,
                           target.quality.score(), active->quality.score());
    sendMessage(target, SwitchPathMsg{sessionNonce});
}

void StreamClient::NetSession::cancelSwitch(const char* why) {
    if (switchPhase == SwitchPhase::None)
        return;
    remoteflash::log::warn("client: path switch cancelled (%s)\n", why);
    if (switchTarget)
        switchTarget->cooldownUntilUs = nowUs() + 15'000'000;
    if (pending == switchTarget)
        pending = nullptr;
    openPending.reset();
    sessionOpenRequest.clear();
    switchTarget = nullptr;
    switchPhase = SwitchPhase::None;
    if (active)
        active->quiet = false;  // resume the session on the old path
}

// Full-load UDP delivery failed: keep the session but make the live UDP path
// look unusable so the next selection prefers a TCP standby (or starts looking
// for one).
void StreamClient::NetSession::requestTcpFailover(const char* why) {
    remoteflash::log::warn("client: %s -> prefer tcp\n", why);
    udpMediaStalled = true;
    nextTcpStandbyUs = 0;  // start a lookup on this tick
}

void StreamClient::NetSession::publishPathStats() {
    if (!active)
        return;
    client.stats.pathKind = active->xport == Xport::Tcp ? 2 : (active->direct ? 1 : 0);
    client.stats.qualityScore = active->quality.score();
    client.stats.pathLossPermille = active->quality.lossPermille();
    client.stats.jitterUs = active->quality.jitterUs();
    client.stats.udpMediaStalled = udpMediaStalled;
}

// ------------------------------------------------------------------
// UDP receive
// ------------------------------------------------------------------

// ------------------------------------------------------------------
// UDP receive
// ------------------------------------------------------------------
void StreamClient::NetSession::handleUdpLookupReply(const uint8_t* buf, size_t n) {
    Endpoint fwd;
    std::optional<std::array<uint8_t, 32>> keyOpt;
    const uint8_t* mac = nullptr;
    if (!decodeLookupReply(buf, n, fwd, keyOpt, mac))
        return;
    if (active)
        return;  // a late offer must not disturb the live session
    Candidate* udpCand = nullptr;
    for (auto& cand : cands)
        if (cand->xport == Xport::Udp && cand->relay && !cand->drop)
            udpCand = cand.get();  // latest wins: old ones age out by TTL
    if (!udpCand) {
        udpCand = makeCandidate(Xport::Udp).get();
        udpCand->relay = true;
    }
    const uint64_t now = nowUs();
    const bool tokenChanged =
        !udpCand->hasToken || std::memcmp(udpCand->bindToken, buf + 6, remoteflash::relay::kTokenSize) != 0;
    const bool moved = udpCand->udp != fwd;
    std::memcpy(udpCand->bindToken, buf + 6, remoteflash::relay::kTokenSize);
    udpCand->hasBindMac = mac != nullptr;
    if (udpCand->hasBindMac)
        std::memcpy(udpCand->bindMac, mac, remoteflash::relay::kRelayTokenMacSize);
    udpCand->hasToken = true;
    udpCand->udp = fwd;
    udpCand->bindEp = fwd;
    udpPairedAtUs = now;
    if (tokenChanged || moved) {
        // Fresh rendezvous epoch (initial pairing, or a NAT change that forced
        // a re-lookup): bind immediately and do not let the TTL retire it.
        udpCand->lastBindUs = 0;
        udpCand->createdAtUs = now;
        remoteflash::log::info("client: paired through udp forwarder %s\n", fwd.toString().c_str());
    }
}

void StreamClient::NetSession::handleUdp(const Endpoint& from, const uint8_t* buf, size_t n) {
    if (n == 0)
        return;
    if (client.relayEnabled_ && !udpPathDead && from.ip == masterUdp.ip && natProbe.feed(from, buf, n))
        return;
    if (udpPathDead)
        return;
    // Punch datagrams arrive straight from the host. Their source is the only
    // endpoint a symmetric host NAT lets us reach, so a direct candidate
    // follows the punch source (same IP only: a spoofed punch must not
    // redirect our hellos to an arbitrary address).
    if (!client.forceRelay_ && client.idMode_ && n >= remoteflash::relay::kPunchSize &&
        remoteflash::relay::isControl(buf, n) &&
        static_cast<remoteflash::relay::Type>(buf[4]) == remoteflash::relay::Type::Punch) {
        Candidate* direct = nullptr;
        for (auto& cand : cands)
            if (cand->xport == Xport::Udp && cand->direct && !cand->drop)
                direct = cand.get();
        if (direct && from.ip == direct->udp.ip && from != direct->udp) {
            direct->udp = from;
            remoteflash::log::info("client: direct path follows punch source %s\n", from.toString().c_str());
        }
        return;
    }
    // Master rendezvous replies are plaintext pairing hints.
    if (client.relayEnabled_ && from == masterUdp && n >= remoteflash::relay::kHeaderSize + 1 &&
        remoteflash::relay::isControl(buf, n)) {
        const auto type = static_cast<remoteflash::relay::Type>(buf[4]);
        if (type == remoteflash::relay::Type::LookupReply) {
            handleUdpLookupReply(buf, n);
        } else if (type == remoteflash::relay::Type::PeerInfo && !client.forceRelay_ && client.idMode_ &&
                   n >= remoteflash::relay::kPeerInfoSize) {
            Endpoint ep;
            std::memcpy(&ep.ip, buf + 5, 4);
            ep.port = static_cast<uint16_t>((buf[9] << 8) | buf[10]);
            Candidate* direct = nullptr;
            for (auto& cand : cands)
                if (cand->xport == Xport::Udp && cand->direct && !cand->drop)
                    direct = cand.get();
            if (!direct) {
                direct = makeCandidate(Xport::Udp).get();
                direct->direct = true;
            }
            if (direct->udp != ep) {
                direct->udp = ep;
                direct->createdAtUs = nowUs();
                remoteflash::log::info("client: hole punching towards %s\n", ep.toString().c_str());
            }
        }
        return;
    }
    if (n < kPacketHeaderSize + 1)
        return;
    // Session datagrams are routed by their source endpoint: the relay
    // candidate owns the forwarder address, the direct candidate the punched
    // host address. They are measured side by side.
    for (auto& cand : cands) {
        Candidate& c = *cand;
        if (c.drop || c.xport != Xport::Udp || c.udp != from)
            continue;
        handleSessionRecord(c, buf, n);
        return;
    }
}

void StreamClient::NetSession::pumpReliable(Candidate& c, uint64_t now) {
    c.ch.pumpReliable(now, client.stats.rttUs.load(), c.xport == Xport::Udp,
                      [&](std::span<const uint8_t> chunk) { return sendRecord(c, chunk); });
}

// ------------------------------------------------------------------
// Housekeeping: every cadence in one periodic pass on the loop thread.
// ------------------------------------------------------------------
void StreamClient::NetSession::housekeeping() {
    const uint64_t now = nowUs();

    // The control center rewrites the ticket file before it expires; pick the
    // new bytes up for later lookups. Cheap enough to poll every 10 s, which
    // keeps the session ahead of a server configured with a short ticket TTL.
    if (now - lastTicketCheckUs >= 10'000'000) {
        lastTicketCheckUs = now;
        client.loadAccountTicketFile();
    }

    if (const uint64_t gen = client.netChangeGeneration_.load(); gen != netChangeSeen) {
        netChangeSeen = gen;
        netSuspectUntilUs = now + 4'000'000;
        remoteflash::log::info("client: network change reported, re-probing every path\n");
        if (client.relayEnabled_ && !udpPathDead)
            natProbe.start(masterUdp, now);
        // Force a Hello/Ping/Bind from the new source immediately. The paths
        // keep their keys: an authenticated record from the new address
        // rebinds them on the host without a new handshake or session.
        for (auto& cand : cands) {
            Candidate& c = *cand;
            if (c.drop)
                continue;
            c.quality = PathQuality();
            c.lastHelloUs = 0;
            c.lastPingUs = 0;
            c.lastBindUs = 0;
            c.betterSinceUs = 0;
        }
        nextTcpStandbyUs = 0;
    }

    if (client.decoderNeedsKey_.exchange(false)) {
        // Whatever is still queued continues a chain the decoder lost.
        std::lock_guard lk(client.queueMutex_);
        client.queue_.clear();
        reassembler.reset();
    }

    if (natProbe.started() && !natProbe.done() && !udpPathDead) {
        Endpoint dest[2];
        uint8_t probes[2][remoteflash::relay::kNatProbeSize];
        if (const int count = natProbe.poll(now, dest, probes))
            for (int i = 0; i < count; ++i)
                client.sock_.send(dest[i], {probes[i], remoteflash::relay::kNatProbeSize});
    }
    if (natProbe.done() && !natTypeLogged) {
        natTypeLogged = true;
        remoteflash::log::info("client: nat type: %s\n", natTypeName(natProbe.type()));
    }

    if (!client.run_)
        return;

    // UDP rendezvous cadence (id mode): retry until something activates.
    const bool openInFlight = pending && pending->xport == Xport::Udp && pending->proofed;
    if (client.idMode_ && client.relayEnabled_ && !udpPathDead && !active && !openInFlight) {
        const bool expired = udpLookupSentUs == 0 || now - udpLookupSentUs >= 2'000'000;
        const bool stalePair = udpPairedAtUs != 0 && now - udpPairedAtUs >= 5'000'000 && !anyUdpProofed();
        if (expired || stalePair) {
            uint8_t msg[256];
            size_t sz = remoteflash::relay::writeLookupId(msg, client.deviceId_.c_str());
            const std::vector<uint8_t> ticket = client.accountTicketSnapshot();
            if (!ticket.empty())
                sz = remoteflash::relay::appendAccountAuth(msg, sz, ticket.data(), ticket.size());
            else if (!client.relayKey_.empty())
                sz = remoteflash::relay::appendAccessKeyAuth(msg, sz, client.relayKey_);
            client.sock_.send(masterUdp, {msg, sz});
            udpLookupSentUs = now;
            if (firstLookupUs == 0)
                firstLookupUs = now;
            if (stalePair)
                udpPairedAtUs = 0;  // the fresh reply re-arms it
        }
        // One-shot TCP race: 2 s without any bidirectional UDP proof.
        if (!tcpRaceTriggered && firstLookupUs != 0 && now - firstLookupUs >= 2'000'000 && !anyUdpProofed()) {
            tcpRaceTriggered = true;
            tcpLookupNextUs = 0;
            remoteflash::log::info("client: no udp proof after 2 s, starting tcp race\n");
        }
    }

    // TCP lookup scheduling: the initial race when UDP has no proof yet. While
    // a session is live, the standby warm-up below keeps one TCP path around.
    if (tcpPlaneEnabled && !tcpCandidateLive() && !active && tcpRaceTriggered && now >= tcpLookupNextUs) {
        tcpLookupNextUs = now + 2'000'000;
        startTcpLookup();
    }

    // Master job watchdog (covers dial hangs without callbacks).
    for (auto it = masterJobs.begin(); it != masterJobs.end();) {
        if (now - (*it)->startedUs > 12'000'000) {
            auto conn = (*it)->conn;
            it = masterJobs.erase(it);
            if (conn)
                runOnLoop([conn] { conn->close(); });
        } else {
            ++it;
        }
    }

    for (auto& cand : cands) {
        Candidate& c = *cand;
        if (c.drop)
            continue;
        c.quality.tick(now);
        // During a handover the old path goes fully silent: if SwitchPath was
        // lost, the host has to time the old session out before the retried
        // SessionOpen can claim the slot.
        if (c.quiet)
            continue;
        // Un-proved candidates are temporary experiments: retire them.
        const uint64_t ttl = c.xport == Xport::Tcp ? 10'000'000 : 15'000'000;
        if (!c.proofed && !c.active && now - c.createdAtUs > ttl) {
            killCandidate(c);
            continue;
        }
        // A live path that stopped authenticating is already gone on the host
        // (it times a silent client out after 3 s). Prefer a measured standby
        // over a fresh rendezvous: the session moves with SwitchPath, and the
        // master is only consulted when nothing else is alive.
        const bool activeSilent = &c == active && c.ch.encrypted &&
                                  now - c.lastValidUs > (now < netSuspectUntilUs ? 2'000'000 : kActivePathLossUs);
        const bool activeNoPong =
            &c == active && c.proofed && now - c.lastPongUs > (now < netSuspectUntilUs ? 2'000'000 : kHeartbeatLossUs);
        if (activeSilent || activeNoPong) {
            remoteflash::log::warn(
                "client: %s for %llu ms, looking for a standby path\n",
                activeSilent ? "no authenticated traffic" : "no heartbeat reply",
                static_cast<unsigned long long>(((activeSilent ? now - c.lastValidUs : now - c.lastPongUs)) / 1000));
            Candidate* standby = bestStandby(now);
            if (standby) {
                // Move the session with SwitchPath: the host releases the old
                // slot immediately even if the old path is only half-dead.
                beginSwitch(*standby, activeSilent ? "active path lost" : "heartbeat lost");
            } else {
                killCandidate(c);  // falls back to discovery below
            }
            continue;
        }
        // Keys up but nothing authenticated for 4 s: wrong password, a rotated
        // password, or a dead peer. A standby is retired; the active path ends
        // the epoch locally so a fresh handshake can re-open when the host
        // releases its slot.
        if (c.ch.encrypted && now - c.lastValidUs > 4'000'000) {
            if (&c != active) {
                // Keys up, never authenticated. With a session already live on
                // another path this is just a broken standby; with nothing
                // live it means the credential was rejected (see above).
                if (!c.validSinceKeys && !active)
                    noteUnauthenticatedHandshake();
                killCandidate(c);
                continue;
            }
            if (!c.validSinceKeys && client.stats.failReason.load() == kSessionFailNone)
                client.stats.failReason = kSessionFailAuth;
            deactivateSession("active path stopped authenticating");
            continue;
        }

        // Hellos: handshake, keepalive, codec caps, key-frame requests.
        const bool needKey = (&c == active) && reassembler.needKeyFrame();
        const int64_t rttForKey = client.stats.rttUs.load();
        const uint64_t keyReqIntervalUs =
            static_cast<uint64_t>(std::max<int64_t>(250'000, rttForKey > 0 ? 2 * rttForKey : 250'000));
        const bool wantKeyReq = needKey && now - lastKeyReqSentUs >= keyReqIntervalUs;
        if ((c.xport == Xport::Udp || c.tcpBound) && (now - c.lastHelloUs >= 500'000 || wantKeyReq)) {
            Hello h;
            h.flags = kHelloHasLastFrame;  // lastFrameId is always meaningful
            if (const auto last = reassembler.lastDelivered())
                h.lastFrameId = *last;
            h.publicKey = c.kp.publicKey;
            h.codecCaps = client.codecCaps_.load();
            h.natType = natProbe.done() ? static_cast<uint8_t>(natProbe.type()) : 0;
            h.version = kProtocolVersion;
            if (needKey && (&c == active || (&c == pending && c.ch.encrypted))) {
                h.flags |= kHelloRequestKeyFrame;
                lastKeyReqSentUs = now;
            }
            sendMessage(c, h);
            if (c.xport == Xport::Udp && c.relay && c.hasToken && c.bindEp && now - c.lastBindUs >= 2'000'000) {
                uint8_t bind[64];
                const size_t bn = remoteflash::relay::writeBind(bind, c.bindToken, c.hasBindMac ? c.bindMac : nullptr);
                client.sock_.send(*c.bindEp, {bind, bn});  // keep the relay slot warm across path changes
                c.lastBindUs = now;
            }
            c.lastHelloUs = now;
        }
        // Pings: RTT, jitter, loss and the bidirectional key proof, on every
        // live path (the active one and its standbys).
        if (c.ch.encrypted && now - c.lastPingUs >= 1'000'000) {
            c.pingTs = now;
            ++c.pingSeq;
            c.quality.notePingSent(c.pingSeq, now);
            sendMessage(c, Ping{c.pingTs, c.pingSeq, c.txRecords, c.rxRecords});
            c.lastPingUs = now;
            if (&c == active)
                publishPathStats();
        }
    }
    purgeCandidates();
    // IP-direct mode has no rendezvous to rebuild a path from: recreate the
    // single direct candidate so a lost session keeps retrying the host.
    if (!client.idMode_ && !active &&
        std::none_of(cands.begin(), cands.end(), [](const auto& c) { return !c->drop; })) {
        auto c = makeCandidate(Xport::Udp);
        c->udp = hostEp;
        c->direct = true;
    }

    // Keep one TCP path warm while the session runs on UDP: it is the
    // measured comparison for "UDP is bad" and the instant fallback when the
    // UDP path stops delivering.
    if (!std::getenv("REMOTEFLASH_NO_TCP_STANDBY") && tcpPlaneEnabled && !tcpCandidateLive() &&
        now >= nextTcpStandbyUs) {
        nextTcpStandbyUs = now + 15'000'000;
        startTcpLookup();
    }

    // Path switch handover timers.
    if (switchPhase == SwitchPhase::WaitAck && now - switchStartedUs > 1'500'000) {
        // The host may have no live session left to release; try the
        // SessionOpen directly and let the host's activation slot decide.
        switchPhase = SwitchPhase::WaitOpen;
        pending = switchTarget;
        openOnPending();
    }
    if (switchPhase == SwitchPhase::WaitOpen && now - lastOpenSentUs > 2'000'000)
        openOnPending();  // the old slot may still be timing out
    if (switchPhase != SwitchPhase::None && now - switchStartedUs > 10'000'000)
        cancelSwitch("no activation on the target path");

    // A pending candidate that never got an answer (slot still held by the
    // previous path) retries without leaving the path.
    if (pending && pending != active && pending->ch.encrypted && switchPhase == SwitchPhase::None &&
        lastOpenSentUs != 0 && now - lastOpenSentUs > 2'000'000)
        openOnPending();

    // Test hook: one deliberate handover after the configured delay.
    if (forceSwitchAfterUs != 0 && !forcedSwitchDone && active && active->ch.encrypted &&
        switchPhase == SwitchPhase::None && now - activatedAtUs > forceSwitchAfterUs) {
        if (Candidate* target = bestStandby(now)) {
            forcedSwitchDone = true;
            beginSwitch(*target, "test hook");
        }
    }

    // Quality-based selection: switch only when a challenger beats the live
    // path by a margin for a stable window, or the live path stopped being
    // usable. The cooldown keeps a flapping link from ping-ponging.
    if (active && active->ch.encrypted && switchPhase == SwitchPhase::None &&
        now - lastSwitchUs > PathChoice::kCooldownUs) {
        Candidate* challenger = bestStandby(now);
        if (challenger) {
            const int current = rankedPathScore(active->quality.score() - (udpMediaStalled ? 500 : 0), active->direct,
                                                active->xport == Xport::Tcp);
            const int challengerScore =
                rankedPathScore(challenger->quality.score(), challenger->direct, challenger->xport == Xport::Tcp);
            if (PathChoice::challengerWins(challengerScore, current, active->quality.usable(now) && !udpMediaStalled)) {
                if (challenger->betterSinceUs == 0)
                    challenger->betterSinceUs = now;
                else if (now - challenger->betterSinceUs >= PathChoice::kStableUs)
                    beginSwitch(*challenger, "better measured path");
            } else {
                challenger->betterSinceUs = 0;
            }
        }
    }

    // The single SessionOpen rides the pending candidate's reliable
    // window before activation. Before `active` exists this is the only
    // business traffic; after a re-handshake the active section covers it.
    if (pending && pending->ch.encrypted && pending != active) {
        Candidate& p = *pending;
        if (openPending && p.ch.rtx.queue(*openPending)) {
            openPending.reset();
            lastOpenSentUs = now;
        }
        pumpReliable(p, now);
    }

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
    {
        std::lock_guard lk(client.cfgMutex_);
        clipNow = client.cfgClipboard_;
    }
    if (clipNow != clipboardOn) {
        clipboardOn = clipNow;
        const uint32_t next = computeAllow();
        if (next != localAllow) {
            ++localAllowRev;
            localAllow = next;
            uint8_t m[24];
            const size_t n = buildAllowUpdate(m, localAllowRev, localAllow);
            if (n)
                allowPending = std::vector<uint8_t>(m, m + n);
            // ANY revision change resets held input state on both sides.
            std::lock_guard lk(client.inputMutex_);
            client.opIn_.clear();
            updateEffective();
        }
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
        {
            std::lock_guard lk(client.cfgMutex_);
            mbps = client.cfgBitrateMbps_;
            fps = client.cfgFps_;
        }
        if (!configPending) {
            SessionConfigMsg cfg{configRev + 1, mbps, static_cast<uint16_t>(fps)};
            uint8_t m[24];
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

    // Ordered InputOp stream: the sequence number is assigned only when
    // the reliable layer accepts the message, so a full window leaves no
    // permanent hole in the sequence space.
    for (;;) {
        OpDesc desc;
        {
            std::lock_guard lk(client.inputMutex_);
            if (client.opIn_.empty())
                break;
            desc = client.opIn_.front();
        }
        AllowAuth auth{localAllowRev, c.host.revision()};
        uint8_t buf[48 + kCommitTextMaxBytes];
        size_t n = 0;
        switch (desc.kind) {
        case InputOpKind::Key: n = buildInputOpKey(buf, auth, nextInputSeq, desc.page, desc.usage, desc.down); break;
        case InputOpKind::CommitText:
            n = buildInputOpCommitText(buf, auth, nextInputSeq,
                                       {reinterpret_cast<const uint8_t*>(desc.text.data()), desc.text.size()});
            break;
        case InputOpKind::Edit: n = buildInputOpEdit(buf, auth, nextInputSeq, desc.action); break;
        case InputOpKind::Button:
            n = buildInputOpButton(buf, auth, nextInputSeq, desc.button, desc.down, desc.x, desc.y, nextPointerSeq - 1);
            break;
        case InputOpKind::Wheel:
            n = buildInputOpWheel(buf, auth, nextInputSeq, desc.dx, desc.dy, desc.x, desc.y, nextPointerSeq - 1);
            break;
        case InputOpKind::ReleaseAll: n = buildInputOpReleaseAll(buf, auth, nextInputSeq); break;
        case InputOpKind::Paste: n = buildInputOpPaste(buf, auth, nextInputSeq, desc.clock); break;
        }
        if (n == 0) {
            std::lock_guard lk(client.inputMutex_);
            if (!client.opIn_.empty() && client.opIn_.front().kind == desc.kind)
                client.opIn_.pop_front();  // oversized / malformed: drop the whole op
            continue;
        }
        if (!c.ch.rtx.queue({buf, n}))
            break;  // window full: the op keeps its place, retried next tick
        {
            std::lock_guard lk(client.inputMutex_);
            client.opIn_.pop_front();
        }
        if (desc.kind == InputOpKind::Button)
            lastButtonOpSeq = nextInputSeq;
        ++nextInputSeq;
    }

    // Clipboard publishes and UI-confirmed results.
    {
        std::string text;
        bool have = false;
        {
            std::lock_guard lk(client.clipMutex_);
            if (!client.clipOut_.empty()) {
                text = std::move(client.clipOut_.front());
                client.clipOut_.pop_front();
                have = true;
            }
        }
        if (have && clipboardOn) {
            const uint64_t clock = clipClock.publish();
            client.clipPublishClock_.store(clock);
            AllowAuth auth{localAllowRev, c.host.revision()};
            std::vector<uint8_t> m(1 + kAllowAuthSize + 8 + 1 + text.size());
            const size_t n = buildClipUpdate(m, auth, clock, ClipMode::Text,
                                             {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
            if (!n || !c.ch.rtx.queue(std::span<const uint8_t>(m.data(), n))) {
                std::lock_guard lk(client.clipMutex_);
                client.clipOut_.push_front(std::move(text));  // keep order for the next tick
                if (!c.ch.rtx.queue(std::span<const uint8_t>(m.data(), m.size())))
                    client.clipOut_.clear();  // oversized: drop rather than stall
            }
        } else if (have) {
            std::lock_guard lk(client.clipMutex_);
            client.clipOut_.clear();  // clipboard off: drop pending publishes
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

    // File upload pump: meta first; chunks only after the host accepted
    // it; at most 6 in flight so input/clipboard keep window room.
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
                if (w.ok()) {
                    fs.metaMsg.assign(m.begin(), m.begin() + static_cast<long>(w.size()));
                    {
                        std::lock_guard lk(client.fileMutex_);
                        client.fileActiveName_ = fs.name;
                    }
                    client.fileBytesDone.store(0);
                    client.fileBytesTotal.store(fs.size);
                    remoteflash::log::info("file transfer: sending %s (%llu bytes, %u chunks)\n", fs.name.c_str(),
                                           static_cast<unsigned long long>(fs.size), fs.chunkCount);
                    fileSend = std::move(fs);
                }
            } else {
                remoteflash::log::warn("file transfer: cannot open %s, skipped\n", next.c_str());
            }
        }
    }
    if (fileSend && !fileSend->metaMsg.empty() && c.ch.rtx.queue(fileSend->metaMsg))
        fileSend->metaMsg.clear();
    if (fileSend && fileSend->metaAccepted) {
        while (fileSend->nextChunk < fileSend->chunkCount && c.ch.rtx.inFlight() < 6) {
            const uint32_t idx = fileSend->nextChunk;
            const size_t len = idx == fileSend->chunkCount - 1
                                   ? static_cast<size_t>(fileSend->size - static_cast<uint64_t>(idx) * kFileChunkSize)
                                   : kFileChunkSize;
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
                remoteflash::log::warn("file transfer: %s shrank under us, aborting\n", fileSend->name.c_str());
                fileSend.reset();
                client.fileBytesDone.store(0);
                client.fileBytesTotal.store(0);
                std::lock_guard lk(client.fileMutex_);
                client.fileActiveName_.clear();
                break;
            }
            if (!w.ok())
                break;
            const auto id = c.ch.rtx.queue(std::span<const uint8_t>(m.data(), 1 + kAllowAuthSize + 8 + len));
            if (!id)
                break;  // window full (or oversized msg): retry next tick
            fileSend->chunkQueued[*id] = idx;
            ++fileSend->nextChunk;
        }
    }

    // Reliable emission: UDP retransmits until acked; TCP sends each
    // fragment once and relies on the transport.
    pumpReliable(c, now);
    if (now - lastReliableSweepUs > 5'000'000) {
        lastReliableSweepUs = now;
        c.ch.rrx.sweep(now);
    }

    // Realtime pointer position: latest-wins, never a reliable op.
    bool moveDirty = false;
    uint16_t mx = 0, my = 0;
    {
        std::lock_guard lk(client.moveMutex_);
        if (client.moveDirty_) {
            moveDirty = true;
            mx = client.moveX_;
            my = client.moveY_;
            client.moveDirty_ = false;
        }
    }
    if (moveDirty && (client.effectiveAllow_.load() & kCapPointer)) {
        PointerMoveMsg pm;
        pm.auth.senderAllowRev = localAllowRev;
        pm.auth.receiverAllowRev = c.host.revision();
        pm.pointerSeq = nextPointerSeq++;
        pm.x = mx;
        pm.y = my;
        pm.afterOp = lastButtonOpSeq;
        sendMessage(c, pm);
    }

    // Loss recovery: UDP only; TCP transport already recovered delivery.
    if (c.xport == Xport::Udp) {
        const int64_t rtt = client.stats.rttUs.load();
        const uint64_t rttHint = rtt > 0 ? static_cast<uint64_t>(rtt) : 10'000;
        const uint64_t frameTimeoutUs = std::clamp<uint64_t>(rttHint + 15'000, 20'000, 80'000);
        reassembler.expire(now, frameTimeoutUs);
        client.stats.lossEvents = reassembler.lossEvents();
        std::vector<NackRequest> nacks;
        reassembler.collectNacks(now, rttHint, nacks);
        for (const auto& req : nacks) {
            uint8_t payload[16 + kMaxNackBitmapBytes];
            ByteWriter w(payload);
            write(w, Nack{req.frameId, req.fragCount, {req.bitmap.data(), req.bitmap.size()}});
            if (w.ok() && sendRecord(c, {payload, w.size()}))
                ++client.stats.nacksSent;
        }
    }

    // Feedback every 500 ms; TCP reports keep the loss counters at zero.
    if (now - feedbackWindowStartUs >= 500'000) {
        Feedback f;
        f.windowMs = static_cast<uint32_t>((now - feedbackWindowStartUs) / 1000);
        f.packetsReceived = static_cast<uint32_t>(feedbackReceived);
        f.packetsLost = c.xport == Xport::Udp ? static_cast<uint32_t>(feedbackLost) : 0;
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
    if (c.xport == Xport::Udp && !firstFrameSeen && !pathProbe.running && !udpMediaStalled &&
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

void StreamClient::NetSession::run() {
    if (client.relayEnabled_ && !client.forceRelay_ && !tcpOnly)
        natProbe.start(masterUdp, nowUs());
    {
        std::lock_guard lk(client.cfgMutex_);
        clipboardOn = client.cfgClipboard_;
    }
    localAllow = computeAllow();

    // Test hook: REMOTEFLASH_TEST_SEND_FILE=path queues one upload at startup.
    if (const char* testFile = std::getenv("REMOTEFLASH_TEST_SEND_FILE")) {
        std::lock_guard lk(client.fileMutex_);
        client.fileQueue_.push_back(testFile);
    }

    // IP mode: one plain direct candidate from the start. Forced relay needs
    // a device id (the only rendezvous handle), so IP mode is always direct.
    if (!client.idMode_) {
        auto c = makeCandidate(Xport::Udp);
        c->udp = hostEp;
        c->direct = true;
    }
    // Session identity across re-activations and path switches.
    sessionNonce = (static_cast<uint64_t>(cryptoRandomUniform(0x7FFFFFFFu)) << 32) | cryptoRandomUniform(0xFFFFFFFFu);
    if (sessionNonce == 0)
        sessionNonce = 1;
    nextTcpStandbyUs = nowUs() + 5'000'000;

    // ------------------------------------------------------------------
    // Open the UDP socket. Failure is survivable in id mode: the TCP plane
    // drives everything from the parked frame instead.
    // ------------------------------------------------------------------
    client.sock_.setHousekeeping([this] { housekeeping(); }, 2);
    if (!tcpOnly &&
        client.sock_.open(0, [this](const Endpoint& from, const uint8_t* buf, size_t n) { handleUdp(from, buf, n); })) {
        udpAlive = true;
    } else {
        if (!client.idMode_) {
            remoteflash::log::error("client: cannot open udp socket\n");
            client.stats.failReason = kSessionFailSocket;
            client.run_ = false;
            return;
        }
        udpPathDead = true;
        remoteflash::log::warn("client: udp unavailable, tcp-only session for id %s\n", client.deviceId_.c_str());
    }
    // The TCP plane exists to reach UDP-blocked devices: device-id mode over
    // a configured master. Forced relay keeps it available too (still relay).
    tcpPlaneEnabled = client.idMode_ && client.relayEnabled_;
    if (tcpPlaneEnabled && udpPathDead) {
        tcpRaceTriggered = true;  // no udp to race: go straight to tcp
        if (firstLookupUs == 0)
            firstLookupUs = nowUs();
    }
    updateEffective();

    if (udpAlive) {
        // The loop thread runs the networking; this frame only parks. The
        // netLoop frame keeps all the closed-over state alive.
        while (client.run_)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
    } else {
        // No UDP loop: the parked thread becomes the session thread.
        while (client.run_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            std::deque<std::function<void()>> todo;
            {
                std::lock_guard lk(taskMutex);
                todo.swap(fallbackTasks);
            }
            for (auto& f : todo)
                f();
            housekeeping();
        }
    }

    // Graceful disconnect: Bye on the activated path so the host tears the
    // session down immediately instead of after its keepalive timeout.
    if (active && active->ch.encrypted) {
        for (int i = 0; i < 3; ++i)
            sendMessage(*active, Bye{});
    }
    // Stop the loop first: TCP callbacks post work into it, and a posted
    // task must not race this teardown for the candidate list.
    if (udpAlive)
        client.sock_.close();
    for (auto& cand : cands) {
        if (cand->tcp) {
            auto conn = cand->tcp;
            cand->tcp.reset();
            conn->close();
        }
    }
    for (auto& job : masterJobs)
        if (job->conn)
            job->conn->close();
}

void StreamClient::netLoop() {
    auto sleepSlices = [&](uint64_t ms) {
        for (uint64_t slept = 0; run_ && slept < ms; slept += 50)
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint64_t>(50, ms - slept)));
    };

    // ------------------------------------------------------------------
    // DNS belongs to the network thread: start() must not block the caller.
    // ------------------------------------------------------------------
    Endpoint hostEp;     // IP-mode direct UDP target
    Endpoint masterUdp;  // rendezvous over UDP (also the NAT probe peer)
    Endpoint masterTcp;  // rendezvous over TCP (same address, TCP transport)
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
                hostEp = *ep;
                break;
            }
            if (lastResolveError != hostName_) {
                lastResolveError = hostName_;
                remoteflash::log::error("client: cannot resolve %s:%u\n", hostName_.c_str(), hostPort_);
            }
            sleepSlices(2000);
        }
    }
    if (relayEnabled_) {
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
                masterUdp = *ep;
                masterTcp = *ep;
                break;
            }
            if (lastResolveError != relayHost) {
                lastResolveError = relayHost;
                remoteflash::log::error("client: cannot resolve master %s\n", relaySpec_.c_str());
            }
            sleepSlices(2000);
        }
    }

    NetSession session(*this, hostEp, masterUdp, masterTcp);
    session.run();
}

}  // namespace remoteflash
