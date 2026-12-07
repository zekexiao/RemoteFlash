#pragma once

// Internal contract of the host network thread. The public surface (state
// shared with the capture loop, the networkThread entry point) is
// host_network.h; this header is what the host_network, host_transport,
// host_app, host_input and host_relay translation units share.
//
// Splitting the state machine by message layer over one header keeps the
// coupling honest: every module touches the same loop-thread state, but each
// one only implements its own layer:
//
//   host_network.cpp  session lifecycle, sending, scheduling, shutdown
//   host_transport.cpp candidate table, UDP receive, handshake, control channel
//   host_app.cpp      reliable application messages: SessionOpen, files, clipboard
//   host_input.cpp    ordered input pipeline and pointer staging
//   host_relay.cpp    RelayLink, the RelayHost implementation, relay-facing glue

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "file_receiver.h"
#include "host_network.h"
#include "host_path.h"
#include "host_relay.h"
#include "passwords.h"
#include "remoteflash/auth_limiter.h"
#include "remoteflash/packetizer.h"
#include "remoteflash/protocol.h"
#include "remoteflash/session_state.h"
#include "remoteflash/uv_socket.h"

struct ClipboardState;

// A reliable application message that arrived before the authorization
// snapshot it was written against. Kept in order until the AllowUpdate that
// makes it executable shows up.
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
class HostNetwork final : private RelayHost {
public:
    HostNetwork(UvSocket& sock, uint16_t hostPort, ClientState& state, SendStore& store, uint16_t session,
                std::atomic<uint64_t>& videoSeq, remoteflash::media::DisplayBounds monRect, Passwords& passwords,
                std::optional<Endpoint> relayEp, std::string deviceId, bool forceRelay, ClipboardState& clip,
                const HostIdentity& identity, std::string relayKey, std::vector<uint8_t> accountCert,
                MediaInfoMsg mediaInfo);

    // Binds the session socket and runs until g_shared.run goes false.
    void run();

private:
    // --- Shared helpers (host_network.cpp) ---------------------------------
    uint32_t effective();
    bool sendTo(HostPath& p, std::span<const uint8_t> payload, bool encrypt);
    template <typename Msg>
    bool sendMessage(HostPath& p, const Msg& msg, bool encrypt = true);
    // Sends a KeyReply as its HandshakePart slices (two when signed).
    void sendKeyReply(HostPath& p, const KeyReply& reply);

    // --- Session and path lifecycle (host_network.cpp) ---------------------
    void resetPathKeys(HostPath& p);
    void endActiveSession(const char* why, bool announce = true, bool keepFiles = false);
    void dropPath(HostPath& p, const char* why);
    void terminatePath(HostPath& p, const char* why);
    bool activatePath(HostPath& p, const SessionOpenMsg& request);

    // --- Receive path: handshake and control channel (host_transport.cpp) --
    void updateHelloMeta(HostPath& p, const Hello& h);
    void processHello(HostPath& p, const Endpoint* from, const Hello& h);
    bool allowPrincipalSwap(HostPath& p, uint64_t now);
    void handleEncrypted(HostPath& p, const Endpoint* from, const uint8_t* data, size_t n, size_t plainLen);
    void handleSessionRecord(HostPath& p, const uint8_t* data, size_t n, const Endpoint* from);
    void handleUdp(const Endpoint& from, const uint8_t* data, size_t n);
    HostPath* pathForSource(const Endpoint& from);
    HostPath* rebindPath(const Endpoint& from, const uint8_t* data, size_t n);
    HostPath* createUdpPath(const Endpoint& from);
    void pumpReliable(HostPath& p, uint64_t now);
    void pollCursor();

