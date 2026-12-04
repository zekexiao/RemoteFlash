#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "remoteflash/protocol.h"

// TCP record framing shared by every v3 component that speaks TCP: the relay
// servers (TFR3 control messages and paired-session traffic) and the two
// endpoints (infrastructure control AND encrypted session records).
//
// A record on the wire is `length:u16` (little-endian, the byte count that
// follows, excluding the length field itself) then the record bytes. Legal
// lengths are 1..kMaxRecordSize - the same budget as a UDP datagram, so
// session records need no re-segmentation. A zero, oversized, truncated
// (EOF with residue) or otherwise malformed record is fatal for the
// connection: the caller must close it.
namespace remoteflash {

inline constexpr uint16_t kMaxRecordSize = static_cast<uint16_t>(kMaxDatagram);
inline constexpr size_t kRecordLenSize = 2;
// Largest framed record: length field + body.
inline constexpr size_t kMaxRecordFramedSize = kRecordLenSize + kMaxRecordSize;

// Writes length + body into out; returns the total size, 0 when the record
// size is illegal or out is too small.
inline size_t writeRecordFramed(std::span<uint8_t> out, std::span<const uint8_t> record) {
    const size_t n = record.size();
    if (n < 1 || n > kMaxRecordSize || out.size() < kRecordLenSize + n)
        return 0;
    out[0] = static_cast<uint8_t>(n & 0xff);
    out[1] = static_cast<uint8_t>(n >> 8);
    std::memcpy(out.data() + kRecordLenSize, record.data(), n);
    return kRecordLenSize + n;
}

// Streaming decoder. feed() appends received bytes and invokes onRecord for
// every complete record; it returns false on a framing violation, after
// which the decoder is unusable and the connection must be closed. Records
// produced by one feed call refer to caller-owned buffers only for the
// duration of the callback. leftover() non-empty at EOF means a truncated
// record: close per spec.
class RecordFrameDecoder {
public:
    template <typename Fn>
    bool feed(const uint8_t* data, size_t n, Fn&& onRecord) {
        buf_.insert(buf_.end(), data, data + n);
        size_t consumed = 0;
        while (buf_.size() - consumed >= kRecordLenSize) {
            const uint8_t* p = buf_.data() + consumed;
            const size_t len = static_cast<size_t>(p[0]) | (static_cast<size_t>(p[1]) << 8);
            if (len < 1 || len > kMaxRecordSize) {
                ok_ = false;
                return false;
            }
            if (buf_.size() - consumed - kRecordLenSize < len)
                break;  // body not fully buffered yet
            onRecord(p + kRecordLenSize, len);
            consumed += kRecordLenSize + len;
        }
        if (consumed)
            buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(consumed));
        return true;
    }

    bool ok() const { return ok_; }
    size_t leftover() const { return buf_.size(); }
    // Bytes currently buffered but not yet delivered, incl. the length field
    // of a partial record. Bounded by one record because complete records are
    // delivered synchronously.
    size_t pendingBytes() const { return buf_.size(); }

private:
    std::vector<uint8_t> buf_;
    bool ok_ = true;
};

}  // namespace remoteflash
