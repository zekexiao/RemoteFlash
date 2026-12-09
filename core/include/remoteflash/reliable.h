#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <vector>

// Reliable message layer for the encrypted control channel.
//
// The control channel itself is best-effort UDP: input events get away with
// send-three-times redundancy, but clipboard contents (and later file
// transfer) cannot tolerate loss. This layer fragments a message of up to
// 64 * 960 bytes into control-sized chunks, retransmits unacknowledged
// fragments until the peer's bitmap ack covers them, and reassembles on the
// other side. Message ids are per-sender, so both directions are independent.
//
// Wire format (inside the encrypted control channel):
//   ReliableChunk: type(1) messageId(4) fragIndex(2) fragCount(2) payload(...)
//   ReliableAck:   type(1) messageId(4) bitmap(8)   - bit i set = fragment i received
namespace remoteflash {

inline constexpr size_t kReliableFragPayload = 960;  // chunk total stays within the 1024-byte control budget
inline constexpr size_t kReliableMaxFrags = 64;
inline constexpr size_t kReliableMaxMessage = kReliableFragPayload * kReliableMaxFrags;  // 61440
// Hard ceiling on half-received messages. ReliableTx already keeps at most 8
// in flight; the extra headroom absorbs duplicates and an epoch overlap after
// a reset. Without a cap, one authenticated peer could pin 60 KiB per chosen
// message id until the sweep timer reclaims it.
inline constexpr size_t kReliableMaxIncoming = 16;

// Sender side. queue() fragments a message; poll() emits fragments that are
// due (initial burst, then retransmissions of whatever the acks still miss);
// onAck() applies the peer's bitmap. Everything is single-threaded: call it
// all from the network loop.
class ReliableTx {
public:
    // Returns the assigned message id, or nullopt when the message exceeds
    // the size cap or too many messages are still in flight (the caller
    // should drop rather than queue unbounded clipboard spam). The id lets
    // senders correlate onAck completions with what they sent.
    std::optional<uint32_t> queue(std::span<const uint8_t> data) {
        if (data.empty() || data.size() > kReliableMaxMessage || msgs_.size() >= 8)
            return std::nullopt;
        Msg m;
        m.id = nextId_++;
        m.fragCount = static_cast<uint16_t>((data.size() + kReliableFragPayload - 1) / kReliableFragPayload);
        for (uint16_t i = 0; i < m.fragCount; ++i) {
            const size_t off = static_cast<size_t>(i) * kReliableFragPayload;
            const size_t len = std::min(kReliableFragPayload, data.size() - off);
            m.frags.emplace_back(data.data() + off, data.data() + off + len);
        }
        m.pendingMask = m.fragCount == 64 ? ~0ull : ((1ull << m.fragCount) - 1);
        const uint32_t id = m.id;
        msgs_.push_back(std::move(m));
        return id;
    }

    // Emits every due fragment through fn(messageId, fragIndex, fragCount,
    // payload). `rttUs` scales the retransmission interval (clamped to a sane
    // range for both LAN and relayed internet paths). On TCP the transport
    // itself guarantees delivery and ordering, so retransmission is disabled:
    // each queued fragment is emitted once (on its first due pass), while acks
    // still run so completions and the send window behave identically.
    template <typename Fn>
    void poll(uint64_t nowUs, int64_t rttUs, Fn&& fn, bool retransmit = true) {
        const uint64_t interval =
            static_cast<uint64_t>(std::clamp<int64_t>(rttUs > 0 ? 2 * rttUs : 700'000, 500'000, 2'000'000));
        for (auto& m : msgs_) {
            if (m.nextTxUs > nowUs)
                continue;
            m.nextTxUs = nowUs + interval;
            for (uint16_t i = 0; i < m.fragCount; ++i) {
                if (!(m.pendingMask & (1ull << i)))
                    continue;
                if (!retransmit && (m.sentOnce & (1ull << i)))
                    continue;
                // Marking sent is conditional on the transport actually
                // accepting the fragment. TCP backpressure must not turn a
                // reliable message into a permanent hole: a rejected fragment
                // stays pending and is retried on the next poll.
                if (fn(m.id, i, m.fragCount, std::span<const uint8_t>(m.frags[i])))
                    m.sentOnce |= 1ull << i;
                else if (!retransmit)
                    m.nextTxUs = nowUs + 50'000;  // retry a backpressured control fragment soon
            }
        }
    }

    // Applies the peer's bitmap. Returns the message id when this ack
    // completed the message - senders use it as a free, exact delivery
    // confirmation (file transfer progress needs no extra traffic).
    std::optional<uint32_t> onAck(uint32_t messageId, uint64_t bitmap) {
        for (auto it = msgs_.begin(); it != msgs_.end(); ++it) {
            if (it->id != messageId)
                continue;
            it->pendingMask &= ~bitmap;
            if (it->pendingMask == 0) {
                msgs_.erase(it);
                return messageId;
            }
            return std::nullopt;
        }
        return std::nullopt;
    }

    size_t inFlight() const { return msgs_.size(); }

    bool pending(uint32_t id) const {
        return std::any_of(msgs_.begin(), msgs_.end(), [id](const Msg& m) { return m.id == id; });
    }