    // --- Reliable application messages (host_app.cpp) ----------------------
    void handleSessionOpen(HostPath& p, std::vector<uint8_t>& msg);
    void handleAllowUpdate(HostPath& p, std::vector<uint8_t>& msg);
    void dispatchApp(HostPath& p, std::vector<uint8_t>& msg);
    void flushPendingApps();
    bool stashFuture(const std::vector<uint8_t>& msg, uint64_t now);
    void handleFileMessage(std::vector<uint8_t>& msg, bool meta);
    void queueFileResume(HostPath& p, uint32_t fileId);
    void handleClipUpdate(std::vector<uint8_t>& msg);
    void queueClipResult(uint64_t clock, ClipStatus status);
    void pumpClipboard(HostPath& p);

    // --- Ordered input pipeline (host_input.cpp) ---------------------------
    void clearPendingInput();
    void applyPendingMove();
    void executeOp(const std::vector<uint8_t>& msg);
    InputPipeline::Verdict gate(uint64_t seq, const std::vector<uint8_t>& msg);
    void runInputPipeline(uint64_t now);
    void handlePointerMove(HostPath& p, const PointerMoveMsg& move);
    void queuePasteResult(uint64_t seq, PasteStatus status);
    PasteStatus doPaste(uint64_t clock);

    // --- RelayHost: what RelayLink may ask of the session (host_relay.cpp) -
    void forwarderPaired(const uint8_t* token, const uint8_t* mac, const Endpoint& forwarder, bool tcp) override;
    bool udpPathAlive(const Endpoint& forwarder) override;
    bool sessionActive() override;
    bool shuttingDown() const override;

    // --- Scheduling (host_network.cpp) -------------------------------------
    void housekeeping();

    UvSocket& sock;
    const uint16_t hostPort;
    ClientState& state;
    SendStore& store;
    const uint16_t session;
    std::atomic<uint64_t>& videoSeq;
    const remoteflash::media::DisplayBounds monRect;
    Passwords& passwords;
    ClipboardState& clip;
    const HostIdentity& identity;

    // Candidate paths. Exactly one is active; the rest are handshaking or
    // measured standbys kept for a path switch.
    std::vector<std::shared_ptr<HostPath>> paths;
    HostPath* activePath = nullptr;
    uint64_t nextPathId = 1;
    uint64_t sessionNonce = 0;  // client-chosen, from the accepted SessionOpen
    const MediaInfoMsg mediaInfo;  // advertised to every activated session

    // Session authorization mirrored from SessionOpen/AllowUpdate, plus the
    // single activation slot that decides which candidate owns the session.
    HostActivationSlot slot;
    RemoteAuthz clientAuthz;
    uint32_t hostAllow = kHostAllow;
    uint64_t hostAllowRev = 1;
    uint64_t lastConfigRev = 0;

    // Ordered input execution and the pointer move waiting behind it.
    InputPipeline inputPipe;
    uint64_t lastConsumedSeq = 0;
    uint64_t lastPointerSeq = 0;
    std::optional<PointerMoveMsg> pendingMove;

    // Uploads and application messages deferred until their authorization.
    std::unordered_map<uint32_t, IncomingFile> files;
    std::deque<PendingApp> pendingApps;

    // Outgoing clipboard versioning (clock, origin, last reported status).
    ClipClock clipClock{ClipOrigin::Host};
    uint64_t currentClipClock = 0;
    uint8_t currentClipOrigin = 0;
    uint8_t currentClipStatus = 0;

    // Cursor shape/position mirror, throttled by housekeeping.
    uint64_t lastCursorPollUs = 0, lastCursorSendUs = 0;
    uint16_t lastCursorX = 0, lastCursorY = 0;
    uint8_t lastCursorVisible = 0xff, lastCursorShape = 0xff;

    // Master/forwarder connectivity.
    RelayLink relay;

    // Handshake throttling and periodic sweeps.
    AuthLimiter authLimiter;
    uint64_t lastVersionWarnUs = 0;
    uint64_t lastClipSweepUs = 0;
    std::atomic<bool> shutdownRequested{false};

    uint8_t plain[kMaxDatagram + 64];
};

template <typename Msg>
bool HostNetwork::sendMessage(HostPath& p, const Msg& msg, bool encrypt) {
    return sendControlMessage(p, sock, msg, encrypt);
}
