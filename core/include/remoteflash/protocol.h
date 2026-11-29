#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

// Wire format. All integers are little-endian.
//
// Datagram = PacketHeader (12 bytes, plaintext; AEAD associated data and
// nonce) + channel payload (+ 16 byte AEAD tag once encrypted).
namespace remoteflash {

inline constexpr uint16_t kDefaultPort = 47800;
inline constexpr uint8_t kProtocolVersion = 2;
inline constexpr size_t kMaxDatagram = 1400;
inline constexpr size_t kPacketHeaderSize = 12;
inline constexpr size_t kVideoHeaderSize = 24;
inline constexpr size_t kAeadTagSize = 16;
inline constexpr size_t kMaxVideoPayload =
    kMaxDatagram - kPacketHeaderSize - kVideoHeaderSize - kAeadTagSize;
inline constexpr size_t kMaxFrameSize = 64u * 1024 * 1024;

enum class Channel : uint8_t { Control = 0, Video = 1, Audio = 2, Input = 3 };
enum class FrameType : uint8_t { Delta = 0, Key = 1 };
enum class Codec : uint8_t { H264 = 0, Hevc = 1 };
enum class ControlType : uint8_t { Hello = 1, Ping = 2, Pong = 3, Nack = 4, Input = 5, KeyReply = 6, Feedback = 7, CursorPos = 8,
                                   ReliableChunk = 9, ReliableAck = 10, Bye = 11 };

// Application payloads carried inside ReliableChunk messages: the first byte
// of the reassembled message selects the consumer.
enum class ReliableApp : uint8_t { ClipboardText = 1, FileMeta = 2, FileChunk = 3, SessionConfig = 4,
                                   TextInput = 5 };

// Client-driven session configuration, sent over the reliable layer whenever
// it changes (and once per session establishment). The host clamps its
// adaptive ceilings to these values; its own configured limits and the
// monitor's real capabilities remain the upper bound.
// Payload after the app tag: bitrateCapMbps(4) fpsCap(2) flags(1); bit0 of
// flags enables clipboard sync.

// File transfer over the reliable layer. Each file chunk is its own reliable
// message, so per-message loss recovery comes from the layer and the file
// protocol only adds indexing - chunks may complete out of order and are
// written by offset. The sender derives exact progress for free: a chunk has
// arrived precisely when its reliable message is fully acked.
//
// FileMeta payload after the app tag: fileId(4) chunkCount(4) fileSize(8) nameLen(2) name(utf8)
// FileChunk payload after the app tag: fileId(4) chunkIndex(4) data(...)
inline constexpr size_t kFileChunkSize = 56 * 1024;  // data bytes per chunk, inside the 61440-byte message cap
inline constexpr size_t kFileMetaMaxName = 512;

// Clipboard texts larger than this are not synchronized (images and other
// rich clipboard formats are a separate feature).
inline constexpr size_t kClipboardMaxBytes = 56 * 1024;

enum class InputType : uint8_t { MouseMove = 1, MouseButton = 2, Wheel = 3, Key = 4 };

// One input event. x/y are normalized to 0..65535 over the captured monitor.
// Mouse buttons: 0 left, 1 right, 2 middle, 3 x1, 4 x2. Keys use Windows scan
// codes; scan & 0xff00 marks an extended key. Ids deduplicate retransmissions.
struct InputEvent {
    uint32_t id = 0;
    InputType type = InputType::MouseMove;
    uint16_t x = 0;
    uint16_t y = 0;
    uint8_t button = 0;
    uint8_t down = 0;
    int16_t wheel = 0;
    uint16_t scan = 0;
};

inline constexpr size_t kInputEventSize = 14;

inline constexpr size_t kMaxNackBitmapBytes = 160;  // covers frames of up to 1280 fragments (~1.7 MB)

inline constexpr uint8_t kHelloRequestKeyFrame = 1 << 0;
inline constexpr uint8_t kHelloHasLastFrame = 1 << 1;
inline constexpr uint8_t kHelloHasKey = 1 << 2;
inline constexpr uint8_t kHelloHasCodecCaps = 1 << 3;
inline constexpr uint8_t kHelloHasNatType = 1 << 4;
inline constexpr uint8_t kHelloHasVersion = 1 << 5;

// Decode capabilities the client advertises in Hello (bitmask). A bit means
// the client can decode that codec well - hardware accelerated where the
// platform makes the distinction.
inline constexpr uint8_t kCodecCapH264 = 1 << 0;
inline constexpr uint8_t kCodecCapHevc = 1 << 1;

inline constexpr size_t kHandshakeKeySize = 32;

struct PacketHeader {
    Channel channel = Channel::Control;
    uint8_t flags = 0;
    uint16_t session = 0;
    uint64_t seq = 0;
};

struct VideoHeader {
    uint32_t frameId = 0;
    uint16_t fragIndex = 0;
    uint16_t fragCount = 0;
    FrameType type = FrameType::Delta;
    Codec codec = Codec::Hevc;
    uint16_t reserved = 0;
    uint64_t captureTsUs = 0;
    uint32_t frameSize = 0;
};

// Client -> host keepalive. Also carries key frame requests and the last frame
// the client decoded, so the host can heal a lost tail frame on a static screen.
struct Hello {
    uint8_t flags = 0;
    uint32_t lastFrameId = 0;
    std::array<uint8_t, kHandshakeKeySize> publicKey{};
    uint8_t codecCaps = 0;
    uint8_t natType = 0;  // remoteflash::NatType as detected by the client; 0 = unknown/not reported
    uint8_t version = 0;
};

// Host -> client key exchange response. The echoed client key binds the reply
// to one particular Hello. The optional ed25519 signature covers both public
// keys and the protocol version concatenated (server || client || version) and
// is produced with the host long-term identity key registered at the master;
// clients in rendezvous mode require and verify it, so nobody along the
// plaintext handshake path can substitute keys.
inline constexpr size_t kHandshakeSignatureSize = 64;
struct KeyReply {
    std::array<uint8_t, kHandshakeKeySize> serverPublicKey{};
    std::array<uint8_t, kHandshakeKeySize> clientPublicKey{};
    std::array<uint8_t, kHandshakeSignatureSize> signature{};
    bool hasSignature = false;
    uint8_t version = kProtocolVersion;
};
inline constexpr size_t kHandshakeTranscriptSize = 2 * kHandshakeKeySize + 1;
inline void buildHandshakeTranscript(uint8_t out[kHandshakeTranscriptSize], const KeyReply& r) {
    std::memcpy(out, r.serverPublicKey.data(), kHandshakeKeySize);
    std::memcpy(out + kHandshakeKeySize, r.clientPublicKey.data(), kHandshakeKeySize);
    out[2 * kHandshakeKeySize] = r.version;
}

struct Ping {
    uint64_t clientTsUs = 0;
};

struct Pong {
    uint64_t clientTsUs = 0;
    uint64_t hostTsUs = 0;
};

// Client -> host network quality report, sent over the encrypted control
// channel. Packet and frame counts cover only the reported window.
struct Feedback {
    uint32_t windowMs = 0;
    uint32_t packetsReceived = 0;
    uint32_t packetsLost = 0;
    uint32_t framesLost = 0;
    uint32_t rttUs = 0;
    uint32_t latencyUs = 0;  // capture -> decoded, smoothed
};

// Small shape vocabulary understood by the client's locally rendered cursor.
// Unknown/custom host cursors fall back to Arrow.
enum class CursorShape : uint8_t {
    Arrow = 0, IBeam = 1, Wait = 2, Cross = 3, Hand = 4, No = 5,
    SizeAll = 6, SizeNS = 7, SizeWE = 8, SizeNWSE = 9, SizeNESW = 10,
    AppStarting = 11, Help = 12, UpArrow = 13
};

// Host -> client cursor position, normalized to 0..65535 over the captured
// monitor. Rendered locally by the client so the video encoder does not carry it.
struct CursorPos {
    uint16_t x = 0;
    uint16_t y = 0;
    uint8_t visible = 0;
    uint8_t shape = 0;
};

// Client -> host: resend the fragments of `frameId` whose bit is set.
// Bit i of byte i/8 (least significant first) is fragment i.
struct Nack {
    uint32_t frameId = 0;
    uint16_t fragCount = 0;
    std::span<const uint8_t> bitmap;
};

class ByteWriter {
public:
    explicit ByteWriter(std::span<uint8_t> buf) : p_(buf.data()), end_(buf.data() + buf.size()), begin_(buf.data()) {}

