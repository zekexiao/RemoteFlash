#include "host_network_impl.h"
#include "platform.h"

#include <algorithm>
#include <future>
#include <utility>

#include "clipboard_sync.h"
#include "desktop.h"
#include "file_receiver.h"
#include "input_inject.h"
#include "remoteflash/clock.h"
#include "remoteflash/log.h"
#include "shared_state.h"

HostNetwork::HostNetwork(UvSocket& sock, uint16_t hostPort, ClientState& state, SendStore& store, uint16_t session,
                         std::atomic<uint64_t>& videoSeq, remoteflash::media::DisplayBounds monRect,
                         Passwords& passwords, std::optional<Endpoint> relayEp, std::string deviceId, bool forceRelay,
                         ClipboardState& clip, const HostIdentity& identity, std::string relayKey,
                         std::vector<uint8_t> accountCert, MediaInfoMsg mediaInfo)
    : sock(sock),
      hostPort(hostPort),
      state(state),
      store(store),
      session(session),
      videoSeq(videoSeq),
      monRect(monRect),
      passwords(passwords),
      clip(clip),
      identity(identity),
      mediaInfo(mediaInfo),
      relay(sock, *this, identity, std::move(deviceId), std::move(relayEp), forceRelay, std::move(relayKey),
            std::move(accountCert), passwords) {}

uint32_t HostNetwork::effective() {
    if (!activePath)
        return 0;
    const AuthzSnapshot local{kHostCaps, hostAllow, hostAllowRev};
    return remoteflash::effectiveAllow(local, clientAuthz.snapshot());
}

bool HostNetwork::sendTo(HostPath& p, std::span<const uint8_t> payload, bool encrypt) {
    return sendControlRecord(p, sock, payload, encrypt);
}

void HostNetwork::resetPathKeys(HostPath& p) {
    p.haveKeys = false;
    p.handshakeEstablished = false;
    p.clientPublic = {};
    p.ciphertext = {};
    p.helloAsm.reset();
    p.ch.reset();
    p.altKeys.clear();
    p.sessionUsedTemp = false;
    p.stagedAllow.reset();
    p.trialsLeft = 0;
}

void HostNetwork::endActiveSession(const char* why, bool announce, bool keepFiles) {
    const bool hadSession = activePath != nullptr || slot.active();
    if (hadSession)
        remoteflash::log::info("session closed (%s)\n", why);
    injectReleaseAllHeld();
    inputPipe.reset();
    pendingMove.reset();
    lastPointerSeq = 0;
    lastConsumedSeq = 0;
    pendingApps.clear();
    // Keep upload metadata across a real disconnect: the same client (same
    // SessionOpen nonce) can reconnect and resume from the chunk bitmap. A
    // path switch keeps the handles open and continues on the new path.
    if (!keepFiles)
        retireIncomingFiles(files, nowUs());
    clientAuthz.reset();
    hostAllow = kHostAllow;
    hostAllowRev = 1;
    lastConfigRev = 0;
    g_shared.clientCapBitrateMbps.store(0);
    g_shared.clientCapFps.store(0);
    g_shared.clientCodecPref.store(kMediaCodecAuto);
    g_shared.clientChromaPref.store(kMediaChromaAuto);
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

void HostNetwork::housekeeping() {
    const uint64_t now = nowUs();
    relay.pump(now);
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
            constexpr uint64_t kLiveFileTtlUs = 60'000'000;
            constexpr uint64_t kRetiredFileTtlUs = 10ull * 60 * 1000 * 1000;  // reconnect/resume window
            for (auto it = files.begin(); it != files.end();) {
                const uint64_t ttl = it->second.retiredAtUs != 0 ? kRetiredFileTtlUs : kLiveFileTtlUs;
                if (now - it->second.lastTouchedUs > ttl) {
                    if (it->second.received == it->second.chunkCount)
                        remoteflash::log::debug("file transfer: %s completion record expired\n",
                                                it->second.displayName.c_str());
                    else
                        remoteflash::log::warn(
                            "file transfer: %s incomplete, resume window expired - keeping partial file\n",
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
    relay.start(nowUs());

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
        remoteflash::host_platform::sleepMs(50);

    // Session state and TcpConn::close() belong to the UDP loop thread. Closing
    // from here raced the housekeeping pass and the posted onClosed tasks,
    // which close the same connections on the loop thread.
    std::promise<void> shutdownDone;
    sock.post([&] {
        shutdownRequested.store(true);
        if (activePath && activePath->ch.encrypted) {
            for (int i = 0; i < 3; ++i)
                sendMessage(*activePath, Bye{});
        }
        relay.shutdown();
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

void networkThread(UvSocket& sock, uint16_t hostPort, ClientState& state, SendStore& store, uint16_t session,
                   std::atomic<uint64_t>& videoSeq, remoteflash::media::DisplayBounds monRect, Passwords& passwords,
                   std::optional<Endpoint> relayEp, std::string deviceId, bool forceRelay, ClipboardState& clip,
                   const HostIdentity& identity, std::string relayKey, std::vector<uint8_t> accountCert,
                   MediaInfoMsg mediaInfo) {
    HostNetwork net(sock, hostPort, state, store, session, videoSeq, monRect, passwords, std::move(relayEp),
                    std::move(deviceId), forceRelay, clip, identity, std::move(relayKey), std::move(accountCert),
                    mediaInfo);
    net.run();
}
