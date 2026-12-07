#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "remoteflash/clock.h"
#include "remoteflash/crypto.h"
#include "remoteflash/handshake.h"
#include "remoteflash/packetizer.h"
#include "remoteflash/protocol.h"
#include "remoteflash/uv_socket.h"
#include "remoteflash/uv_tcp.h"
#include "media/media.h"

struct ClipboardState;
class Passwords;

using namespace remoteflash;

// Where encrypted video datagrams go for the active session. UDP sessions
// send through the host socket; a TCP session sends framed records over its
// forwarder connection. The network thread publishes it atomically with the
// session state; the capture loop only copies it while holding state.m.
struct VideoSink {
    Endpoint udp{};
    std::shared_ptr<TcpConn> tcp;
    bool valid() const { return udp.ip != 0 || tcp != nullptr; }
};

inline bool sendVideoDatagram(const VideoSink& sink, UvSocket& sock, std::span<const uint8_t> datagram) {
    if (sink.tcp)
        return sink.tcp->sendRecord(datagram) == TcpConn::SendResult::Accepted;
    if (sink.udp.ip) {
        sock.sendVideo(sink.udp, datagram);
        return true;
    }
    return false;
}

// The last few encoded frames, kept so NACKed fragments can be retransmitted.
struct SendStore {
    std::atomic<uint64_t> retransmits{0};
    std::atomic<uint64_t> nacksUnknownFrame{0};
    struct Frame {
        FrameInfo info;
        uint32_t frameSize = 0;
        uint16_t fragCount = 0;
        std::vector<uint8_t> data;
        std::vector<uint64_t> nackedAtUs;
    };

    std::mutex m;
    std::deque<Frame> frames;

    void push(const FrameInfo& info, std::span<const uint8_t> data) {
        std::lock_guard lk(m);
        auto& f = frames.emplace_back();
        f.info = info;
        f.frameSize = static_cast<uint32_t>(data.size());
        f.fragCount = static_cast<uint16_t>((data.size() + kMaxVideoPayload - 1) / kMaxVideoPayload);
        f.data.assign(data.begin(), data.end());
        f.nackedAtUs.assign(f.fragCount, 0);
        while (frames.size() > 64)
            frames.pop_front();
    }

    // Retransmits every missing fragment once. Returns how many were sent.
    int retransmit(uint32_t frameId, uint16_t fragCount, std::span<const uint8_t> bitmap, const VideoSink& sink,
                   UvSocket& sock, uint16_t session, std::atomic<uint64_t>& seq, const CryptoKey& key) {
        std::lock_guard lk(m);
        for (auto& f : frames) {
            if (f.info.frameId != frameId)
                continue;
            if (fragCount != f.fragCount)
                return 0;
            int sent = 0;
            uint8_t buf[kMaxDatagram];
            const uint64_t now = nowUs();
            for (uint16_t i = 0; i < f.fragCount; ++i) {
                if (i / 8 >= bitmap.size() || !(bitmap[i / 8] & uint8_t(1u << (i % 8))))
                    continue;
                // A retransmit may itself be lost; allow another one once the
                // previous one has had time to arrive.
                if (f.nackedAtUs[i] != 0 && now - f.nackedAtUs[i] < 5'000)
                    continue;
                f.nackedAtUs[i] = now;
                const size_t n = buildFragment(buf, f.info, f.frameSize, i, f.fragCount, session, seq++, f.data);
                uint8_t encrypted[kMaxDatagram];
                const size_t encryptedLen = n ? encryptDatagram(encrypted, {buf, n}, key) : 0;
                if (encryptedLen) {
                    sendVideoDatagram(sink, sock, {encrypted, encryptedLen});
                    ++sent;
                }
            }
            retransmits += static_cast<uint64_t>(sent);
            return sent;
        }
        ++nacksUnknownFrame;
        return 0;
    }
};

struct ClientState {
    std::mutex m;
    std::optional<Endpoint> endpoint;
    uint64_t lastHelloUs = 0;
    bool keyRequested = false;
    std::optional<uint32_t> lastFrameId;
    bool active = false;     // a SessionOpen claimed this session
    bool encrypted = false;  // the active path has authenticated traffic
    CryptoKey txKey{};
    Feedback feedback{};
    uint64_t feedbackSeq = 0;
    uint8_t codecCaps = 0;    // kCodecCap* bitmask from the client's hello; 0 = unknown
    uint8_t clientNatType = 0;  // remoteflash::NatType from the client's hello; 0 = unknown
    VideoSink sink;           // where video datagrams go for the active session
};

constexpr uint64_t kClientTimeoutUs = 3'000'000;

// Long-term ed25519 identity: signs the handshake KeyReply and is registered
// at the master with the device id. Invalid only if key generation failed.
// The type and its signing helpers are shared with the client's verifier.
using HostIdentity = IdentityKey;

void networkThread(UvSocket& sock, uint16_t hostPort, ClientState& state, SendStore& store, uint16_t session,
                   std::atomic<uint64_t>& videoSeq, remoteflash::media::DisplayBounds monRect, Passwords& passwords,
                   std::optional<Endpoint> relayEp, std::string deviceId, bool forceRelay, ClipboardState& clip,
                   const HostIdentity& identity, std::string relayKey = {}, std::vector<uint8_t> accountCert = {},
                   MediaInfoMsg mediaInfo = {});