    // Drops in-flight messages whose first payload byte matches tag, leaving
    // unrelated application traffic (for example file chunks) in flight.
    void discardPayloadTag(uint8_t tag) {
        std::erase_if(msgs_, [tag](const Msg& m) {
            return !m.frags.empty() && !m.frags.front().empty() && m.frags.front().front() == tag;
        });
    }

    // Drops all in-flight messages (new session). Message ids keep climbing:
    // the peer may reset its receiver a moment later than we reset here, and
    // monotonic ids make that overlap harmless instead of silently dropping
    // a reused id as a duplicate.
    void reset() { msgs_.clear(); }

private:
    struct Msg {
        uint32_t id = 0;
        uint16_t fragCount = 0;
        uint64_t pendingMask = 0;
        uint64_t sentOnce = 0;  // fragments already emitted at least once (TCP single-send)
        uint64_t nextTxUs = 0;
        std::vector<std::vector<uint8_t>> frags;
    };
    std::deque<Msg> msgs_;
    uint32_t nextId_ = 1;
};

// Receiver side. onChunk() feeds fragments and returns the complete message
// once the bitmap fills. ackMask() backs the acks, including for recently
// completed messages: the sender only stops retransmitting when its final
// fragments are acked, and those acks can themselves be lost, so duplicates
// must keep being acknowledged for a while.
class ReliableRx {
public:
    std::optional<std::vector<uint8_t>> onChunk(uint32_t messageId, uint16_t fragIndex, uint16_t fragCount,
                                                std::span<const uint8_t> payload, uint64_t nowUs) {
        if (fragCount == 0 || fragCount > kReliableMaxFrags || fragIndex >= fragCount)
            return std::nullopt;
        if (payload.empty() || payload.size() > kReliableFragPayload)
            return std::nullopt;
        if (fragIndex != fragCount - 1 && payload.size() != kReliableFragPayload)
            return std::nullopt;  // a non-final fragment must be full; malformed sender
        if (doneMasks_.count(messageId))
            return std::nullopt;  // duplicate of an already delivered message; the ack still goes out

        auto it = incoming_.find(messageId);
        if (it == incoming_.end()) {
            // Refuse new ids at the cap rather than evicting an in-progress
            // message. The sender retransmits, and sweep() frees the stalled
            // entries once they age out.
            if (incoming_.size() >= kReliableMaxIncoming)
                return std::nullopt;
            it = incoming_.emplace(messageId, Incoming{}).first;
        }
        Incoming& inc = it->second;
        if (inc.fragCount == 0) {
            inc.fragCount = fragCount;
            inc.buf.resize(static_cast<size_t>(fragCount) * kReliableFragPayload);
            inc.firstSeenUs = nowUs;
        }
        if (inc.fragCount != fragCount)
            return std::nullopt;
        if (!(inc.mask & (1ull << fragIndex))) {
            inc.mask |= 1ull << fragIndex;
            std::memcpy(inc.buf.data() + static_cast<size_t>(fragIndex) * kReliableFragPayload, payload.data(),
                        payload.size());
            if (fragIndex == fragCount - 1)
                inc.lastLen = payload.size();
        }

        const uint64_t full = fragCount == 64 ? ~0ull : ((1ull << fragCount) - 1);
        if ((inc.mask & full) != full)
            return std::nullopt;
        std::vector<uint8_t> out(
            inc.buf.begin(), inc.buf.begin() + static_cast<size_t>(fragCount - 1) * kReliableFragPayload + inc.lastLen);
        incoming_.erase(messageId);
        doneMasks_[messageId] = full;
        doneOrder_.push_back(messageId);
        if (doneOrder_.size() > 32) {
            doneMasks_.erase(doneOrder_.front());
            doneOrder_.pop_front();
        }
        return out;
    }

    // Bitmap of received fragments for acking. Covers both in-progress and
    // recently completed messages; unknown ids yield zero, which the sender
    // treats as "nothing received yet".
    uint64_t ackMask(uint32_t messageId) const {
        if (const auto it = doneMasks_.find(messageId); it != doneMasks_.end())
            return it->second;
        if (const auto it = incoming_.find(messageId); it != incoming_.end())
            return it->second.mask;
        return 0;
    }

    // New session: forget both half-received and recently completed messages.
    void reset() {
        incoming_.clear();
        doneMasks_.clear();
        doneOrder_.clear();
    }

    // Drops incomplete messages that never finished (sender gave up or the
    // fragments rotted). Call occasionally; ten seconds is far beyond any
    // retransmission schedule.
    void sweep(uint64_t nowUs) {
        for (auto it = incoming_.begin(); it != incoming_.end();) {
            if (nowUs - it->second.firstSeenUs > 10'000'000)
                it = incoming_.erase(it);
            else
                ++it;
        }
    }

private:
    struct Incoming {
        uint16_t fragCount = 0;
        uint64_t mask = 0;
        uint64_t firstSeenUs = 0;
        size_t lastLen = 0;
        std::vector<uint8_t> buf;
    };
    std::map<uint32_t, Incoming> incoming_;
    std::map<uint32_t, uint64_t> doneMasks_;
    std::deque<uint32_t> doneOrder_;
};

}  // namespace remoteflash
