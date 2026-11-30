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
#include "remoteflash/protocol.h"
#include "remoteflash/relay_protocol.h"
#include "remoteflash/reliable.h"
#include "remoteflash/replay_window.h"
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
        bool hasToken = false;
        bool tcpBound = false;  // Bind has been queued on the TCP stream
        KeyPair kp;
        SessionKeys keys;
        uint64_t seqTx = 0;
        ReplayWindow ctrlReplay;
        ReplayWindow vidReplay;
        ReliableTx rtx;
        ReliableRx rrx;
        bool encrypted = false;
        bool proofed = false;  // authenticated Pong answered our Ping
        bool active = false;
        bool quiet = false;  // failover handover: stop sending so the host
                             // times the old session out if our Bye is lost
        bool drop = false;
        uint64_t createdAtUs = 0;
        uint64_t lastHelloUs = 0, lastValidUs = 0, lastPingUs = 0, lastBindUs = 0;
        uint64_t pingTs = 0;
        bool validSinceKeys = false;
        RemoteAuthz host;  // the host's caps/allow/revision as we know them
        std::optional<AllowUpdateMsg> stagedAllow;  // updates before activation
        std::optional<Endpoint> directEp;  // punched direct endpoint (UDP)
        uint64_t punchUntilUs = 0;
    };

    std::vector<std::shared_ptr<Candidate>> cands;
    uint64_t nextCandId = 1;
    Candidate* pending = nullptr;        // carries our SessionOpen, awaiting reply
    Candidate* active = nullptr;         // the activated session
    Candidate* failoverCand = nullptr;   // TCP candidate being proven for a switch
    bool failoverActive = false;         // TCP switch requested (probe verdict)
    bool failoverSubmitted = false;      // Bye sent on old path, activation pending
    bool failoverOpenRetried = false;    // SessionOpen re-queued after a lost Bye
    uint64_t failoverStartedUs = 0;
    uint64_t failoverSubmittedAtUs = 0;
    uint64_t failoverCooldownUs = 0;

    uint64_t firstLookupUs = 0;
    uint64_t udpLookupSentUs = 0;  // 0: first lookup goes out immediately
    uint64_t udpPairedAtUs = 0;
    bool tcpRaceTriggered = false;
    uint64_t tcpLookupNextUs = 0;
    bool udpPathDead = false;
    bool tcpPlaneEnabled = false;  // set after UDP open attempt: id mode + relay

    // Identity pinning (TOFU), same semantics as v2.
    const std::string knownHosts = knownHostsPath(stateDir_);
    const auto pinnedHostKey =
        idMode_ ? loadHostKeyPin(knownHosts, deviceId_) : std::optional<std::array<uint8_t, 32>>{};
    std::optional<std::array<uint8_t, 32>> expectedHostKey = pinnedHostKey;
    bool hostKeySaved = false;
    uint64_t lastVersionErrorUs = 0;

    NatProbe natProbe;
    bool natTypeLogged = false;
    if (relayEnabled_ && !forceRelay_ && !tcpOnly)
        natProbe.start(masterUdp, nowUs());

    // ------------------------------------------------------------------
    // Local authorization / sequencing state
    // ------------------------------------------------------------------
    const uint32_t myCaps = kCapKeyPhysical | kCapTextEdit | kCapPointer | kCapClipToHost | kCapClipFromHost |
                            kCapPasteVersioned | kCapFileUpload;
    bool clipboardOn = true;
    {
        std::lock_guard lk(cfgMutex_);
        clipboardOn = cfgClipboard_;
    }
    auto computeAllow = [&] {
        uint32_t a = kCapKeyPhysical | kCapTextEdit | kCapPointer | kCapFileUpload;
        if (clipboardOn)
            a |= kCapClipToHost | kCapClipFromHost | kCapPasteVersioned;
        return a;
    };
    uint64_t localAllowRev = 1;
    uint32_t localAllow = computeAllow();
    ClipClock clipClock(ClipOrigin::Client);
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
            return metaAccepted && nextChunk == chunkCount && chunkQueued.empty() &&
                   partsAccepted.size() == chunkCount;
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
    bool firstFrameSeen = false;
    uint64_t activatedAtUs = 0;

    // ------------------------------------------------------------------
    // Marshalling: TCP callbacks hop onto the single session thread.
    // ------------------------------------------------------------------
    std::mutex taskMutex;
    std::deque<std::function<void()>> fallbackTasks;
    bool udpAlive = false;
    std::function<void()> housekeeping;  // assigned at the bottom, driven by the loop timer
    auto runOnLoop = [&](std::function<void()> fn) {
        if (udpAlive)
            sock_.post(std::move(fn));
        else {
            std::lock_guard lk(taskMutex);
            fallbackTasks.push_back(std::move(fn));
        }
    };

    // Forward declarations for the mutually referencing steps.
    std::function<void(Candidate&)> killCandidate;
    std::function<void(const char*)> deactivateSession;
    std::function<void(Candidate&)> activateSession;
    std::function<void(Candidate&, std::vector<uint8_t>&)> dispatchReliable;
    std::function<void(Candidate&, const uint8_t*, size_t)> handleSessionRecord;
    std::function<void(const uint8_t*, size_t)> handleMasterTcpRecord;
    std::function<void(const uint8_t*, const Endpoint&)> startTcpCandidate;
    std::function<void()> startTcpLookup;

    auto updateEffective = [&] {
        if (!active) {
            effectiveAllow_.store(0);
            return;
        }
        const AuthzSnapshot local{myCaps, localAllow, localAllowRev};
        effectiveAllow_.store(remoteflash::effectiveAllow(local, active->host.snapshot()));
    };

    auto makeCandidate = [&](Xport xp) -> std::shared_ptr<Candidate> {
        auto c = std::make_shared<Candidate>();
        c->id = nextCandId++;
        c->xport = xp;
        c->createdAtUs = nowUs();
        c->lastValidUs = c->createdAtUs;
        generateKeyPair(c->kp);
        cands.push_back(c);
        return c;
    };

    auto sendRecord = [&](Candidate& c, std::span<const uint8_t> payload) -> bool {
        if (c.drop)
            return false;
        uint8_t wire[kMaxDatagram + 32];
        uint8_t enc[kMaxDatagram + 32];
        ByteWriter w({wire, sizeof(wire)});
        write(w, PacketHeader{Channel::Control, 0, 0, c.seqTx++});
        w.putBytes(payload);
        if (!w.ok())
            return false;
        std::span<const uint8_t> out{wire, w.size()};
        if (c.encrypted) {
            const size_t n = encryptDatagram(enc, {wire, w.size()}, c.keys.tx);
            if (!n)
                return false;
            out = {enc, n};
        }
        if (c.xport == Xport::Udp) {
            if (udpPathDead)
                return false;
            sock_.send(c.udp, out);
            return true;
        }
        return c.tcp && c.tcp->sendRecord(out, /*priority=*/true) == TcpConn::SendResult::Accepted;
    };

    auto sendMessage = [&](Candidate& c, const auto& msg) {
        uint8_t payload[kMaxDatagram];
        ByteWriter w(payload);
        write(w, msg);
        return w.ok() && sendRecord(c, {payload, w.size()});
    };

    auto resetCandidateKeys = [&](Candidate& c) {
        c.encrypted = false;
        c.proofed = false;
        c.validSinceKeys = false;
        generateKeyPair(c.kp);  // fresh handshake epoch
        c.seqTx = 0;
        c.ctrlReplay.reset();
        c.vidReplay.reset();
        c.rtx.reset();
        c.rrx.reset();
        c.lastHelloUs = 0;
        c.lastPingUs = 0;
        c.pingTs = 0;
        c.host.reset();
        c.stagedAllow.reset();
    };

    auto closeCandidateTcp = [&](Candidate& c) {
        if (!c.tcp)
            return;
        auto tcp = c.tcp;
        c.tcp.reset();
        runOnLoop([tcp] { tcp->close(); });  // never inline: may run on the tcp loop thread
    };

    killCandidate = [&](Candidate& c) {
        if (c.drop)
            return;
        remoteflash::log::info("client: dropping %s candidate %llu\n", c.xport == Xport::Tcp ? "tcp" : "udp",
                               static_cast<unsigned long long>(c.id));
        c.drop = true;
        if (&c == pending)
            pending = nullptr;
        if (&c == failoverCand)
            failoverCand = nullptr;  // the failover watchdog completes the cancel
        if (&c == active)
            deactivateSession("candidate dropped");
        closeCandidateTcp(c);
    };

    auto purgeCandidates = [&] {
        for (auto it = cands.begin(); it != cands.end();) {
            if ((*it)->drop)
                it = cands.erase(it);
            else
                ++it;
        }
    };

    auto tcpCandidateLive = [&] {
        for (const auto& c : cands)
            if (c->xport == Xport::Tcp && !c->drop)
                return true;
        return false;
    };

    auto anyUdpProofed = [&] {
        for (const auto& c : cands)
            if (c->xport == Xport::Udp && !c->drop && c->proofed)
                return true;
        return false;
    };

    deactivateSession = [&](const char* why) {
        remoteflash::log::info("client: session down (%s)\n", why);
        if (active)
            active->active = false;
        active = nullptr;
        pending = nullptr;
        stats.activated = false;
        stats.overTcp = false;
        stats.rttUs = -1;
        firstFrameSeen = false;
        pathProbe = {};
        if (failoverCand) {
            killCandidate(*failoverCand);
            failoverCand = nullptr;
        }
        failoverActive = false;
        failoverSubmitted = false;
        failoverOpenRetried = false;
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
        decoderNeedsKey_ = true;
        bestRttUs = std::numeric_limits<int64_t>::max();
        pongSamples = 0;
        {
            std::lock_guard lk(inputMutex_);
            opIn_.clear();
        }
        updateEffective();
    };

    activateSession = [&](Candidate& c) {
        if (active && active != &c) {
            auto* old = active;
            old->active = false;
            old->drop = true;  // the replacement retires the previous path
            closeCandidateTcp(*old);
            remoteflash::log::info("client: session switched to the %s path\n",
                                   c.xport == Xport::Tcp ? "tcp" : "udp");
        }
        active = &c;
        c.active = true;
        c.quiet = false;
        pending = nullptr;
        failoverCand = nullptr;
        failoverActive = false;
        failoverSubmitted = false;
        failoverOpenRetried = false;
        pathProbe = {};
        stats.activated = true;
        stats.overTcp = c.xport == Xport::Tcp;
        stats.failReason = kSessionFailNone;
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
        // A staged AllowUpdate may already have arrived in the activation
        // burst window; fold it in before publishing our own.
        if (c.stagedAllow) {
            bool reset = false;
            c.host.applyUpdate(c.stagedAllow->revision, c.stagedAllow->allow, reset);
            c.stagedAllow.reset();
        }
        {
            uint8_t m[24];
            const size_t n = buildAllowUpdate(m, localAllowRev, localAllow);
            if (n)
                allowPending = std::vector<uint8_t>(m, m + n);
        }
        decoderNeedsKey_ = true;
        remoteflash::log::info("client: session activated on candidate %llu (%s)\n",
                               static_cast<unsigned long long>(c.id), c.xport == Xport::Tcp ? "tcp" : "udp");
        for (auto& other : cands)
            if (other.get() != &c && !other->drop)
                killCandidate(*other);
        // Media config is re-published by the housekeeping pump on the first
        // tick: cfgSeenGeneration was reset, so it cannot be stale.
    };

    // ------------------------------------------------------------------
    // Reliable application-message dispatch (complete messages)
    // ------------------------------------------------------------------
    dispatchReliable = [&](Candidate& c, std::vector<uint8_t>& msg) {
        switch (static_cast<ReliableApp>(msg[0])) {
        case ReliableApp::SessionOpen: {
            if (&c != pending)
                break;  // only the one submission's reply has meaning
            SessionOpenMsg open;
            if (!parseSessionOpen(msg, open)) {
                remoteflash::log::warn("client: malformed SessionOpen reply, ending session\n");
                run_ = false;
                break;
            }
            const auto verdict = c.host.installInitial(open.caps, open.allow);
            if (verdict == NegotiationVerdict::ProtocolError) {
                remoteflash::log::warn("client: SessionOpen reply violates its own caps, ending session\n");
                run_ = false;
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
                    run_ = false;
                    break;
                }
                if (reset) {
                    std::lock_guard lk(inputMutex_);
                    opIn_.clear();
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
            const uint32_t eff = effectiveAllow_.load();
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
                    std::lock_guard lk(clipMutex_);
                    clipIn_.push_back({clip.clock, clip.mode,
                                       std::string(reinterpret_cast<const char*>(clip.data.data()), clip.data.size())});
                    while (clipIn_.size() > 4)
                        clipIn_.pop_front();
                    remoteflash::log::info("client: clipboard update clock %llu mode %u (%zu bytes)\n",
                                           static_cast<unsigned long long>(clip.clock), clip.mode, clip.data.size());
                    if (clip.mode == static_cast<uint8_t>(ClipMode::Clear)) {
                        // Nothing for the UI to attempt: the result is now.
                        uint8_t m[32];
                        const size_t n = buildClipResult(m, clip.clock, ClipStatus::Applied);
                        if (n)
                            c.rtx.queue({m, n});
                    }
                    // Text results come back after the UI applies the content.
                    break;
                }
            }
            uint8_t m[32];
            const size_t n = buildClipResult(m, clip.clock, static_cast<ClipStatus>(status));
            if (n)
                c.rtx.queue({m, n});
            break;
        }
        case ReliableApp::ClipResult: {
            if (&c != active)
                break;
            ClipResultMsg res;
            if (!parseClipResult(msg, res))
                break;
            std::lock_guard lk(resultMutex_);
            clipResults_.push_back(res);
            while (clipResults_.size() > 16)
                clipResults_.pop_front();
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
                fileBytesDone.store(0);
                fileBytesTotal.store(0);
                std::lock_guard lk(fileMutex_);
                fileActiveName_.clear();
            };
            if (res.part == kFileResultMetaPart) {
                if (res.status == static_cast<uint8_t>(FileStatus::Accepted)) {
                    fileSend->metaAccepted = true;
                    if (fileSend->finished()) {
                        remoteflash::log::info("file transfer: upload complete (empty file)\n");
                        fileSend.reset();
                        fileBytesDone.store(0);
                        fileBytesTotal.store(0);
                        std::lock_guard lk(fileMutex_);
                        fileActiveName_.clear();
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
                fileBytesDone.store(std::min<uint64_t>(fileSend->bytesDone, fileSend->size));
            }
            if (fileSend && fileSend->finished()) {
                remoteflash::log::info("file transfer: upload complete\n");
                fileSend.reset();
                std::lock_guard lk(fileMutex_);
                fileActiveName_.clear();
                fileBytesDone.store(0);
                fileBytesTotal.store(0);
            }
            break;
        }
        case ReliableApp::PasteResult: {
            if (&c != active)
                break;
            PasteResultMsg pr;
            if (!parsePasteResult(msg, pr))
                break;
            std::lock_guard lk(resultMutex_);
            pasteIn_.push_back({pr.seq, static_cast<PasteStatus>(pr.status)});
            while (pasteIn_.size() > 16)
                pasteIn_.pop_front();
            break;
        }
        default:
            break;  // tx-only tags never arrive inbound
        }
    };

    // ------------------------------------------------------------------
    // Control record dispatcher (one complete decrypted-or-plaintext record)
    // ------------------------------------------------------------------
    std::function<void(Candidate&, const uint8_t*, size_t)> dispatchControlRecord;
    dispatchControlRecord = [&](Candidate& c, const uint8_t* buf, size_t n) {
        ByteReader outer({buf, n});
        const PacketHeader ph = readPacketHeader(outer);
        if (!outer.ok() || ph.channel != Channel::Control)
            return;

        if (!c.encrypted) {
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
                stats.failReason = kSessionFailVersionMismatch;
                const uint64_t now = nowUs();
                if (now - lastVersionErrorUs >= 5'000'000) {
                    lastVersionErrorUs = now;
                    remoteflash::log::error(
                        "protocol version mismatch: host v%u, client v%u - upgrade both endpoints\n",
                        reply.version, kProtocolVersion);
                }
                killCandidate(c);
                return;
            }
            if (expectedHostKey) {
                uint8_t transcript[kHandshakeTranscriptSize];
                buildHandshakeTranscript(transcript, reply);
                if (!reply.hasSignature ||
                    !identityVerify(reply.signature.data(), {transcript, sizeof(transcript)},
                                    expectedHostKey->data())) {
                    stats.failReason = kSessionFailBadSignature;
                    remoteflash::log::warn("client: rejected KeyReply with missing/invalid host signature\n");
                    run_ = false;  // identity failures end the connection
                    return;
                }
                if (!hostKeySaved) {
                    hostKeySaved = true;
                    saveHostKeyPin(knownHosts, deviceId_, *expectedHostKey);
                }
            }
            if (!deriveClientSessionKeys(c.keys, c.kp, reply.serverPublicKey, password_))
                return;
            c.encrypted = true;
            c.validSinceKeys = false;
            c.lastValidUs = nowUs();
            c.rtx.reset();
            c.rrx.reset();
            c.ctrlReplay.reset();
            c.vidReplay.reset();
            remoteflash::log::info("client: encrypted channel up on candidate %llu\n",
                                   static_cast<unsigned long long>(c.id));
            return;
        }

        const size_t plainLen = decryptDatagram(plain, {buf, n}, c.keys.rx);
        if (!plainLen)
            return;
        ByteReader pr({plain, plainLen});
        const PacketHeader inner = readPacketHeader(pr);
        if (!pr.ok() || inner.channel != Channel::Control)
            return;
        if (!c.ctrlReplay.accept(inner.seq))
            return;
        c.lastValidUs = nowUs();
        c.validSinceKeys = true;
        if (&c == active && stats.failReason.load() != 0)
            stats.failReason = kSessionFailNone;

        ByteReader r(pr.rest());
        switch (static_cast<ControlType>(r.get<uint8_t>())) {
        case ControlType::Pong: {
            const Pong p = readPong(r);
            if (!r.ok() || p.clientTsUs != c.pingTs)
                break;  // only the reply to OUR outstanding ping proves bidirectionality
            const uint64_t t = nowUs();
            const int64_t rtt = static_cast<int64_t>(t - p.clientTsUs);
            if (!active || &c == active)
                stats.rttUs = rtt;
            ++pongSamples;
            bestRttUs = std::min(bestRttUs, rtt);
            if (rtt <= bestRttUs + std::max<int64_t>(1'000, bestRttUs / 4))
                clockOffsetUs_ = static_cast<int64_t>(p.hostTsUs) - static_cast<int64_t>(p.clientTsUs + rtt / 2);
            if (!c.proofed) {
                c.proofed = true;
                remoteflash::log::info("client: bidirectional proof on candidate %llu (%s)\n",
                                       static_cast<unsigned long long>(c.id), c.xport == Xport::Tcp ? "tcp" : "udp");
                if (failoverActive && !failoverSubmitted && &c == failoverCand && active) {
                    // The TCP path is proven: retire the UDP session now.
                    failoverSubmitted = true;
                    failoverOpenRetried = false;
                    failoverSubmittedAtUs = t;
                    active->quiet = true;
                    for (int i = 0; i < 3; ++i)
                        sendMessage(*active, Bye{});
                    pending = &c;
                } else if (!pending && !active) {
                    pending = &c;
                }
            }
            if (&c == pending && !openPending) {
                if (sessionOpenRequest.empty()) {
                    localAllow = computeAllow();
                    localAllowRev = 1;
                    uint8_t m[16];
                    const size_t mn = buildSessionOpen(m, myCaps, localAllow);
                    if (mn)
                        sessionOpenRequest = std::vector<uint8_t>(m, m + mn);
                }
                if (!sessionOpenRequest.empty())
                    openPending = sessionOpenRequest;
            }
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
            stats.cursorX = pos.x;
            stats.cursorY = pos.y;
            stats.cursorVisible = pos.visible != 0;
            stats.cursorShape = pos.shape;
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
        case ControlType::ReliableChunk: {
            if (&c != active && &c != pending)
                break;
            const ReliableChunk chunk = readReliableChunk(r);
            if (!r.ok())
                break;
            auto message = c.rrx.onChunk(chunk.messageId, chunk.fragIndex, chunk.fragCount, chunk.payload, nowUs());
            uint8_t ack[32];
            // Ack even duplicates of completed messages: the sender stops
            // retransmitting only once its final fragments are acked.
            const size_t an = writeReliableAck(ack, chunk.messageId, c.rrx.ackMask(chunk.messageId));
            if (an)
                sendRecord(c, {ack, an});
            if (message && !message->empty())
                dispatchReliable(c, *message);
            break;
        }
        case ControlType::ReliableAck: {
            const uint32_t messageId = r.get<uint32_t>();
            const uint64_t bitmap = r.get<uint64_t>();
            if (!r.ok() || (&c != active && &c != pending))
                break;
            if (const auto done = c.rtx.onAck(messageId, bitmap); done && &c == active && fileSend)
                fileSend->chunkQueued.erase(*done);  // frees a file window slot
            break;
        }
        default:
            break;
        }
    };

    auto handleVideoRecord = [&](Candidate& c, const uint8_t* buf, size_t n) {
        if (&c != active || !c.encrypted)
            return;
        const size_t plainLen = decryptDatagram(plain, {buf, n}, c.keys.rx);
        if (!plainLen)
            return;
        ByteReader pr({plain, plainLen});
        const PacketHeader inner = readPacketHeader(pr);
        if (!pr.ok() || inner.channel != Channel::Video)
            return;
        if (!c.vidReplay.accept(inner.seq))
            return;
        c.lastValidUs = nowUs();
        c.validSinceKeys = true;
        if (stats.failReason.load() != 0)
            stats.failReason = kSessionFailNone;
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
            stats.packetsLost += gap;
            feedbackLost += gap;
        }
        nextVideoSeq = std::max(nextVideoSeq, inner.seq + 1);
        dropState = dropState * 1103515245 + 12345;
        if (dropPercent && c.xport == Xport::Udp && int((dropState >> 16) % 100) < dropPercent)
            return;
        ++feedbackReceived;
        stats.bytes += static_cast<uint64_t>(n);
        reassembler.push(vh, pr.rest(), nowUs(), complete);
        stats.lossEvents = reassembler.lossEvents();
        if (complete.empty())
            return;
        firstFrameSeen = true;
        pathProbe.running = false;  // a frame got through: the path is fine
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
    };

    handleSessionRecord = [&](Candidate& c, const uint8_t* buf, size_t n) {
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
    };

    // ------------------------------------------------------------------
    // TCP plane: transient master lookup jobs + forwarder candidates
    // ------------------------------------------------------------------
    struct MasterJob {
        std::shared_ptr<TcpConn> conn;
        uint64_t startedUs = 0;
    };
    std::vector<std::shared_ptr<MasterJob>> masterJobs;

    startTcpCandidate = [&](const uint8_t* token, const Endpoint& fwd) {
        if (active && !failoverActive)
            return;  // a live session is never silently re-paired
        auto sp = makeCandidate(Xport::Tcp);
        Candidate* raw = sp.get();
        std::memcpy(raw->bindToken, token, remoteflash::relay::kTokenSize);
        raw->hasToken = true;
        raw->udp = fwd;
        if (failoverActive && !failoverSubmitted && !failoverCand)
            failoverCand = raw;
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
                uint8_t b[32];
                const size_t bn = remoteflash::relay::writeBind(b, s->bindToken);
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
                    if (s->active)
                        deactivateSession("tcp connection closed");
                    else
                        killCandidate(*s);
                });
            });
        if (!ok) {
            remoteflash::log::warn("client: cannot start tcp connection to %s\n", fwd.toString().c_str());
            killCandidate(*raw);
        }
    };

    // Shared LookupReply validation. Keeping the zero-key rejection and the
    // TOFU pin decision in one place prevents UDP/TCP policy drift.
    auto decodeLookupReply = [&](const uint8_t* buf, size_t n, Endpoint& fwd,
                                 std::optional<std::array<uint8_t, 32>>& keyOpt) -> bool {
        const auto status = static_cast<remoteflash::relay::Status>(buf[5]);
        if (status != remoteflash::relay::Status::Ok || n < remoteflash::relay::kLookupReplyOkSize)
            return false;  // NotFound / NoForwarder / malformed: retried on the lookup tick
        std::memcpy(&fwd.ip, buf + 6 + remoteflash::relay::kTokenSize, 4);
        fwd.port = static_cast<uint16_t>((buf[6 + remoteflash::relay::kTokenSize + 4] << 8) |
                                         buf[6 + remoteflash::relay::kTokenSize + 5]);
        std::array<uint8_t, 32> suppliedKey{};
        std::memcpy(suppliedKey.data(), buf + 6 + remoteflash::relay::kTokenSize + 6, suppliedKey.size());
        static const std::array<uint8_t, 32> zero{};
        if (suppliedKey == zero) {
            remoteflash::log::error("client: master returned no host identity key for id %s "
                                    "(v3 requires one - upgrade the master)\n",
                                    deviceId_.c_str());
            stats.failReason = kSessionFailBadSignature;
            run_ = false;
            return false;
        }
        keyOpt = suppliedKey;
        if (decideHostKey(pinnedHostKey, keyOpt, expectedHostKey) == HostKeyDecision::Refuse) {
            remoteflash::log::error("client: host identity key CHANGED for id %s - reinstalled host or "
                                    "compromised key supply; refusing to connect (delete %s to reset the pin)\n",
                                    deviceId_.c_str(), knownHosts.c_str());
            stats.failReason = kSessionFailHostKeyChanged;
            run_ = false;
            return false;
        }
        return true;
    };

    handleMasterTcpRecord = [&](const uint8_t* rec, size_t n) {
        if (n < remoteflash::relay::kHeaderSize + 1 || !remoteflash::relay::isControl(rec, n))
            return;
        if (static_cast<remoteflash::relay::Type>(rec[4]) != remoteflash::relay::Type::LookupReply)
            return;
        if (active && !failoverActive)
            return;  // the race ended on UDP before this reply landed
        Endpoint fwd;
        std::optional<std::array<uint8_t, 32>> keyOpt;
        if (!decodeLookupReply(rec, n, fwd, keyOpt))
            return;
        startTcpCandidate(rec + 6, fwd);
    };

    startTcpLookup = [&] {
        if (!masterTcp.ip)
            return;
        auto job = std::make_shared<MasterJob>();
        job->startedUs = nowUs();
        job->conn = std::make_shared<TcpConn>();
        masterJobs.push_back(job);
        std::weak_ptr<MasterJob> jobWeak(job);
        std::shared_ptr<TcpConn> conn = job->conn;
        const std::string id = deviceId_;
        const bool ok = job->conn->start(
            masterTcp,
            [jobWeak, conn, id] {
                auto job = jobWeak.lock();
                if (!job || job->conn != conn || !conn->connected())
                    return;
                uint8_t rec[32];
                const size_t n = remoteflash::relay::writeLookupId(rec, id.c_str());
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
    };

    // ------------------------------------------------------------------
    // Failover control
    // ------------------------------------------------------------------
    auto requestTcpFailover = [&](const char* why) {
        if (failoverActive)
            return;
        remoteflash::log::warn("client: %s -> requesting tcp failover\n", why);
        failoverActive = true;
        failoverSubmitted = false;
        failoverOpenRetried = false;
        failoverStartedUs = nowUs();
        tcpLookupNextUs = 0;  // dial the master now
    };

    auto cancelFailover = [&](const char* why, bool rollback) {
        if (!failoverActive)
            return;
        remoteflash::log::warn("client: tcp failover cancelled (%s), keeping %s session\n", why,
                               active && active->xport == Xport::Udp ? "udp" : "current");
        if (failoverCand) {
            killCandidate(*failoverCand);
            failoverCand = nullptr;
        }
        if (rollback && active) {
            // The old path is being revived: our Bye (if it landed) released
            // the host session, so re-handshake and re-negotiate in place.
            active->quiet = false;
            resetCandidateKeys(*active);
            pending = active;
            firstFrameSeen = false;
            if (!sessionOpenRequest.empty())
                openPending = sessionOpenRequest;
        }
        failoverActive = false;
        failoverSubmitted = false;
        failoverOpenRetried = false;
        failoverCooldownUs = nowUs() + 30'000'000;
    };

    // ------------------------------------------------------------------
    // UDP receive
    // ------------------------------------------------------------------
    auto handleUdpLookupReply = [&](const uint8_t* buf, size_t n) {
        Endpoint fwd;
        std::optional<std::array<uint8_t, 32>> keyOpt;
        if (!decodeLookupReply(buf, n, fwd, keyOpt))
            return;
        if (active)
            return;  // a late offer must not disturb the live session
        Candidate* udpCand = nullptr;
        for (auto& cand : cands)
            if (cand->xport == Xport::Udp && !cand->drop)
                udpCand = cand.get();  // latest wins: old ones age out by TTL
        if (!udpCand)
            udpCand = makeCandidate(Xport::Udp).get();
        const bool moved = udpCand->udp != fwd;
        std::memcpy(udpCand->bindToken, buf + 6, remoteflash::relay::kTokenSize);
        udpCand->hasToken = true;
        udpCand->udp = fwd;
        udpPairedAtUs = nowUs();
        if (moved) {
            udpCand->lastBindUs = 0;  // bind immediately on the next tick
            remoteflash::log::info("client: paired through udp forwarder %s\n", fwd.toString().c_str());
        }
    };

    auto handleUdp = [&](const Endpoint& from, const uint8_t* buf, size_t n) {
        if (n == 0)
            return;
        if (relayEnabled_ && !udpPathDead && from.ip == masterUdp.ip && natProbe.feed(from, buf, n))
            return;
        if (udpPathDead)
            return;
        // Punch datagrams arrive straight from the host. When it sits behind
        // a symmetric NAT the master-observed endpoint is useless and the
        // punch source is the ONLY endpoint that works. Same-IP restriction
        // keeps random noise from redirecting hellos.
        if (!forceRelay_ && idMode_ && n >= remoteflash::relay::kPunchSize &&
            remoteflash::relay::isControl(buf, n) &&
            static_cast<remoteflash::relay::Type>(buf[4]) == remoteflash::relay::Type::Punch) {
            for (auto& cand : cands) {
                if (cand->xport != Xport::Udp || cand->drop || !cand->directEp || from.ip != cand->directEp->ip)
                    continue;
                if (from != *cand->directEp) {
                    cand->directEp = from;
                    cand->punchUntilUs = nowUs() + 15'000'000;
                    remoteflash::log::info("client: adopted punch source %s (symmetric host nat)\n",
                                           from.toString().c_str());
                }
                return;
            }
            return;
        }
        // Master rendezvous replies are plaintext pairing hints.
        if (relayEnabled_ && from == masterUdp && n >= remoteflash::relay::kHeaderSize + 1 &&
            remoteflash::relay::isControl(buf, n)) {
            const auto type = static_cast<remoteflash::relay::Type>(buf[4]);
            if (type == remoteflash::relay::Type::LookupReply) {
                handleUdpLookupReply(buf, n);
            } else if (type == remoteflash::relay::Type::PeerInfo && !forceRelay_ &&
                       n >= remoteflash::relay::kPeerInfoSize) {
                Endpoint ep;
                std::memcpy(&ep.ip, buf + 5, 4);
                ep.port = static_cast<uint16_t>((buf[9] << 8) | buf[10]);
                for (auto& cand : cands) {
                    if (cand->xport != Xport::Udp || cand->drop)
                        continue;
                    cand->directEp = ep;
                    cand->punchUntilUs = nowUs() + 15'000'000;
                    remoteflash::log::info("client: hole punching towards %s\n", ep.toString().c_str());
                }
            }
            return;
        }
        if (n < kPacketHeaderSize + 1)
            return;
        // Session datagrams: route by source; valid traffic from the punched
        // direct endpoint upgrades the candidate.
        for (auto& cand : cands) {
            Candidate& c = *cand;
            if (c.drop || c.xport != Xport::Udp)
                continue;
            const bool fromDirect = c.directEp && from == *c.directEp;
            if (from != c.udp && !fromDirect)
                continue;
            const uint64_t lastValidBefore = c.lastValidUs;
            handleSessionRecord(c, buf, n);
            if (fromDirect && c.udp != from && c.lastValidUs != lastValidBefore) {
                // Only the real host can produce this: adopt the direct path.
                c.udp = from;
                remoteflash::log::info("client: upgraded to direct p2p path\n");
            }
            return;
        }
    };

    auto emitReliable = [&](Candidate& c, uint32_t id, uint16_t idx, uint16_t count,
                            std::span<const uint8_t> payload) {
        uint8_t frag[1 + 4 + 2 + 2 + kReliableFragPayload];
        const size_t fn = writeReliableChunk(frag, id, idx, count, payload);
        return fn != 0 && sendRecord(c, {frag, fn});
    };

    // ------------------------------------------------------------------
    // Housekeeping: every cadence in one periodic pass on the loop thread.
    // ------------------------------------------------------------------
    housekeeping = [&] {
        const uint64_t now = nowUs();

        if (decoderNeedsKey_.exchange(false)) {
            // Whatever is still queued continues a chain the decoder lost.
            std::lock_guard lk(queueMutex_);
            queue_.clear();
            reassembler.reset();
        }

        if (natProbe.started() && !natProbe.done() && !udpPathDead) {
            Endpoint dest[2];
            uint8_t probes[2][remoteflash::relay::kNatProbeSize];
            if (const int count = natProbe.poll(now, dest, probes))
                for (int i = 0; i < count; ++i)
                    sock_.send(dest[i], {probes[i], remoteflash::relay::kNatProbeSize});
        }
        if (natProbe.done() && !natTypeLogged) {
            natTypeLogged = true;
            remoteflash::log::info("client: nat type: %s\n", natTypeName(natProbe.type()));
        }

        if (!run_)
            return;

        // UDP rendezvous cadence (id mode): retry until something activates.
        const bool openInFlight = pending && pending->xport == Xport::Udp && pending->proofed;
        if (idMode_ && relayEnabled_ && !udpPathDead && !active && !openInFlight) {
            const bool expired = udpLookupSentUs == 0 || now - udpLookupSentUs >= 2'000'000;
            const bool stalePair = udpPairedAtUs != 0 && now - udpPairedAtUs >= 5'000'000 && !anyUdpProofed();
            if (expired || stalePair) {
                uint8_t msg[32];
                const size_t sz = remoteflash::relay::writeLookupId(msg, deviceId_.c_str());
                sock_.send(masterUdp, {msg, sz});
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

        // TCP lookup scheduling: the race or an explicit failover request.
        if (tcpPlaneEnabled && !tcpCandidateLive() && (!active || failoverActive) && !failoverSubmitted &&
            (tcpRaceTriggered || failoverActive) && now >= tcpLookupNextUs) {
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
            // Un-proved candidates are temporary experiments: retire them.
            const uint64_t ttl = c.xport == Xport::Tcp ? 10'000'000 : 15'000'000;
            if (!c.proofed && !c.active && now - c.createdAtUs > ttl) {
                killCandidate(c);
                continue;
            }
            // Keys up but nothing authenticated for 4 s: wrong password, a
            // rotated password, or a dead peer. Failover candidates die and
            // the watchdog restores the current session; everything else
            // re-handshakes in place.
            if (c.encrypted && now - c.lastValidUs > 4'000'000) {
                if (!c.validSinceKeys) {
                    if (&c == failoverCand) {
                        killCandidate(c);  // cancelFailover follows via the watchdog
                        continue;
                    }
                    if (!c.active)
                        stats.failReason = kSessionFailAuth;
                }
                resetCandidateKeys(c);
                if (c.active)
                    pending = &c;  // re-negotiate after re-proof
                continue;
            }
            if (c.quiet)
                continue;  // retired by the failover handover, keep silent

            // Hellos: handshake, keepalive, codec caps, key-frame requests.
            const bool needKey = (&c == active) && reassembler.needKeyFrame();
            const int64_t rttForKey = stats.rttUs.load();
            const uint64_t keyReqIntervalUs =
                static_cast<uint64_t>(std::max<int64_t>(250'000, rttForKey > 0 ? 2 * rttForKey : 250'000));
            const bool wantKeyReq = needKey && now - lastKeyReqSentUs >= keyReqIntervalUs;
            if ((c.xport == Xport::Udp || c.tcpBound) && (now - c.lastHelloUs >= 500'000 || wantKeyReq)) {
                Hello h;
                h.flags = kHelloHasLastFrame;  // lastFrameId is always meaningful
                if (const auto last = reassembler.lastDelivered())
                    h.lastFrameId = *last;
                h.publicKey = c.kp.publicKey;
                h.codecCaps = codecCaps_.load();
                h.natType = natProbe.done() ? static_cast<uint8_t>(natProbe.type()) : 0;
                h.version = kProtocolVersion;
                if (needKey && (&c == active || (&c == pending && c.encrypted))) {
                    h.flags |= kHelloRequestKeyFrame;
                    lastKeyReqSentUs = now;
                }
                sendMessage(c, h);
                if (c.xport == Xport::Udp && !forceRelay_ && c.directEp && now < c.punchUntilUs &&
                    *c.directEp != c.udp)
                    sendMessage(c, h);  // dual-send until the punch lands
                if (c.xport == Xport::Udp && c.hasToken && now - c.lastBindUs >= 2'000'000) {
                    uint8_t bind[32];
                    const size_t bn = remoteflash::relay::writeBind(bind, c.bindToken);
                    sock_.send(c.udp, {bind, bn});  // cheap insurance vs forwarder restarts
                    c.lastBindUs = now;
                }
                c.lastHelloUs = now;
            }
            // Pings: RTT, clock offset and the bidirectional key proof.
            if (c.encrypted && now - c.lastPingUs >= 1'000'000) {
                c.pingTs = now;
                sendMessage(c, Ping{c.pingTs});
                c.lastPingUs = now;
            }
        }
        purgeCandidates();

        // Failover watchdog.
        if (failoverActive) {
            if (failoverSubmitted && (!failoverCand || failoverCand->drop))
                cancelFailover("tcp candidate lost mid-open", true);
            else if (failoverSubmitted && !failoverOpenRetried && now - failoverSubmittedAtUs > 4'000'000 &&
                     pending == failoverCand && !sessionOpenRequest.empty()) {
                // Our Bye was lost: the host still owns the slot. Re-send the
                // identical SessionOpen once the old session must have timed
                // out, instead of giving up on TCP entirely.
                failoverOpenRetried = true;
                openPending = sessionOpenRequest;
                remoteflash::log::info("client: retrying tcp SessionOpen after the old session timeout\n");
            } else if (failoverSubmitted && now - failoverSubmittedAtUs > 8'000'000)
                cancelFailover("session open timed out", true);
            else if (!failoverSubmitted && !failoverCand && !tcpCandidateLive())
                cancelFailover("no tcp path available", false);
            else if (!failoverSubmitted && failoverCand == nullptr && now - failoverStartedUs > 15'000'000)
                cancelFailover("tcp path never paired", false);
            else if (!failoverSubmitted && now - failoverStartedUs > 15'000'000)
                cancelFailover("tcp path never proved", false);
        }

        // The single SessionOpen rides the pending candidate's reliable
        // window before activation. Before `active` exists this is the only
        // business traffic; after a re-handshake the active section covers it.
        if (pending && pending->encrypted && pending != active) {
            Candidate& p = *pending;
            if (openPending && p.rtx.queue(*openPending))
                openPending.reset();
            p.rtx.poll(now, stats.rttUs.load(),
                       [&](uint32_t id, uint16_t idx, uint16_t count, std::span<const uint8_t> payload) {
                           return emitReliable(p, id, idx, count, payload);
                       },
                       p.xport == Xport::Udp);
        }

        if (!active || !active->encrypted) {
            // Never replay pre-session input once the channel is down: it may
            // contain secrets typed into the wrong window.
            std::lock_guard lk(inputMutex_);
            opIn_.clear();
            std::lock_guard lk2(moveMutex_);
            moveDirty_ = false;
            return;
        }
        Candidate& c = *active;
        if (c.quiet)
            return;  // failover handover: send nothing on the retired path

        // ------------------------------------------------------------------
        // Active-session business, in priority order (§2: input ahead of
        // everything, then authorization/config, clipboard, files).
        // ------------------------------------------------------------------

        // Local clipboard authorization toggle: publish an AllowUpdate.
        bool clipNow = false;
        {
            std::lock_guard lk(cfgMutex_);
            clipNow = cfgClipboard_;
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
                std::lock_guard lk(inputMutex_);
                opIn_.clear();
                updateEffective();
            }
        }

        // Media config on change.
        uint64_t gen;
        {
            std::lock_guard lk(cfgMutex_);
            gen = cfgGeneration_;
        }
        if (gen != cfgSeenGeneration) {
            uint32_t mbps;
            int fps;
            {
                std::lock_guard lk(cfgMutex_);
                mbps = cfgBitrateMbps_;
                fps = cfgFps_;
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
            if (configPending && c.rtx.queue(*configPending)) {
                ++configRev;
                cfgSeenGeneration = configPendingGeneration;
                configPending.reset();
            }
        }

        // The single SessionOpen and the activation-time AllowUpdate ride the
        // reliable window as soon as it frees.
        if (pending == &c && openPending && c.rtx.queue(*openPending))
            openPending.reset();
        if (allowPending && c.rtx.queue(*allowPending))
            allowPending.reset();

        // Ordered InputOp stream: the sequence number is assigned only when
        // the reliable layer accepts the message, so a full window leaves no
        // permanent hole in the sequence space.
        for (;;) {
            OpDesc desc;
            {
                std::lock_guard lk(inputMutex_);
                if (opIn_.empty())
                    break;
                desc = opIn_.front();
            }
            AllowAuth auth{localAllowRev, c.host.revision()};
            uint8_t buf[48 + kCommitTextMaxBytes];
            size_t n = 0;
            switch (desc.kind) {
            case InputOpKind::Key:
                n = buildInputOpKey(buf, auth, nextInputSeq, desc.page, desc.usage, desc.down);
                break;
            case InputOpKind::CommitText:
                n = buildInputOpCommitText(buf, auth, nextInputSeq,
                                          {reinterpret_cast<const uint8_t*>(desc.text.data()), desc.text.size()});
                break;
            case InputOpKind::Edit:
                n = buildInputOpEdit(buf, auth, nextInputSeq, desc.action);
                break;
            case InputOpKind::Button:
                n = buildInputOpButton(buf, auth, nextInputSeq, desc.button, desc.down, desc.x, desc.y,
                                       nextPointerSeq - 1);
                break;
            case InputOpKind::Wheel:
                n = buildInputOpWheel(buf, auth, nextInputSeq, desc.dx, desc.dy, desc.x, desc.y,
                                      nextPointerSeq - 1);
                break;
            case InputOpKind::ReleaseAll:
                n = buildInputOpReleaseAll(buf, auth, nextInputSeq);
                break;
            case InputOpKind::Paste:
                n = buildInputOpPaste(buf, auth, nextInputSeq, desc.clock);
                break;
            }
            if (n == 0) {
                std::lock_guard lk(inputMutex_);
                if (!opIn_.empty() && opIn_.front().kind == desc.kind)
                    opIn_.pop_front();  // oversized / malformed: drop the whole op
                continue;
            }
            if (!c.rtx.queue({buf, n}))
                break;  // window full: the op keeps its place, retried next tick
            {
                std::lock_guard lk(inputMutex_);
                opIn_.pop_front();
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
                std::lock_guard lk(clipMutex_);
                if (!clipOut_.empty()) {
                    text = std::move(clipOut_.front());
                    clipOut_.pop_front();
                    have = true;
                }
            }
            if (have && clipboardOn) {
                const uint64_t clock = clipClock.publish();
                clipPublishClock_.store(clock);
                AllowAuth auth{localAllowRev, c.host.revision()};
                std::vector<uint8_t> m(1 + kAllowAuthSize + 8 + 1 + text.size());
                const size_t n = buildClipUpdate(m, auth, clock, ClipMode::Text,
                                                 {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
                if (!n || !c.rtx.queue(std::span<const uint8_t>(m.data(), n))) {
                    std::lock_guard lk(clipMutex_);
                    clipOut_.push_front(std::move(text));  // keep order for the next tick
                    if (!c.rtx.queue(std::span<const uint8_t>(m.data(), m.size())))
                        clipOut_.clear();  // oversized: drop rather than stall
                }
            } else if (have) {
                std::lock_guard lk(clipMutex_);
                clipOut_.clear();  // clipboard off: drop pending publishes
            }
            std::vector<uint8_t> res;
            bool haveRes = false;
            {
                std::lock_guard lk(resultMutex_);
                if (!clipResultOut_.empty()) {
                    res = std::move(clipResultOut_.front());
                    clipResultOut_.pop_front();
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
                c.rtx.queue(res);
            }
        }

        // File upload pump: meta first; chunks only after the host accepted
        // it; at most 6 in flight so input/clipboard keep window room.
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
                            std::lock_guard lk(fileMutex_);
                            fileActiveName_ = fs.name;
                        }
                        fileBytesDone.store(0);
                        fileBytesTotal.store(fs.size);
                        remoteflash::log::info("file transfer: sending %s (%llu bytes, %u chunks)\n",
                                               fs.name.c_str(), static_cast<unsigned long long>(fs.size),
                                               fs.chunkCount);
                        fileSend = std::move(fs);
                    }
                } else {
                    remoteflash::log::warn("file transfer: cannot open %s, skipped\n", next.c_str());
                }
            }
        }
        if (fileSend && !fileSend->metaMsg.empty() && c.rtx.queue(fileSend->metaMsg))
            fileSend->metaMsg.clear();
        if (fileSend && fileSend->metaAccepted) {
            while (fileSend->nextChunk < fileSend->chunkCount && c.rtx.inFlight() < 6) {
                const uint32_t idx = fileSend->nextChunk;
                const size_t len =
                    idx == fileSend->chunkCount - 1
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
                    remoteflash::log::warn("file transfer: %s shrank under us, aborting\n",
                                           fileSend->name.c_str());
                    fileSend.reset();
                    fileBytesDone.store(0);
                    fileBytesTotal.store(0);
                    std::lock_guard lk(fileMutex_);
                    fileActiveName_.clear();
                    break;
                }
                if (!w.ok())
                    break;
                const auto id = c.rtx.queue(
                    std::span<const uint8_t>(m.data(), 1 + kAllowAuthSize + 8 + len));
                if (!id)
                    break;  // window full (or oversized msg): retry next tick
                fileSend->chunkQueued[*id] = idx;
                ++fileSend->nextChunk;
            }
        }

        // Reliable emission: UDP retransmits until acked; TCP sends each
        // fragment once and relies on the transport.
        const bool retransmit = c.xport == Xport::Udp;
        c.rtx.poll(now, stats.rttUs.load(),
                   [&](uint32_t id, uint16_t idx, uint16_t count, std::span<const uint8_t> payload) {
                       return emitReliable(c, id, idx, count, payload);
                   },
                   retransmit);
        if (now - lastReliableSweepUs > 5'000'000) {
            lastReliableSweepUs = now;
            c.rrx.sweep(now);
        }

        // Realtime pointer position: latest-wins, never a reliable op.
        bool moveDirty = false;
        uint16_t mx = 0, my = 0;
        {
            std::lock_guard lk(moveMutex_);
            if (moveDirty_) {
                moveDirty = true;
                mx = moveX_;
                my = moveY_;
                moveDirty_ = false;
            }
        }
        if (moveDirty && (effectiveAllow_.load() & kCapPointer)) {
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
            const int64_t rtt = stats.rttUs.load();
            const uint64_t rttHint = rtt > 0 ? static_cast<uint64_t>(rtt) : 10'000;
            const uint64_t frameTimeoutUs = std::clamp<uint64_t>(rttHint + 15'000, 20'000, 80'000);
            reassembler.expire(now, frameTimeoutUs);
            stats.lossEvents = reassembler.lossEvents();
            std::vector<NackRequest> nacks;
            reassembler.collectNacks(now, rttHint, nacks);
            for (const auto& req : nacks) {
                uint8_t payload[16 + kMaxNackBitmapBytes];
                ByteWriter w(payload);
                write(w, Nack{req.frameId, req.fragCount, {req.bitmap.data(), req.bitmap.size()}});
                if (w.ok() && sendRecord(c, {payload, w.size()}))
                    ++stats.nacksSent;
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
            const int64_t rtt = stats.rttUs.load();
            f.rttUs = rtt > 0 ? static_cast<uint32_t>(rtt) : 0;
            // Clock-offset estimation needs a few low-noise RTT samples; until
            // then report latency as unknown rather than a fake congestion spike.
            f.latencyUs = pongSamples >= 3 ? static_cast<uint32_t>(stats.currentDecodedLatencyUs.load()) : 0;
            sendMessage(c, f);
            feedbackWindowStartUs = now;
            feedbackReceived = feedbackLost = 0;
            feedbackLossBase = losses;
        }

        // Full-load path probe: an activated UDP session stuck without a
        // first frame while small packets still flow.
        if (c.xport == Xport::Udp && !firstFrameSeen && !pathProbe.running && !failoverActive &&
            now - activatedAtUs > 2'000'000 && now - c.lastValidUs < 2'000'000 && now > failoverCooldownUs) {
            pathProbe.running = true;
            pathProbe.fullFailRounds = 0;
            pathProbe.id = 0;
        }
        if (pathProbe.running) {
            if (pathProbe.id == 0) {
                pathProbe.id = (static_cast<uint64_t>(cryptoRandomUniform(0x7FFFFFFFu)) << 32) |
                               cryptoRandomUniform(0xFFFFFFFFu);
                if (pathProbe.id == 0)
                    pathProbe.id = 1;
                pathProbe.sentAtUs = now;
                const int64_t rtt = stats.rttUs.load();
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
                        failoverCooldownUs = now + 30'000'000;
                } else {
                    pathProbe.id = 0;  // next round, fresh id
                }
            }
        }
    };

    // Test hook: REMOTEFLASH_TEST_SEND_FILE=path queues one upload at startup.
    if (const char* testFile = std::getenv("REMOTEFLASH_TEST_SEND_FILE")) {
        std::lock_guard lk(fileMutex_);
        fileQueue_.push_back(testFile);
    }

    // IP mode: one plain direct candidate from the start. Forced relay needs
    // a device id (the only rendezvous handle), so IP mode is always direct.
    if (!idMode_)
        makeCandidate(Xport::Udp)->udp = hostEp;

    // ------------------------------------------------------------------
    // Open the UDP socket. Failure is survivable in id mode: the TCP plane
    // drives everything from the parked frame instead.
    // ------------------------------------------------------------------
    sock_.setHousekeeping(housekeeping, 2);
    if (!tcpOnly && sock_.open(0, handleUdp)) {
        udpAlive = true;
    } else {
        if (!idMode_) {
            remoteflash::log::error("client: cannot open udp socket\n");
            stats.failReason = kSessionFailSocket;
            run_ = false;
            return;
        }
        udpPathDead = true;
        remoteflash::log::warn("client: udp unavailable, tcp-only session for id %s\n", deviceId_.c_str());
    }
    // The TCP plane exists to reach UDP-blocked devices: device-id mode over
    // a configured master. Forced relay keeps it available too (still relay).
    tcpPlaneEnabled = idMode_ && relayEnabled_;
    if (tcpPlaneEnabled && udpPathDead) {
        tcpRaceTriggered = true;  // no udp to race: go straight to tcp
        if (firstLookupUs == 0)
            firstLookupUs = nowUs();
    }
    updateEffective();

    if (udpAlive) {
        // The loop thread runs the networking; this frame only parks. The
        // netLoop frame keeps all the closed-over state alive.
        while (run_)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
    } else {
        // No UDP loop: the parked thread becomes the session thread.
        while (run_) {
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
    if (active && active->encrypted) {
        for (int i = 0; i < 3; ++i)
            sendMessage(*active, Bye{});
    }
    for (auto& cand : cands) {
        if (cand->tcp) {
            cand->tcp->close();
            cand->tcp.reset();
        }
    }
    for (auto& job : masterJobs)
        if (job->conn)
            job->conn->close();
    if (udpAlive)
        sock_.close();
}

}  // namespace remoteflash
