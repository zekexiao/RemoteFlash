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
#include <unordered_map>
#include <vector>

#include "remoteflash/clock.h"
#include "remoteflash/crypto.h"
#include "remoteflash/handshake.h"
#include "remoteflash/session_grant.h"
#include "remoteflash/packetizer.h"
#include "remoteflash/protocol.h"
#include "remoteflash/session_state.h"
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

using SharedEncodedFrame = std::shared_ptr<const std::vector<uint8_t>>;

// The last few encoded frames, kept so NACKed fragments can be retransmitted.
struct SendStore {
    std::atomic<uint64_t> retransmits{0};
    std::atomic<uint64_t> nacksUnknownFrame{0};
    struct Frame {
        FrameInfo info;
        uint32_t frameSize = 0;
        uint16_t fragCount = 0;
        SharedEncodedFrame data;
    };

    std::mutex m;
    std::deque<Frame> frames;

    SharedEncodedFrame push(const FrameInfo& info, std::span<const uint8_t> data) {
        auto owned = std::make_shared<std::vector<uint8_t>>(data.begin(), data.end());
        {
            std::lock_guard lk(m);
            auto& f = frames.emplace_back();
            f.info = info;
            f.frameSize = static_cast<uint32_t>(data.size());
            f.fragCount = static_cast<uint16_t>((data.size() + kMaxVideoPayload - 1) / kMaxVideoPayload);
            f.data = owned;
            while (frames.size() > 64)
                frames.pop_front();
        }
        return owned;
    }

    // Retransmits every missing fragment once for one client. `nackedAtUs` is
    // per-session so two clients losing the same fragment do not suppress each
    // other's retransmit. Returns how many were sent.
    int retransmit(uint32_t frameId, uint16_t fragCount, std::span<const uint8_t> bitmap, const VideoSink& sink,
                   UvSocket& sock, uint16_t session, std::atomic<uint64_t>& seq, const CryptoKey& key,
                   std::unordered_map<uint64_t, uint64_t>& nackedAtUs) {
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
                const uint64_t nackKey = (static_cast<uint64_t>(frameId) << 16) | i;
                auto& lastAt = nackedAtUs[nackKey];
                if (lastAt != 0 && now - lastAt < 5'000)
                    continue;
                lastAt = now;
                const size_t n = buildFragment(buf, f.info, f.frameSize, i, f.fragCount, session, seq++,
                                               {f.data->data(), f.data->size()});
                uint8_t encrypted[kMaxDatagram];
                const size_t encryptedLen = n ? encryptDatagram(encrypted, {buf, n}, key) : 0;
                if (encryptedLen) {
                    sendVideoDatagram(sink, sock, {encrypted, encryptedLen});
                    ++sent;
                }
            }
            if (nackedAtUs.size() > 512) {
                for (auto it = nackedAtUs.begin(); it != nackedAtUs.end();) {
                    if (now - it->second > 5'000'000)
                        it = nackedAtUs.erase(it);
                    else
                        ++it;
                }
            }
            retransmits += static_cast<uint64_t>(sent);
            return sent;
        }
        ++nacksUnknownFrame;
        return 0;
    }
};

// One active client's video fan-out destination and media metadata.
struct VideoTarget {
    uint64_t sessionId = 0;
    bool encrypted = false;
    VideoSink sink;
    CryptoKey txKey{};
    std::shared_ptr<std::atomic<uint64_t>> videoSeq;
    uint64_t lastHelloUs = 0;
    std::optional<uint32_t> lastFrameId;
    Feedback feedback{};
    uint64_t feedbackSeq = 0;
    ClientMediaNeed media{};
    uint8_t clientNatType = 0;
};

struct ClientState {
    std::mutex m;
    std::vector<VideoTarget> targets;
    bool keyRequested = false;
    HostInfoMsg hostInfo;
    uint64_t hostInfoRev = 0;
};

constexpr uint64_t kClientTimeoutUs = 3'000'000;

// Long-term ed25519 identity: signs the handshake KeyReply and is registered
// at the master with the device id. Invalid only if key generation failed.
// The type and its signing helpers are shared with the client's verifier.
using HostIdentity = IdentityKey;

void networkThread(UvSocket& sock, uint16_t hostPort, ClientState& state, SendStore& store, uint16_t session,
                   remoteflash::media::DisplayBounds monRect, Passwords& passwords, std::optional<Endpoint> relayEp,
                   std::string deviceId, bool forceRelay, ClipboardState& clip, const HostIdentity& identity,
                   std::string relayKey = {}, std::vector<uint8_t> accountCert = {}, MediaInfoMsg mediaInfo = {},
                   std::optional<GrantBinding> managed = {});
