#pragma once

#include <algorithm>
#include <cstdint>
#include <unordered_map>

namespace remoteflash {

// Per-source-IP password-guess limiting for the plaintext handshake. A
// correct client succeeds within its first three encrypted datagram copies;
// everything beyond that is guessing. Failure counts decay after ten quiet
// minutes and successful authentication resets the source.
class AuthLimiter {
public:
    bool blocked(uint32_t ip, uint64_t nowUs) const {
        const auto it = entries_.find(ip);
        return it != entries_.end() && nowUs < it->second.blockedUntilUs;
    }

    bool allowHello(uint32_t ip, uint64_t nowUs) {
        if (blocked(ip, nowUs))
            return false;
        auto* e = entry(ip);
        if (!e)
            return false;
        e->lastActivityUs = nowUs;
        if (e->helloWindowStartUs == 0 || nowUs < e->helloWindowStartUs ||
            nowUs - e->helloWindowStartUs >= 1'000'000) {
            e->helloWindowStartUs = nowUs;
            e->helloTokens = 10;
        }
        if (e->helloTokens == 0)
            return false;
        --e->helloTokens;
        return true;
    }

    // Returns the new block duration in seconds, or 0 when this failure did
    // not cross the blocking threshold.
    uint32_t onFailure(uint32_t ip, uint64_t nowUs) {
        auto* e = entry(ip);
        if (!e)
            return 0;
        if (nowUs - e->lastFailureUs >= 10ull * 60 * 1'000'000)
            e->failures = 0;
        e->lastFailureUs = nowUs;
        e->lastActivityUs = nowUs;
        ++e->failures;
        if (e->failures < 5)
            return 0;
        const uint32_t shift = (e->failures - 5) / 5;
        const uint32_t secs = shift >= 5 ? 30u : (1u << shift);
        e->blockedUntilUs = nowUs + static_cast<uint64_t>(secs) * 1'000'000;
        return secs;
    }

    void onSuccess(uint32_t ip) { entries_.erase(ip); }

private:
    struct Entry {
        uint32_t failures = 0;
        uint64_t blockedUntilUs = 0;
        uint64_t lastFailureUs = 0;
        uint64_t lastActivityUs = 0;
        uint64_t helloWindowStartUs = 0;
        uint32_t helloTokens = 0;
    };

    Entry* entry(uint32_t ip) {
        if (entries_.size() < 256 || entries_.count(ip))
            return &entries_[ip];
        auto oldest = entries_.begin();
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->second.lastActivityUs < oldest->second.lastActivityUs)
                oldest = it;
        }
        entries_.erase(oldest);
        return &entries_[ip];
    }

    std::unordered_map<uint32_t, Entry> entries_;
};

}  // namespace remoteflash
