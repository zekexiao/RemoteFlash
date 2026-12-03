#pragma once

#include <cstdint>

namespace remoteflash {

// Sliding-window replay filter for a monotonically increasing packet sequence.
// Bit 0 of the bitmap represents the highest sequence seen so far; packets up
// to 64 sequence numbers behind it are still accepted once, which tolerates
// ordinary UDP reordering.
class ReplayWindow {
public:
    bool wouldAdvance(uint64_t seq) const { return !initialized_ || seq > maxSeq_; }

    bool accept(uint64_t seq) {
        if (!initialized_) {
            initialized_ = true;
            maxSeq_ = seq;
            bits_ = 1;
            return true;
        }
        if (seq > maxSeq_) {
            const uint64_t shift = seq - maxSeq_;
            bits_ = shift >= 64 ? 1 : (bits_ << shift) | 1;
            maxSeq_ = seq;
            return true;
        }
        const uint64_t diff = maxSeq_ - seq;
        if (diff >= 64)
            return false;
        const uint64_t mask = 1ull << diff;
        if (bits_ & mask)
            return false;
        bits_ |= mask;
        return true;
    }

    void reset() {
        initialized_ = false;
        maxSeq_ = 0;
        bits_ = 0;
    }

private:
    bool initialized_ = false;
    uint64_t maxSeq_ = 0;
    uint64_t bits_ = 0;
};

}  // namespace remoteflash
