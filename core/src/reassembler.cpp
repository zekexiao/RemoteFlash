#include "remoteflash/reassembler.h"

#include <algorithm>
#include <cstring>

namespace remoteflash {

void Reassembler::reset() {
    slots_.clear();
    needKey_ = true;
    headSinceUs_ = 0;
    gapSinceUs_ = 0;
}

void Reassembler::declareLoss() {
    slots_.clear();
    needKey_ = true;
    ++lossEvents_;
    headSinceUs_ = 0;
    gapSinceUs_ = 0;
}

void Reassembler::push(const VideoHeader& h, std::span<const uint8_t> payload, uint64_t nowUs,
                       std::vector<CompleteFrame>& out) {
    if (h.frameSize == 0 || h.frameSize > kMaxFrameSize)
        return;
    const size_t dataFrags = (static_cast<size_t>(h.frameSize) + kMaxVideoPayload - 1) / kMaxVideoPayload;

    if (isFecParity(h)) {
        const uint16_t groupSize = fecGroupSize(h);
        if (groupSize < kFecGroupMin || groupSize > kFecGroupMax || h.fragCount == 0 || h.fragIndex >= h.fragCount)
            return;
        const size_t start = static_cast<size_t>(h.fragIndex) * groupSize;
        if (start >= dataFrags || dataFrags - start < 2)
            return;
        const size_t covered = std::min<size_t>(groupSize, dataFrags - start);
        if (covered < 2)
            return;
        const size_t parityLen =
            std::min(kMaxVideoPayload, static_cast<size_t>(h.frameSize) - start * kMaxVideoPayload);
        if (payload.size() != parityLen)
            return;
        if (lastDelivered_ && h.frameId <= *lastDelivered_)
            return;
        if (needKey_ && h.type != FrameType::Key)
            return;

        auto [it, inserted] = slots_.try_emplace(h.frameId);
        Slot& s = it->second;
        if (inserted) {
            s.meta = h;
            s.meta.fragCount = static_cast<uint16_t>(dataFrags);
            s.meta.reserved = 0;
            s.data.resize(h.frameSize);
            s.have.assign(dataFrags, false);
            s.firstSeenUs = nowUs;
        } else if (s.meta.frameSize != h.frameSize || s.meta.fragCount != dataFrags || s.meta.type != h.type) {
            return;
        }
        if (s.parity.count(h.fragIndex))
            return;
        s.parity[h.fragIndex] = Parity{groupSize, std::vector<uint8_t>(payload.begin(), payload.end())};
        tryRecover(s);
        if (s.complete())
            drain(out);
        else if (slots_.size() > kMaxSlots)
            declareLoss();
        return;
    }

    if (h.fragCount == 0 || h.fragIndex >= h.fragCount || h.fragCount != dataFrags)
        return;
    const size_t off = static_cast<size_t>(h.fragIndex) * kMaxVideoPayload;
    const bool last = h.fragIndex + 1 == h.fragCount;
    const size_t expected = last ? h.frameSize - off : kMaxVideoPayload;
    if (payload.size() != expected)
        return;

    if (lastDelivered_ && h.frameId <= *lastDelivered_)
        return;
    if (needKey_ && h.type != FrameType::Key)
        return;

    // Track a fully lost frame: frames beyond the next expected one arrive,
    // but the expected one itself never shows a single fragment.
    if (!needKey_ && lastDelivered_) {
        const uint32_t needed = *lastDelivered_ + 1;
        if (h.frameId == needed || slots_.count(needed))
            gapSinceUs_ = 0;
        else if (h.frameId > needed && gapSinceUs_ == 0)
            gapSinceUs_ = nowUs;
    }

    auto [it, inserted] = slots_.try_emplace(h.frameId);
    Slot& s = it->second;
    if (inserted) {
        s.meta = h;
        s.data.resize(h.frameSize);
        s.have.assign(h.fragCount, false);
        s.firstSeenUs = nowUs;
    } else if (s.meta.frameSize != h.frameSize || s.meta.fragCount != h.fragCount || s.meta.type != h.type) {
        return;
    }
    if (s.have[h.fragIndex])
        return;
    // Original fragments are transmitted in ascending index order. Track only
    // forward progress for the serialization-rate estimate; late retransmits
    // of lower indices must not look like multi-millisecond fragment spacing.
    if (h.fragIndex > s.highestSeen || s.received == 0) {
        if (s.received != 0 && s.lastFragmentUs != 0) {
            const uint64_t delta = nowUs - s.lastFragmentUs;
            if (delta < 100'000)
                s.arrivalEmaUs = s.arrivalEmaUs == 0 ? delta : (s.arrivalEmaUs * 7 + delta) / 8;
        }
        s.highestSeen = h.fragIndex;
    }
    s.lastFragmentUs = nowUs;
    s.have[h.fragIndex] = true;
    ++s.received;
    std::memcpy(s.data.data() + off, payload.data(), payload.size());

    if (s.complete())
        drain(out);
    else if (slots_.size() > kMaxSlots)
        declareLoss();
}

void Reassembler::tryRecover(Slot& s) {
    if (s.parity.empty())
        return;
    std::vector<uint16_t> done;
    for (const auto& [group, px] : s.parity) {
        const size_t start = static_cast<size_t>(group) * px.groupSize;
        if (start >= s.meta.fragCount)
            continue;
        const size_t end = std::min<size_t>(start + px.groupSize, s.meta.fragCount);
        size_t missing = SIZE_MAX;
        size_t holes = 0;
        for (size_t i = start; i < end; ++i) {
            if (!s.have[i]) {
                missing = i;
                ++holes;
            }
        }
        if (holes != 1)
            continue;
        const size_t off = missing * kMaxVideoPayload;
        const size_t len = std::min(kMaxVideoPayload, static_cast<size_t>(s.meta.frameSize) - off);
        std::array<uint8_t, kMaxVideoPayload> buf{};
        std::memcpy(buf.data(), px.data.data(), px.data.size());
        for (size_t i = start; i < end; ++i) {
            if (i == missing)
                continue;
            const size_t srcOff = i * kMaxVideoPayload;
            const size_t srcLen = std::min(kMaxVideoPayload, static_cast<size_t>(s.meta.frameSize) - srcOff);
            for (size_t b = 0; b < srcLen; ++b)
                buf[b] ^= s.data[srcOff + b];
        }
        std::memcpy(s.data.data() + off, buf.data(), len);
        s.have[missing] = true;
        ++s.received;
        done.push_back(group);
    }
    for (const uint16_t g : done)
        s.parity.erase(g);
}

void Reassembler::expire(uint64_t nowUs, uint64_t frameTimeoutUs) {
    // Only the frame that blocks the chain can expire: the ones behind it are
    // being repaired in parallel and their turn has not even come. The timeout
    // starts when a frame becomes the blocker. A large paced frame (especially
    // a key frame at a low bitrate) legitimately takes many milliseconds per
    // fragment to serialize, so the wait budget grows with the remaining
    // fragments instead of declaring loss mid-frame.
    uint32_t head = 0;
    bool haveHead = false;
    uint64_t waitBudgetUs = frameTimeoutUs;
    if (needKey_) {
        for (const auto& [id, s] : slots_) {
            if (!s.complete() && s.meta.type == FrameType::Key) {
                head = id;
                haveHead = true;
                const uint64_t remaining = s.meta.fragCount > s.received ? s.meta.fragCount - s.received : 0;
                waitBudgetUs += std::min<uint64_t>(s.arrivalEmaUs * remaining, 2'000'000);
                break;
            }
        }
    } else if (lastDelivered_) {
        if (auto it = slots_.find(*lastDelivered_ + 1); it != slots_.end() && !it->second.complete()) {
            head = it->first;
            haveHead = true;
            const Slot& s = it->second;
            const uint64_t remaining = s.meta.fragCount > s.received ? s.meta.fragCount - s.received : 0;
            waitBudgetUs += std::min<uint64_t>(s.arrivalEmaUs * remaining, 2'000'000);
        }
    }

    if (!haveHead) {
        headSinceUs_ = 0;
    } else if (!headSinceUs_ || headId_ != head) {
        headId_ = head;
        headSinceUs_ = nowUs;
    } else if (nowUs - headSinceUs_ > waitBudgetUs) {
        declareLoss();
        return;
    }

    // All fragments of the next frame lost: it can neither complete nor be
    // NACKed, only a key frame restarts the stream.
    if (gapSinceUs_ && nowUs - gapSinceUs_ > frameTimeoutUs)
        declareLoss();
}

void Reassembler::collectNacks(uint64_t nowUs, uint64_t rttUs, std::vector<NackRequest>& out) {
    // Every incomplete frame is repaired in parallel: at high loss rates most
    // frames miss a fragment, and repairing only the chain head would starve
    // the ones behind it.
    for (auto it = slots_.begin(); it != slots_.end(); ++it) {
        auto& [id, s] = *it;
        if (s.complete())
            continue;
        // A NACK and its retransmit together take about one RTT. Asking more
        // often only adds control traffic; the host also has a 5 ms cooldown.
        const uint64_t interval = std::max<uint64_t>(rttUs + 2'000, 5'000);
        if (s.lastNackUs != 0 && nowUs - s.lastNackUs < interval)
            continue;

        // Fragments are paced, not sent atomically. Holes below the highest
        // received index are certainly lost, because later fragments have
        // already passed through the sender. Holes beyond it may simply not
        // have been sent yet; treat them as lost only once a newer frame has
        // started (which proves serialization finished) or after a grace
        // period derived from the observed inter-fragment arrival time.
        const bool newerFrameStarted = std::next(it) != slots_.end();
        const uint64_t serializationGraceUs = std::clamp<uint64_t>(s.arrivalEmaUs * 3 + 2'000, 5'000, 50'000);
        const bool tailMayBeLost = newerFrameStarted || nowUs - s.lastFragmentUs >= serializationGraceUs;

        NackRequest req;
        req.frameId = id;
        req.fragCount = s.meta.fragCount;
        req.bitmap.assign((s.meta.fragCount + 7) / 8, 0);
        bool any = false;
        for (uint16_t i = 0; i < s.meta.fragCount; ++i) {
            if (s.have[i] || (i >= s.highestSeen && !tailMayBeLost))
                continue;
            req.bitmap[i / 8] |= uint8_t(1u << (i % 8));
            any = true;
        }
        if (!any)
            continue;
        s.lastNackUs = nowUs;
        out.push_back(std::move(req));
    }
}

void Reassembler::deliver(std::map<uint32_t, Slot>::iterator it, std::vector<CompleteFrame>& out) {
    Slot& s = it->second;
    out.push_back({s.meta.frameId, s.meta.type, s.meta.codec, s.meta.captureTsUs, std::move(s.data)});
    lastDelivered_ = s.meta.frameId;
    needKey_ = false;
    slots_.erase(slots_.begin(), std::next(it));
}

void Reassembler::drain(std::vector<CompleteFrame>& out) {
    for (;;) {
        // A complete key frame restarts the chain; prefer the newest one.
        auto key = slots_.end();
        for (auto it = slots_.begin(); it != slots_.end(); ++it)
            if (it->second.complete() && it->second.meta.type == FrameType::Key)
                key = it;
        if (key != slots_.end()) {
            deliver(key, out);
            continue;
        }
        if (!needKey_ && lastDelivered_) {
            auto next = slots_.find(*lastDelivered_ + 1);
            if (next != slots_.end() && next->second.complete()) {
                deliver(next, out);
                continue;
            }
        }
        break;
    }
}

}  // namespace remoteflash
