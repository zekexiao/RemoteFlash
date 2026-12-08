#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

#include "remoteflash/crypto.h"
#include "remoteflash/endpoint.h"
#include "remoteflash/relay_protocol.h"

namespace remoteflash {

// STUN-lite NAT behavior classification, driven by the endpoint's own session
// socket (the mapping under test must be the one the session uses). Probe A
// goes to the master's main port, probe B to port+1; both are answered with
// the observed public endpoint, and A additionally triggers a copy sourced
// from the secondary socket:
//
//   mapA != mapB            -> Symmetric: endpoint-dependent mapping, hole
//                              punching cannot work and is not worth trying.
//   mapA == mapB, copy seen -> FullCone: unsolicited inbound passes the NAT.
//   mapA == mapB, no copy   -> RestrictedCone: cone mapping, inbound filtering.
//   no replies              -> Unknown: old master without probe support or
//                              UDP blocked; either way the caller keeps its
//                              default behavior, so mixed-version deployments
//                              degrade exactly to pre-probe semantics.
//
// Only Symmetric changes behavior (punch traffic is skipped); the other
// verdicts are diagnostics. The probe is time-driven: call poll() from the
// socket housekeeping timer and feed() every inbound datagram first.
enum class NatType { Unknown, FullCone, RestrictedCone, Symmetric };

inline const char* natTypeName(NatType t) {
    switch (t) {
    case NatType::FullCone: return "full-cone";
    case NatType::RestrictedCone: return "restricted-cone";
    case NatType::Symmetric: return "symmetric";
    default: return "unknown";
    }
}

class NatProbe {
public:
    void start(const Endpoint& master, uint64_t nowUs) {
        master_ = master;
        startUs_ = nowUs;
        lastSendUs_ = 0;
        rounds_ = 0;
        mapA_.reset();
        mapB_.reset();
        filterOpen_ = false;
        type_ = NatType::Unknown;
        done_ = false;
        for (auto& b : cookieA_)
            b = static_cast<uint8_t>(cryptoRandomUniform(256));
        for (auto& b : cookieB_)
            b = static_cast<uint8_t>(cryptoRandomUniform(256));
    }

    bool started() const { return startUs_ != 0; }
    bool done() const { return done_; }
    NatType type() const { return type_; }

    template <typename Send>
    void sendDue(uint64_t nowUs, Send send) {
        if (!started() || done())
            return;
        Endpoint dest[2];
        uint8_t datagrams[2][relay::kNatProbeSize];
        const int count = poll(nowUs, dest, datagrams);
        for (int i = 0; i < count; ++i)
            send(dest[i], std::span<const uint8_t>{datagrams[i]});
    }

    // Fills probe datagrams due right now (at most two). Returns the count.
    // Also performs time-driven classification, so it must be called even
    // after all rounds have been sent.
    int poll(uint64_t nowUs, Endpoint dest[2], uint8_t out[2][relay::kNatProbeSize]) {
        classify(nowUs);
        if (done_ || rounds_ >= 3)
            return 0;
        if (lastSendUs_ != 0 && nowUs - lastSendUs_ < 1'000'000)
            return 0;
        lastSendUs_ = nowUs;
        ++rounds_;
        dest[0] = master_;
        dest[1] = {master_.ip, static_cast<uint16_t>(master_.port + relay::kNatProbePortOffset)};
        relay::writeNatProbe(out[0], cookieA_);
        relay::writeNatProbe(out[1], cookieB_);
        return 2;
    }

    // Returns true when the datagram was a NAT probe reply and is consumed.
    bool feed(const Endpoint& from, const uint8_t* data, size_t n) {
        if (!started() || n < relay::kNatReplySize || !relay::isControl(data, n) ||
            static_cast<relay::Type>(data[4]) != relay::Type::NatReply)
            return false;
        const bool isA = std::memcmp(data + 5, cookieA_, 4) == 0;
        const bool isB = !isA && std::memcmp(data + 5, cookieB_, 4) == 0;
        if (!isA && !isB)
            return false;
        Endpoint observed;
        std::memcpy(&observed.ip, data + 9, 4);
        observed.port = static_cast<uint16_t>((data[13] << 8) | data[14]);
        if (isA && from.port == master_.port)
            mapA_ = observed;
        else if (isA)
            filterOpen_ = true;  // copy from the secondary socket we never sent to
        else if (isB)
            mapB_ = observed;
        return true;
    }

private:
    void classify(uint64_t nowUs) {
        if (done_ || !started())
            return;
        const bool windowClosed = rounds_ >= 3 && nowUs - lastSendUs_ > 1'500'000;
        if (mapA_ && mapB_) {
            if (*mapA_ != *mapB_) {
                type_ = NatType::Symmetric;
                done_ = true;
            } else if (filterOpen_) {
                type_ = NatType::FullCone;
                done_ = true;
            } else if (windowClosed) {
                type_ = NatType::RestrictedCone;
                done_ = true;
            }
            return;
        }
        if (windowClosed) {
            // Missing replies mean an old master or blocked UDP; stay Unknown
            // so behavior degrades to pre-probe defaults instead of guessing.
            done_ = true;
        }
    }

    Endpoint master_{};
    uint8_t cookieA_[4] = {}, cookieB_[4] = {};
    uint64_t startUs_ = 0, lastSendUs_ = 0;
    int rounds_ = 0;
    std::optional<Endpoint> mapA_, mapB_;
    bool filterOpen_ = false;
    NatType type_ = NatType::Unknown;
    bool done_ = false;
};

}  // namespace remoteflash
