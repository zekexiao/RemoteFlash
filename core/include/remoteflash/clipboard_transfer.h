#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "remoteflash/protocol.h"
#include "remoteflash/reliable.h"

namespace remoteflash {

inline bool isClipboardPng(std::string_view data) {
    constexpr std::string_view header{"\x89PNG\r\n\x1a\n\0\0\0\x0dIHDR", 16};
    if (data.size() < 33 || !data.starts_with(header))
        return false;
    const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
    const auto dimension = [&](size_t i) {
        return (uint32_t{bytes[i]} << 24) | (uint32_t{bytes[i + 1]} << 16) | (uint32_t{bytes[i + 2]} << 8) |
               bytes[i + 3];
    };
    const uint32_t width = dimension(16), height = dimension(20);
    return width != 0 && height != 0 && uint64_t{width} * height <= 64 * 1024 * 1024;
}

class ClipPngRx {
public:
    // Reliable acks let the sender deliver these in order, one message at a time.
    std::optional<std::string> accept(const ClipUpdateMsg& msg) {
        if (msg.offset == 0) {
            if (!isClipboardPng({reinterpret_cast<const char*>(msg.data.data()), msg.data.size()}))
                return std::nullopt;
            clock_ = msg.clock;
            auth_ = msg.auth;
            total_ = msg.total;
            data_.clear();
        }
        if (msg.clock != clock_ || msg.auth.senderAllowRev != auth_.senderAllowRev ||
            msg.auth.receiverAllowRev != auth_.receiverAllowRev || msg.total != total_ || msg.offset != data_.size())
            return std::nullopt;
        data_.append(reinterpret_cast<const char*>(msg.data.data()), msg.data.size());
        if (data_.size() == total_) {
            total_ = 0;
            return std::exchange(data_, {});
        }
        return std::nullopt;
    }

    void reset() { *this = {}; }

private:
    uint64_t clock_ = 0;
    AllowAuth auth_{};
    uint32_t total_ = 0;
    std::string data_;
};

class ClipPngTx {
public:
    void begin(uint64_t clock, const AllowAuth& auth, std::string data) {
        *this = {};
        clock_ = clock;
        auth_ = auth;
        data_ = std::move(data);
    }

    void pump(ReliableTx& tx, const AllowAuth& auth) {
        if (data_.empty())
            return;
        if (auth.senderAllowRev != auth_.senderAllowRev || auth.receiverAllowRev != auth_.receiverAllowRev) {
            reset();
            return;
        }
        if (pending_ && tx.pending(*pending_))
            return;
        if (offset_ == data_.size()) {
            reset();
            return;
        }
        if (tx.inFlight() >= 6)
            return;
        const size_t len = std::min(kClipPngChunkBytes, data_.size() - offset_);
        std::array<uint8_t, kReliableMaxMessage> buf;
        const auto* bytes = reinterpret_cast<const uint8_t*>(data_.data()) + offset_;
        const size_t n =
            buildClipPngChunk(buf, auth_, clock_, static_cast<uint32_t>(data_.size()), offset_, {bytes, len});
        if ((pending_ = tx.queue({buf.data(), n})))
            offset_ += static_cast<uint32_t>(len);
    }

    void reset() { *this = {}; }

private:
    uint64_t clock_ = 0;
    AllowAuth auth_{};
    uint32_t offset_ = 0;
    std::optional<uint32_t> pending_;
    std::string data_;
};

}  // namespace remoteflash