    template <typename T>
    void put(T v) {
        if (static_cast<size_t>(end_ - p_) < sizeof(T)) {
            ok_ = false;
            return;
        }
        for (size_t i = 0; i < sizeof(T); ++i)
            *p_++ = static_cast<uint8_t>(static_cast<uint64_t>(v) >> (8 * i));
    }
    void putBytes(std::span<const uint8_t> b) {
        if (static_cast<size_t>(end_ - p_) < b.size()) {
            ok_ = false;
            return;
        }
        std::memcpy(p_, b.data(), b.size());
        p_ += b.size();
    }
    bool ok() const { return ok_; }
    size_t size() const { return static_cast<size_t>(p_ - begin_); }

private:
    uint8_t* p_;
    uint8_t* end_;
    uint8_t* begin_;
    bool ok_ = true;
};

class ByteReader {
public:
    explicit ByteReader(std::span<const uint8_t> buf) : p_(buf.data()), end_(buf.data() + buf.size()) {}

    template <typename T>
    T get() {
        if (static_cast<size_t>(end_ - p_) < sizeof(T)) {
            ok_ = false;
            return T{};
        }
        uint64_t v = 0;
        for (size_t i = 0; i < sizeof(T); ++i)
            v |= static_cast<uint64_t>(*p_++) << (8 * i);
        return static_cast<T>(v);
    }
    bool take(size_t n) {
        if (static_cast<size_t>(end_ - p_) < n) {
            ok_ = false;
            return false;
        }
        p_ += n;
        return true;
    }
    std::span<const uint8_t> rest() const { return {p_, static_cast<size_t>(end_ - p_)}; }
    void fail() { ok_ = false; }
    bool ok() const { return ok_; }

private:
    const uint8_t* p_;
    const uint8_t* end_;
    bool ok_ = true;
};

inline void write(ByteWriter& w, const PacketHeader& h) {
    w.put(static_cast<uint8_t>(h.channel));
    w.put(h.flags);
    w.put(h.session);
    w.put(h.seq);
}

inline PacketHeader readPacketHeader(ByteReader& r) {
    PacketHeader h;
    h.channel = static_cast<Channel>(r.get<uint8_t>());
    h.flags = r.get<uint8_t>();
    h.session = r.get<uint16_t>();
    h.seq = r.get<uint64_t>();
    return h;
}

inline void write(ByteWriter& w, const VideoHeader& h) {
    w.put(h.frameId);
    w.put(h.fragIndex);
    w.put(h.fragCount);
    w.put(static_cast<uint8_t>(h.type));
    w.put(static_cast<uint8_t>(h.codec));
    w.put(h.reserved);
    w.put(h.captureTsUs);
    w.put(h.frameSize);
}

inline VideoHeader readVideoHeader(ByteReader& r) {
    VideoHeader h;
    h.frameId = r.get<uint32_t>();
    h.fragIndex = r.get<uint16_t>();
    h.fragCount = r.get<uint16_t>();
    h.type = static_cast<FrameType>(r.get<uint8_t>());
    h.codec = static_cast<Codec>(r.get<uint8_t>());
    h.reserved = r.get<uint16_t>();
    h.captureTsUs = r.get<uint64_t>();
    h.frameSize = r.get<uint32_t>();
    return h;
}

inline void write(ByteWriter& w, const Hello& m) {
    w.put(static_cast<uint8_t>(ControlType::Hello));
    w.put(m.flags);
    w.put(m.lastFrameId);
    if (m.flags & kHelloHasKey)
        w.putBytes({m.publicKey.data(), m.publicKey.size()});
    if (m.flags & kHelloHasCodecCaps)
        w.put(m.codecCaps);
    if (m.flags & kHelloHasNatType)
        w.put(m.natType);
    if (m.flags & kHelloHasVersion)
        w.put(m.version);
}

inline void write(ByteWriter& w, const KeyReply& m) {
    w.put(static_cast<uint8_t>(ControlType::KeyReply));
    w.putBytes({m.serverPublicKey.data(), m.serverPublicKey.size()});
    w.putBytes({m.clientPublicKey.data(), m.clientPublicKey.size()});
    w.put(m.version);
    if (m.hasSignature)
        w.putBytes({m.signature.data(), m.signature.size()});
}

// Client -> host graceful disconnect. No payload; three copies are sent so
// the host tears the session down at once instead of after the keepalive
// timeout (which would also reject the client's own reconnect until then).
struct Bye {};

inline void write(ByteWriter& w, const Bye&) {
    w.put(static_cast<uint8_t>(ControlType::Bye));
}

inline void write(ByteWriter& w, const Ping& m) {
    w.put(static_cast<uint8_t>(ControlType::Ping));
    w.put(m.clientTsUs);
}

inline void write(ByteWriter& w, const Pong& m) {
    w.put(static_cast<uint8_t>(ControlType::Pong));
    w.put(m.clientTsUs);
    w.put(m.hostTsUs);
}

inline Hello readHello(ByteReader& r) {
    Hello m;
    m.flags = r.get<uint8_t>();
    m.lastFrameId = r.get<uint32_t>();
    if ((m.flags & kHelloHasKey) && r.ok()) {
        const auto rest = r.rest();
        if (rest.size() < kHandshakeKeySize) {
            r.fail();
            return {};
        }
        if (!r.take(kHandshakeKeySize))
            return {};
        std::memcpy(m.publicKey.data(), rest.data(), kHandshakeKeySize);
    }
    if ((m.flags & kHelloHasCodecCaps) && r.ok())
        m.codecCaps = r.get<uint8_t>();
    if ((m.flags & kHelloHasNatType) && r.ok())
        m.natType = r.get<uint8_t>();
    if ((m.flags & kHelloHasVersion) && r.ok())
        m.version = r.get<uint8_t>();
    return m;
}

inline KeyReply readKeyReply(ByteReader& r) {
    KeyReply m;
    const auto rest = r.rest();
    if (rest.size() < 2 * kHandshakeKeySize + 1) {
        r.fail();
        return {};
    }
    if (!r.take(2 * kHandshakeKeySize))
        return {};
    std::memcpy(m.serverPublicKey.data(), rest.data(), kHandshakeKeySize);
    std::memcpy(m.clientPublicKey.data(), rest.data() + kHandshakeKeySize, kHandshakeKeySize);
    m.version = r.get<uint8_t>();
    if (r.rest().size() >= kHandshakeSignatureSize) {
        std::memcpy(m.signature.data(), r.rest().data(), kHandshakeSignatureSize);
        r.take(kHandshakeSignatureSize);
        m.hasSignature = true;
    }
    return m;
}

inline Ping readPing(ByteReader& r) { return {r.get<uint64_t>()}; }

inline Pong readPong(ByteReader& r) {
    Pong m;
    m.clientTsUs = r.get<uint64_t>();
    m.hostTsUs = r.get<uint64_t>();
    return m;
}

inline void write(ByteWriter& w, const Feedback& m) {
    w.put(static_cast<uint8_t>(ControlType::Feedback));
    w.put(m.windowMs);
    w.put(m.packetsReceived);
    w.put(m.packetsLost);
    w.put(m.framesLost);
    w.put(m.rttUs);
    w.put(m.latencyUs);
}

inline Feedback readFeedback(ByteReader& r) {
    Feedback m;
    m.windowMs = r.get<uint32_t>();
    m.packetsReceived = r.get<uint32_t>();
    m.packetsLost = r.get<uint32_t>();
    m.framesLost = r.get<uint32_t>();
    m.rttUs = r.get<uint32_t>();
    m.latencyUs = r.get<uint32_t>();
    return m;
}

inline void write(ByteWriter& w, const CursorPos& m) {
    w.put(static_cast<uint8_t>(ControlType::CursorPos));
    w.put(m.x);
    w.put(m.y);
    w.put(m.visible);
    w.put(m.shape);
}

inline CursorPos readCursorPos(ByteReader& r) {
    CursorPos m;
    m.x = r.get<uint16_t>();
    m.y = r.get<uint16_t>();
    m.visible = r.get<uint8_t>();
    m.shape = r.get<uint8_t>();
    return m;
}

inline void writeEvent(ByteWriter& w, const InputEvent& e) {
    w.put(e.id);
    w.put(static_cast<uint8_t>(e.type));
    w.put(e.x);
    w.put(e.y);
    w.put(e.button);
    w.put(e.down);
    w.put(e.wheel);
    w.put(e.scan);
}

inline InputEvent readEvent(ByteReader& r) {
    InputEvent e;
    e.id = r.get<uint32_t>();
    e.type = static_cast<InputType>(r.get<uint8_t>());
    e.x = r.get<uint16_t>();
    e.y = r.get<uint16_t>();
    e.button = r.get<uint8_t>();
    e.down = r.get<uint8_t>();
    e.wheel = r.get<int16_t>();
    e.scan = r.get<uint16_t>();
    return e;
}

inline void write(ByteWriter& w, const Nack& m) {
    w.put(static_cast<uint8_t>(ControlType::Nack));
    w.put(m.frameId);
    w.put(m.fragCount);
    w.putBytes(m.bitmap);
}

// The returned bitmap span refers into the reader's buffer.
inline Nack readNack(ByteReader& r) {
    Nack m;
    m.frameId = r.get<uint32_t>();
    m.fragCount = r.get<uint16_t>();
    const size_t bytes = (static_cast<size_t>(m.fragCount) + 7) / 8;
    const auto rest = r.rest();
    if (rest.size() < bytes || bytes == 0 || bytes > kMaxNackBitmapBytes)
        return {};
    m.bitmap = rest.first(bytes);
    return m;
}

// One fragment of a reliable message. The payload span refers into the
// reader's buffer on the receive path.
struct ReliableChunk {
    uint32_t messageId = 0;
    uint16_t fragIndex = 0;
    uint16_t fragCount = 0;
    std::span<const uint8_t> payload;
};

inline size_t writeReliableChunk(std::span<uint8_t> out, uint32_t messageId, uint16_t fragIndex, uint16_t fragCount,
                                 std::span<const uint8_t> payload) {
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ControlType::ReliableChunk));
    w.put(messageId);
    w.put(fragIndex);
    w.put(fragCount);
    w.putBytes(payload);
    return w.ok() ? w.size() : 0;
}

inline ReliableChunk readReliableChunk(ByteReader& r) {
    ReliableChunk m;
    m.messageId = r.get<uint32_t>();
    m.fragIndex = r.get<uint16_t>();
    m.fragCount = r.get<uint16_t>();
    m.payload = r.rest();
    if (m.payload.empty())
        r.fail();
    return m;
}

inline size_t writeReliableAck(std::span<uint8_t> out, uint32_t messageId, uint64_t bitmap) {
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ControlType::ReliableAck));
    w.put(messageId);
    w.put(bitmap);
    return w.ok() ? w.size() : 0;
}

// Builds a control datagram into buf, returns its size (0 on overflow).
template <typename Msg>
size_t buildControl(std::span<uint8_t> buf, uint64_t seq, const Msg& msg) {
    ByteWriter w(buf);
    write(w, PacketHeader{Channel::Control, 0, 0, seq});
    write(w, msg);
    return w.ok() ? w.size() : 0;
}

}  // namespace remoteflash
