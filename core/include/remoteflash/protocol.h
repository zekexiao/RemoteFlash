#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

#include "remoteflash/crypto.h"

// Wire format v5. All integers are little-endian.
//
// UDP datagram = PacketHeader (12 bytes, plaintext; AEAD associated data and
// nonce) + channel payload (+ 16 byte AEAD tag once encrypted), total cap
// 1200 bytes: the IPv6 minimum MTU minus IP and UDP headers, which also covers
// WireGuard tunnels and every stacked encapsulation below that. On TCP the same
// records travel length-framed: u16 record size, 1..1200 (see
// record_framing.h); the session handshake and crypto rules are identical on
// both transports.
//
// v4 replaced the X25519 key exchange with X-Wing (ML-KEM-768 + X25519). The
// KEM key and ciphertext no longer fit one datagram, so the handshake messages
// travel as HandshakePart slices; see the Hello/KeyReply constants below.
// v5 adds the host's ed25519 identity key to the signed KeyReply, so a direct
// connection (no master to vouch for the key) can pin it on first use. The
// version is a clean cut: endpoints that speak a different version must not be
// paired. Infrastructure messages use the TFR3 magic (relay_protocol.h).
namespace remoteflash {

inline constexpr uint16_t kDefaultPort = 47800;
inline constexpr uint8_t kProtocolVersion = 5;
inline constexpr size_t kMaxDatagram = 1200;
inline constexpr size_t kPacketHeaderSize = 12;
inline constexpr size_t kVideoHeaderSize = 24;
inline constexpr size_t kAeadTagSize = 16;
inline constexpr size_t kMaxVideoPayload = kMaxDatagram - kPacketHeaderSize - kVideoHeaderSize - kAeadTagSize;
inline constexpr size_t kMaxFrameSize = 64u * 1024 * 1024;

enum class Channel : uint8_t { Control = 0, Video = 1, Audio = 2, Input = 3 };
enum class FrameType : uint8_t { Delta = 0, Key = 1 };
enum class Codec : uint8_t { H264 = 0, Hevc = 1 };

// Control channel message types. v3 removes the old bulk Input channel (5):
// input now runs as the ordered reliable InputOp stream plus a realtime
// PointerMove datagram, and adds the full-load path probe (13..16).
// clang-format off
enum class ControlType : uint8_t {
    Hello = 1, Ping = 2, Pong = 3, Nack = 4, KeyReply = 6, Feedback = 7, CursorPos = 8,
    ReliableChunk = 9, ReliableAck = 10, Bye = 11, PointerMove = 12,
    ProbeRequest = 13, ProbeSent = 14, ProbeData = 15, ProbeAck = 16,
    SwitchPath = 17, SwitchAck = 18,
};

// Application payloads carried inside ReliableChunk messages: the first byte
// of the reassembled message selects the consumer.
enum class ReliableApp : uint8_t {
    SessionOpen = 1, AllowUpdate = 2, SessionConfig = 3, FileMeta = 4, FileChunk = 5,
    InputOp = 6, ClipUpdate = 7, ClipResult = 8, FileResult = 9, PasteResult = 10,
    MediaInfo = 11,  // host -> client: what the capture/encoder hardware can actually do
    FileResume = 12, // host -> client: which chunks of an upload it already holds
};
// clang-format on

// Caps and Allow share one bit definition. Caps answer
// "what can this adapter do at all", Allow answers "what is this session
// allowed to do right now". Actual usability is
// capsIntersection & localAllow & remoteAllow, with bit 5 gated by bit 3.
inline constexpr uint32_t kCapKeyPhysical = 1u << 0;   // HID keyboard inject
inline constexpr uint32_t kCapTextEdit = 1u << 1;      // IME committed text
inline constexpr uint32_t kCapPointer = 1u << 2;       // absolute pointer, buttons, wheel
inline constexpr uint32_t kCapClipToHost = 1u << 3;    // client -> host clipboard write
inline constexpr uint32_t kCapClipFromHost = 1u << 4;  // host -> client clipboard write
inline constexpr uint32_t kCapPasteVersioned = 1u << 5; // Paste of a named clipboard version
inline constexpr uint32_t kCapFileUpload = 1u << 6;    // client -> host file transfer
inline constexpr uint32_t kCapsDefined = (1u << 7) - 1;

// The auth prefix carried by every permission-gated reliable message: the
// sender's own allow revision and the receiver revision the sender believes
// in. Both are u64.
struct AllowAuth {
    uint64_t senderAllowRev = 0;
    uint64_t receiverAllowRev = 0;
};
inline constexpr size_t kAllowAuthSize = 16;

// ---------------------------------------------------------------------------
// SessionOpen / AllowUpdate / SessionConfig
// ---------------------------------------------------------------------------

// Bidirectional, same layout both directions; the direction distinguishes
// request from the host's reply. Implicit initial authorization revision 1.
// `nonce` is chosen by the client and echoed by the host. A standby path
// carries it in SwitchPath, which is how the host knows the path belongs to
// the same session rather than to another client that shares the password.
struct SessionOpenMsg {
    uint32_t caps = 0;
    uint32_t allow = 0;
    uint64_t nonce = 0;
};
inline constexpr size_t kSessionOpenBodySize = 16;

struct AllowUpdateMsg {
    uint64_t revision = 0;  // starts at 2 for the first update
    uint32_t allow = 0;
};
inline constexpr size_t kAllowUpdateBodySize = 12;

// Preference values. Codec values mirror Codec (H264 = 0, Hevc = 1); the
// 0xFF sentinel is "let the host pick". Chroma is explicit because gray is a
// client requirement (low-latency mode), not a host policy.
inline constexpr uint8_t kMediaCodecAuto = 0xFF;
inline constexpr uint8_t kMediaChromaAuto = 0;     // host picks 4:2:0
inline constexpr uint8_t kMediaChromaYuv420 = 1;
inline constexpr uint8_t kMediaChromaYuv444 = 2;
inline constexpr uint8_t kMediaChromaGray = 3;

// Client-driven media requirement, full overwrite, revision monotonic from 1.
// Independent of the authorization revision. Every field describes what the
// client wants, not what the host can do: the host clamps against its own
// hardware/encoder capabilities and reports them in MediaInfo. Zero means "no
// client requirement" for the numeric caps, so a later configuration that
// removes a cap really restores the host's ceiling.
struct SessionConfigMsg {
    uint64_t revision = 0;
    uint32_t bitrateCapMbps = 0;  // 0 = no client cap
    uint16_t fpsCap = 0;          // 0 = no client cap
    uint8_t codec = kMediaCodecAuto;
    uint8_t chroma = kMediaChromaAuto;
};
inline constexpr size_t kSessionConfigBodySize = 16;

// Host media capabilities (MediaInfo). Codec bits reuse kCodecCap*; chroma
// bits use their own mask because kCodecCapChroma444 is a decoder-only claim.
inline constexpr uint8_t kChromaCapYuv420 = 1 << 0;
inline constexpr uint8_t kChromaCapYuv444 = 1 << 1;
inline constexpr uint8_t kChromaCapGray = 1 << 2;

// Host -> client after SessionOpen: the encoder/capture ceilings the client
// picks its requirements within. maxFps 0 = the host sets no cap; maxBitrate 0
// = no fixed host ceiling (the adaptive controller follows the client's cap).
struct MediaInfoMsg {
    uint8_t codecCaps = 0;
    uint8_t chromaCaps = 0;
    uint16_t maxFps = 0;
    uint16_t maxBitrateMbps = 0;
};
inline constexpr size_t kMediaInfoBodySize = 6;

// ---------------------------------------------------------------------------
// InputOp: one ordered reliable stream carrying all discrete input actions
// ---------------------------------------------------------------------------

// clang-format off
enum class InputOpKind : uint8_t {
    Key = 1, CommitText = 2, Edit = 3, Button = 4, Wheel = 5, ReleaseAll = 6, Paste = 7,
};
// clang-format on

// Edit actions (each executes once; unlike the old key-repeat semantics).
enum class EditAction : uint8_t { Backspace = 1, Enter = 2, Tab = 3 };

inline constexpr size_t kCommitTextMaxBytes = 4096;  // legal UTF-8, 1..4096

// Parsed InputOp. Body fields are populated per kind; text refers into the
// received message buffer.
struct InputOpMsg {
    AllowAuth auth;
    uint64_t seq = 0;
    InputOpKind kind = InputOpKind::Key;
    // Key: USB HID page 0x07 usage, left/right modifiers distinct.
    uint16_t page = 0;
    uint16_t usage = 0;
    uint8_t down = 0;
    // Edit
    uint8_t action = 0;
    // Button / Wheel
    uint8_t button = 0;
    uint16_t x = 0;
    uint16_t y = 0;
    uint64_t pointerSeq = 0;
    int16_t dx = 0;
    int16_t dy = 0;
    // Paste
    uint64_t clock = 0;
    // CommitText
    std::span<const uint8_t> text;
};

// Mouse buttons 0..4 keep the v2 numbering (left, right, middle, x1, x2).
inline constexpr uint8_t kInputMouseButtonMax = 4;

// ---------------------------------------------------------------------------
// Realtime pointer position (encrypted ControlType::PointerMove)
// ---------------------------------------------------------------------------

// Coordinates 0..65535 over the shared picture's first/last pixel.
// afterOp is the InputOp seq of the last Button op (0 = none): the host only
// shows a move once its button dependency executed, which keeps drag
// boundaries correct even when moves arrive before the press.
struct PointerMoveMsg {
    AllowAuth auth;
    uint64_t pointerSeq = 0;
    uint16_t x = 0;
    uint16_t y = 0;
    uint64_t afterOp = 0;
};
inline constexpr size_t kPointerMoveBodySize = kAllowAuthSize + 8 + 2 + 2 + 8;

// ---------------------------------------------------------------------------
// Clipboard
// ---------------------------------------------------------------------------

enum class ClipMode : uint8_t { Text = 1, Clear = 2 };
enum class ClipStatus : uint8_t { Applied = 0, Stale = 1, Denied = 2, Failed = 3 };
// Text payload cap for a single ClipUpdate (message total stays inside the
// reliable layer's 61440-byte limit).
inline constexpr size_t kClipTextMaxBytes = 57344;

struct ClipUpdateMsg {
    AllowAuth auth;
    uint64_t clock = 0;
    uint8_t mode = 0;
    std::span<const uint8_t> data;  // UTF-8 text, empty for Clear
};

struct ClipResultMsg {
    uint64_t clock = 0;
    uint8_t status = 0;  // ClipStatus
};
inline constexpr size_t kClipResultBodySize = 9;

enum class PasteStatus : uint8_t { Committed = 0, Stale = 1, Denied = 2, Failed = 3 };

struct PasteResultMsg {
    uint64_t seq = 0;  // the InputOp seq of the Paste operation
    uint8_t status = 0;
};
inline constexpr size_t kPasteResultBodySize = 9;

// ---------------------------------------------------------------------------
// File transfer over the reliable layer
// ---------------------------------------------------------------------------

// FileMeta payload: auth fileId(4) chunkCount(4) fileSize(8) nameLen(2) name(utf8)
// FileChunk payload: auth fileId(4) chunkIndex(4) data(...)
// FileResult payload: fileId(4) part(4) status(1); part 0xffffffff answers
// the meta, otherwise the chunk index. status: 0 accepted/written,
// 1 rejected, 2 failed.
inline constexpr size_t kFileChunkSize = 56 * 1024;  // data bytes per chunk, inside the 61440-byte message cap
inline constexpr size_t kFileMetaMaxName = 512;
inline constexpr uint32_t kFileResultMetaPart = 0xFFFFFFFFu;

enum class FileStatus : uint8_t { Accepted = 0, Rejected = 1, Failed = 2 };

struct FileResultMsg {
    uint32_t fileId = 0;
    uint32_t part = 0;
    uint8_t status = 0;
};
inline constexpr size_t kFileResultBodySize = 9;

// Host -> client, after an accepted FileMeta: the chunks already on disk
// (bit i of byte b = chunk b * 8 + i). Sent as ordered slices; `last` ends the
// list. A fresh file is one empty last slice.
inline constexpr size_t kFileResumeSliceBytes = 60'000;
inline constexpr size_t kFileResumeHeaderSize = 4 + 4 + 1;

inline size_t fileBitmapBytes(uint32_t chunkCount) {
    return (static_cast<size_t>(chunkCount) + 7) / 8;
}

struct FileResumeMsg {
    uint32_t fileId = 0;
    uint32_t bitmapOffset = 0;  // byte offset of this slice in the bitmap
    bool last = false;
    std::span<const uint8_t> bitmap;
};

// ---------------------------------------------------------------------------
// Full-load path probe (§ 首帧超时与满载 UDP 探测)
// ---------------------------------------------------------------------------

// ProbeData padding makes the encrypted datagram exactly kMaxDatagram:
// header(12) + type(1) + id(8) + padding + tag(16) = 1200.
inline constexpr size_t kProbePadding = kMaxDatagram - kPacketHeaderSize - 1 - 8 - kAeadTagSize;

struct ProbeRequestMsg {
    uint64_t id = 0;
};
struct ProbeSentMsg {
    uint64_t id = 0;
};
struct ProbeAckMsg {
    uint64_t id = 0;
};

// ---------------------------------------------------------------------------
// Core messages (unchanged layout from v2 unless noted)
// ---------------------------------------------------------------------------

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

// VideoHeader.reserved: XOR parity fragments. A parity fragment sets the high
// bit and stores the group size (data fragments covered) in the low 15 bits;
// its fragIndex is the group index and fragCount the number of parity
// fragments. Data fragments leave reserved at 0.
inline constexpr uint16_t kVideoFecParity = 1u << 15;
inline constexpr uint16_t kVideoFecGroupMask = kVideoFecParity - 1;
inline constexpr uint16_t kFecGroupMin = 2;
inline constexpr uint16_t kFecGroupMax = 32;

inline bool isFecParity(const VideoHeader& h) {
    return (h.reserved & kVideoFecParity) != 0;
}
inline uint16_t fecGroupSize(const VideoHeader& h) {
    return static_cast<uint16_t>(h.reserved & kVideoFecGroupMask);
}

inline constexpr uint8_t kHelloRequestKeyFrame = 1 << 0;
inline constexpr uint8_t kHelloHasLastFrame = 1 << 1;
// Carries the handshake key. Only set until the channel is up: once both ends
// have committed the key, repeating 1.2 KB of it every 500 ms would cost a
// mobile link far more than the metadata is worth.
inline constexpr uint8_t kHelloHasKey = 1 << 2;

// Hello: flags, lastFrameId, [key], codecCaps, natType, version. The shape with
// the key is the only message in the protocol that does not fit one datagram,
// so it travels as two HandshakePart slices (see below). Optional semantics ride in
// flags/lastFrameId.
struct Hello {
    uint8_t flags = 0;
    uint32_t lastFrameId = 0;
    HandshakePublicKey publicKey{};  // X-Wing encapsulation key, only when flags & kHelloHasKey
    uint8_t codecCaps = 0;
    uint8_t natType = 0;  // remoteflash::NatType as detected by the client; 0 = unknown
    uint8_t version = kProtocolVersion;
};

// Decode capabilities the client advertises in Hello (bitmask). A bit means
// the client can decode that codec well - hardware accelerated where the
// platform makes the distinction.
inline constexpr uint8_t kCodecCapH264 = 1 << 0;
inline constexpr uint8_t kCodecCapHevc = 1 << 1;
// The client can decode 4:4:4 chroma. Desktop GPUs have no 4:4:4 hardware
// decoder, so this bit means the client can fall back to software decoding.
// Hosts keep 4:2:0 for clients that leave it clear.
inline constexpr uint8_t kCodecCapChroma444 = 1 << 2;

inline constexpr size_t kHandshakeKeySize = kKemPublicKeySize;
inline constexpr size_t kHandshakeKeyHashSize = 32;
inline constexpr size_t kHandshakeCiphertextSize = kKemCiphertextSize;
inline constexpr size_t kHandshakeSignatureSize = 64;

// Both handshake messages outgrow one datagram, so they travel as slices of a
// HandshakePart record. Slices are fixed-size for a given count, so a short or
// invented length can never make a peer accept a partial buffer as a key or a
// ciphertext.
inline constexpr size_t kHandshakePartHeaderSize = 2;  // index, count
inline constexpr size_t kHandshakeChunkSize = kMaxDatagram - kPacketHeaderSize - 1 - kHandshakePartHeaderSize;

inline constexpr size_t kHelloMetaSize = 1 + 4 + 1 + 1 + 1;
inline constexpr size_t kHelloFullSize = kHelloMetaSize + kHandshakeKeySize;

// Host -> client key exchange response: the KEM ciphertext for the key in this
// Hello, a digest of that key so a stale reply is rejected without a
// decapsulation, and the host's ed25519 identity key. The signature over the
// transcript (client key || ciphertext || identity key || version) is mandatory
// in both modes: in device-id mode the client compares the key with the one the
// master supplied (or its pin), and in direct IP mode it shows the fingerprint
// and pins it on first contact. A signed reply is the two-slice shape and an
// unsigned one - only ever used to report a version mismatch - is the
// single-slice shape, so the count alone says which it is.
struct KeyReply {
    HandshakeCiphertext ciphertext{};
    std::array<uint8_t, kHandshakeKeyHashSize> clientKeyHash{};
    std::array<uint8_t, kIdentityPublicKeySize> identityKey{};
    std::array<uint8_t, kHandshakeSignatureSize> signature{};
    bool hasSignature = false;
    uint8_t version = kProtocolVersion;
};
inline constexpr size_t kKeyReplyBodySize =
    kHandshakeCiphertextSize + kHandshakeKeyHashSize + kIdentityPublicKeySize + 1;
inline constexpr size_t kKeyReplySignedBodySize = kKeyReplyBodySize + kHandshakeSignatureSize;

// Every message body, and therefore every slice, has to stay inside one
// datagram: no IP fragmentation, no transport-level reassembly. A steady-state
// Hello and an unsigned KeyReply fit one slice each; the handshake shapes need
// exactly two.
static_assert(kHelloMetaSize <= kHandshakeChunkSize);
static_assert(kHelloFullSize <= 2 * kHandshakeChunkSize);
static_assert(kKeyReplyBodySize <= kHandshakeChunkSize);
static_assert(kKeyReplySignedBodySize <= 2 * kHandshakeChunkSize);

inline constexpr size_t kHandshakeTranscriptSize =
    kHandshakeKeySize + kHandshakeCiphertextSize + kIdentityPublicKeySize + 1;
inline void buildHandshakeTranscript(uint8_t out[kHandshakeTranscriptSize], const HandshakePublicKey& clientKey,
                                     const KeyReply& r) {
    std::memcpy(out, clientKey.data(), kHandshakeKeySize);
    std::memcpy(out + kHandshakeKeySize, r.ciphertext.data(), kHandshakeCiphertextSize);
    std::memcpy(out + kHandshakeKeySize + kHandshakeCiphertextSize, r.identityKey.data(), kIdentityPublicKeySize);
    out[kHandshakeKeySize + kHandshakeCiphertextSize + kIdentityPublicKeySize] = r.version;
}

// A v3 host cannot parse a v4/v5 Hello (the key field grew from 32 to 1216
// bytes), so a newer client facing one gets no reply at all. The reverse
// direction stays diagnosable: the host recognises the old fixed 53-byte Hello
// and answers with the old fixed 78-byte KeyReply, whose version byte is all
// the client needs to report "upgrade the host" instead of timing out.
inline constexpr size_t kLegacyHandshakeKeySize = 32;
inline constexpr size_t kLegacyHelloDatagramSize = kPacketHeaderSize + 1 + 1 + 4 + kLegacyHandshakeKeySize + 3;
inline constexpr size_t kLegacyKeyReplyBodySize = 1 + 2 * kLegacyHandshakeKeySize + 1;
inline constexpr size_t kLegacyKeyReplyPlainSize = kPacketHeaderSize + kLegacyKeyReplyBodySize;

inline bool isLegacyHello(const uint8_t* data, size_t n) {
    return n == kLegacyHelloDatagramSize && data[kPacketHeaderSize] == static_cast<uint8_t>(ControlType::Hello);
}

// v3's KeyReply shape. Only ever used to carry a version mismatch; it is never
// accepted as a real handshake answer.
struct LegacyKeyReply {
    std::array<uint8_t, kLegacyHandshakeKeySize> serverKey{};
    std::array<uint8_t, kLegacyHandshakeKeySize> clientKey{};
    uint8_t version = kProtocolVersion;
};

// Ping carries the client's per-path heartbeat sequence and the control-record
// counters it has sent/received on this path so far. Pong echoes the seq and
// reports the host's counters: the pair gives both endpoints a loss estimate
// per direction without any extra message.
struct Ping {
    uint64_t clientTsUs = 0;
    uint32_t seq = 0;
    uint32_t txRecords = 0;
    uint32_t rxRecords = 0;
};

struct Pong {
    uint64_t clientTsUs = 0;
    uint64_t hostTsUs = 0;
    uint32_t seq = 0;
    uint32_t hostTxRecords = 0;
    uint32_t hostRxRecords = 0;
};

// Client -> host: move the live session onto this path. `nonce` is the value
// the client put in its SessionOpen request; only that client knows it. Sent
// on the target path, authenticated with that path's own keys.
struct SwitchPathMsg {
    uint64_t nonce = 0;
};
inline constexpr size_t kSwitchPathBodySize = 8;
// 0 = the old session was released, `SessionOpen` may now claim the slot on
// this path. 1 = the nonce did not match (or there is nothing to release):
// the client falls back to sending SessionOpen and letting the slot decide.
inline constexpr uint8_t kSwitchAccepted = 0;
inline constexpr uint8_t kSwitchIgnored = 1;

struct SwitchAckMsg {
    uint64_t nonce = 0;
    uint8_t status = kSwitchAccepted;
};
inline constexpr size_t kSwitchAckBodySize = 9;

// Client -> host network quality report, sent over the encrypted control
// channel on UDP. TCP paths keep the report but its loss counters are zero.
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
    Arrow = 0,
    IBeam = 1,
    Wait = 2,
    Cross = 3,
    Hand = 4,
    No = 5,
    SizeAll = 6,
    SizeNS = 7,
    SizeWE = 8,
    SizeNWSE = 9,
    SizeNESW = 10,
    AppStarting = 11,
    Help = 12,
    UpArrow = 13
};

struct CursorPos {
    uint16_t x = 0;
    uint16_t y = 0;
    uint8_t visible = 0;
    uint8_t shape = 0;
};

// Client -> host: resend the fragments of `frameId` whose bit is set.
// UDP only; TCP sessions never NACK.
struct Nack {
    uint32_t frameId = 0;
    uint16_t fragCount = 0;
    std::span<const uint8_t> bitmap;
};

inline constexpr size_t kMaxNackBitmapBytes = 160;  // covers frames of up to 1280 fragments (~1.7 MB)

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

// The Hello body, split into slices across HandshakePart records. Only the
// handshake shape carries the key: once the channel is up the client drops it,
// and the steady-state Hello shrinks back to a single small datagram.
inline size_t helloSize(const Hello& m) {
    return (m.flags & kHelloHasKey) ? kHelloFullSize : kHelloMetaSize;
}

inline size_t writeHelloBody(uint8_t* out, const Hello& m) {
    ByteWriter w({out, helloSize(m)});
    w.put(m.flags);
    w.put(m.lastFrameId);
    if (m.flags & kHelloHasKey)
        w.putBytes(m.publicKey);
    w.put(m.codecCaps);
    w.put(m.natType);
    w.put(m.version);
    return w.ok() ? w.size() : 0;
}

// Parses a complete body of exactly kHelloMetaSize or kHelloFullSize. The size
// decides whether a key is present; a flag that disagrees is malformed.
inline std::optional<Hello> parseHelloBody(std::span<const uint8_t> body) {
    ByteReader r(body);
    Hello m;
    m.flags = r.get<uint8_t>();
    m.lastFrameId = r.get<uint32_t>();
    const bool hasKey = (m.flags & kHelloHasKey) != 0;
    if (body.size() != (hasKey ? kHelloFullSize : kHelloMetaSize))
        return std::nullopt;
    if (hasKey) {
        const auto rest = r.rest();
        if (rest.size() < kHandshakeKeySize + 3)
            return std::nullopt;
        std::memcpy(m.publicKey.data(), rest.data(), kHandshakeKeySize);
        r.take(kHandshakeKeySize);
    }
    m.codecCaps = r.get<uint8_t>();
    m.natType = r.get<uint8_t>();
    m.version = r.get<uint8_t>();
    if (!r.ok() || !r.rest().empty())
        return std::nullopt;
    return m;
}

// A slice of either handshake message. Steady-state messages are one slice; the
// keyed Hello and the signed KeyReply are two.
struct HandshakePart {
    ControlType type = ControlType::Hello;
    uint8_t index = 0;
    uint8_t count = 1;
    std::span<const uint8_t> body{};
};

inline void write(ByteWriter& w, const HandshakePart& m) {
    w.put(static_cast<uint8_t>(m.type));
    w.put(m.index);
    w.put(m.count);
    w.putBytes(m.body);
}

inline constexpr size_t kHandshakePartDatagramSize =
    kPacketHeaderSize + 1 + kHandshakePartHeaderSize + kHandshakeChunkSize;
static_assert(kHandshakePartDatagramSize <= kMaxDatagram);

// Exact body bytes carried by slice `index` of a message whose full body is
// `total`. Returns 0 when the index is out of range. Both the sender (which
// must not pad or truncate) and the receiver (which must reject any other
// length) derive the slice size from this one function.
inline size_t handshakeSliceLength(uint8_t index, size_t total) {
    const size_t off = static_cast<size_t>(index) * kHandshakeChunkSize;
    return off >= total ? 0 : std::min(kHandshakeChunkSize, total - off);
}

// Reassembles HandshakePart slices into one message body. `total` is fixed by
// the slice count (1 or 2), so a short or invented length is rejected instead
// of being trusted as the front of a key. A duplicate index 0 starts a new
// round and drops the stale half; a reordered pair still completes.
template <size_t Capacity>
struct SliceAssembly {
    std::array<uint8_t, Capacity> buf{};
    uint8_t mask = 0;  // bit i set: slice i of the current round is in

    void reset() { mask = 0; }

    std::optional<std::span<const uint8_t>> push(uint8_t index, uint8_t count, size_t total,
                                                 std::span<const uint8_t> body) {
        if (count == 0 || count > 2 || index >= count || total > Capacity) {
            reset();
            return std::nullopt;
        }
        const size_t off = static_cast<size_t>(index) * kHandshakeChunkSize;
        if (off >= total) {
            reset();
            return std::nullopt;
        }
        const size_t len = handshakeSliceLength(index, total);
        if (body.size() != len) {
            reset();
            return std::nullopt;
        }
        if (index == 0 && (mask & 1u))
            mask = 0;
        std::memcpy(buf.data() + off, body.data(), len);
        mask = static_cast<uint8_t>(mask | (1u << index));
        if (mask != (1u << count) - 1u)
            return std::nullopt;
        reset();
        return std::span<const uint8_t>{buf.data(), total};
    }
};

// Number of slices a message body needs.
inline uint8_t handshakePartCount(size_t bodySize) {
    return static_cast<uint8_t>((bodySize + kHandshakeChunkSize - 1) / kHandshakeChunkSize);
}

// The whole body size implied by a message's slice count. Both handshake
// messages use exactly two shapes, one slice or two.
inline size_t helloBodySizeForCount(uint8_t count) {
    return count == 1 ? kHelloMetaSize : kHelloFullSize;
}
inline size_t keyReplyBodySizeForCount(uint8_t count) {
    return count == 1 ? kKeyReplyBodySize : kKeyReplySignedBodySize;
}

// Reassembles the two handshake messages. The buffer must cover the larger
// shape: the signed KeyReply, not the keyed Hello (v5's reply carries the host
// identity key on top of the ciphertext).
inline constexpr size_t kHandshakeAssemblyCapacity =
    kHelloFullSize > kKeyReplySignedBodySize ? kHelloFullSize : kKeyReplySignedBodySize;
static_assert(kHandshakeAssemblyCapacity <= 2 * kHandshakeChunkSize);
using HandshakeAssembly = SliceAssembly<kHandshakeAssemblyCapacity>;

// Shape of a reply is decided by its slice count: one slice is the unsigned
// body, two are the signed one.
inline size_t keyReplyBodySize(const KeyReply& m) {
    return m.hasSignature ? kKeyReplySignedBodySize : kKeyReplyBodySize;
}

inline size_t writeKeyReplyBody(uint8_t* out, const KeyReply& m) {
    ByteWriter w({out, keyReplyBodySize(m)});
    w.putBytes(m.ciphertext);
    w.putBytes(m.clientKeyHash);
    w.putBytes(m.identityKey);
    w.put(m.version);
    if (m.hasSignature)
        w.putBytes(m.signature);
    return w.ok() ? w.size() : 0;
}

inline std::optional<KeyReply> parseKeyReplyBody(std::span<const uint8_t> body) {
    KeyReply m;
    const bool signedForm = body.size() == kKeyReplySignedBodySize;
    if (!signedForm && body.size() != kKeyReplyBodySize)
        return std::nullopt;
    ByteReader r(body);
    const auto rest = r.rest();
    std::memcpy(m.ciphertext.data(), rest.data(), kHandshakeCiphertextSize);
    std::memcpy(m.clientKeyHash.data(), rest.data() + kHandshakeCiphertextSize, kHandshakeKeyHashSize);
    std::memcpy(m.identityKey.data(), rest.data() + kHandshakeCiphertextSize + kHandshakeKeyHashSize,
                kIdentityPublicKeySize);
    r.take(kHandshakeCiphertextSize + kHandshakeKeyHashSize + kIdentityPublicKeySize);
    m.version = r.get<uint8_t>();
    if (signedForm) {
        std::memcpy(m.signature.data(), r.rest().data(), kHandshakeSignatureSize);
        r.take(kHandshakeSignatureSize);
        m.hasSignature = true;
    }
    if (!r.ok() || !r.rest().empty())
        return std::nullopt;
    return m;
}

inline void write(ByteWriter& w, const LegacyKeyReply& m) {
    w.put(static_cast<uint8_t>(ControlType::KeyReply));
    w.putBytes(m.serverKey);
    w.putBytes(m.clientKey);
    w.put(m.version);
}

inline LegacyKeyReply readLegacyKeyReply(ByteReader& r) {
    LegacyKeyReply m;
    if (r.rest().size() < 2 * kLegacyHandshakeKeySize + 1) {
        r.fail();
        return {};
    }
    const auto rest = r.rest();
    std::memcpy(m.serverKey.data(), rest.data(), kLegacyHandshakeKeySize);
    std::memcpy(m.clientKey.data(), rest.data() + kLegacyHandshakeKeySize, kLegacyHandshakeKeySize);
    r.take(2 * kLegacyHandshakeKeySize);
    m.version = r.get<uint8_t>();
    return m;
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
    w.put(m.seq);
    w.put(m.txRecords);
    w.put(m.rxRecords);
}

inline void write(ByteWriter& w, const Pong& m) {
    w.put(static_cast<uint8_t>(ControlType::Pong));
    w.put(m.clientTsUs);
    w.put(m.hostTsUs);
    w.put(m.seq);
    w.put(m.hostTxRecords);
    w.put(m.hostRxRecords);
}

inline Ping readPing(ByteReader& r) {
    Ping m;
    m.clientTsUs = r.get<uint64_t>();
    m.seq = r.get<uint32_t>();
    m.txRecords = r.get<uint32_t>();
    m.rxRecords = r.get<uint32_t>();
    return m;
}

inline Pong readPong(ByteReader& r) {
    Pong m;
    m.clientTsUs = r.get<uint64_t>();
    m.hostTsUs = r.get<uint64_t>();
    m.seq = r.get<uint32_t>();
    m.hostTxRecords = r.get<uint32_t>();
    m.hostRxRecords = r.get<uint32_t>();
    return m;
}

inline void write(ByteWriter& w, const SwitchPathMsg& m) {
    w.put(static_cast<uint8_t>(ControlType::SwitchPath));
    w.put(m.nonce);
}

inline SwitchPathMsg readSwitchPath(ByteReader& r) {
    SwitchPathMsg m;
    m.nonce = r.get<uint64_t>();
    return m;
}

inline void write(ByteWriter& w, const SwitchAckMsg& m) {
    w.put(static_cast<uint8_t>(ControlType::SwitchAck));
    w.put(m.nonce);
    w.put(m.status);
}

inline SwitchAckMsg readSwitchAck(ByteReader& r) {
    SwitchAckMsg m;
    m.nonce = r.get<uint64_t>();
    m.status = r.get<uint8_t>();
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

inline void write(ByteWriter& w, const Nack& m) {
    w.put(static_cast<uint8_t>(ControlType::Nack));
    w.put(m.frameId);
    w.put(m.fragCount);
    w.putBytes(m.bitmap);
}

// The returned bitmap span refers into the reader's buffer. Malformed lengths
// fail the reader like every other fixed-record parser instead of yielding an
// empty Nack that the caller silently ignores.
inline Nack readNack(ByteReader& r) {
    Nack m;
    m.frameId = r.get<uint32_t>();
    m.fragCount = r.get<uint16_t>();
    const size_t bytes = (static_cast<size_t>(m.fragCount) + 7) / 8;
    const auto rest = r.rest();
    if (bytes == 0 || bytes > kMaxNackBitmapBytes || rest.size() != bytes) {
        r.fail();
        return {};
    }
    m.bitmap = rest.first(bytes);
    return m;
}

inline void write(ByteWriter& w, const PointerMoveMsg& m) {
    w.put(static_cast<uint8_t>(ControlType::PointerMove));
    w.put(m.auth.senderAllowRev);
    w.put(m.auth.receiverAllowRev);
    w.put(m.pointerSeq);
    w.put(m.x);
    w.put(m.y);
    w.put(m.afterOp);
}

// Exact length enforced: kPointerMoveBodySize + 1 after the type byte.
inline PointerMoveMsg readPointerMove(ByteReader& r) {
    PointerMoveMsg m;
    if (r.rest().size() != kPointerMoveBodySize) {
        r.fail();
        return m;
    }
    m.auth.senderAllowRev = r.get<uint64_t>();
    m.auth.receiverAllowRev = r.get<uint64_t>();
    m.pointerSeq = r.get<uint64_t>();
    m.x = r.get<uint16_t>();
    m.y = r.get<uint16_t>();
    m.afterOp = r.get<uint64_t>();
    return m;
}

inline void write(ByteWriter& w, const ProbeRequestMsg& m) {
    w.put(static_cast<uint8_t>(ControlType::ProbeRequest));
    w.put(m.id);
}
inline ProbeRequestMsg readProbeRequest(ByteReader& r) {
    return {r.get<uint64_t>()};
}

inline void write(ByteWriter& w, const ProbeSentMsg& m) {
    w.put(static_cast<uint8_t>(ControlType::ProbeSent));
    w.put(m.id);
}
inline ProbeSentMsg readProbeSent(ByteReader& r) {
    return {r.get<uint64_t>()};
}

inline void write(ByteWriter& w, const ProbeAckMsg& m) {
    w.put(static_cast<uint8_t>(ControlType::ProbeAck));
    w.put(m.id);
}
inline ProbeAckMsg readProbeAck(ByteReader& r) {
    return {r.get<uint64_t>()};
}

// Full-load probe answer: id plus opaque padding so the encrypted datagram
// is exactly kMaxDatagram. Padding bytes are unspecified; readers must not
// inspect them.
inline size_t writeProbeData(std::span<uint8_t> out, uint64_t id) {
    if (out.size() < 1 + 8 + kProbePadding)
        return 0;
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ControlType::ProbeData));
    w.put(id);
    const size_t header = w.size();
    std::memset(out.data() + header, 0, kProbePadding);
    return header + kProbePadding;
}

inline uint64_t readProbeData(ByteReader& r) {
    if (r.rest().size() != 8 + kProbePadding) {
        r.fail();
        return 0;
    }
    return r.get<uint64_t>();
}

// ---------------------------------------------------------------------------
// Reliable-layer message builders (tag + body, ready for ReliableTx::queue)
// ---------------------------------------------------------------------------

inline void write(ByteWriter& w, const AllowAuth& a) {
    w.put(a.senderAllowRev);
    w.put(a.receiverAllowRev);
}

inline bool read(ByteReader& r, AllowAuth& a) {
    a.senderAllowRev = r.get<uint64_t>();
    a.receiverAllowRev = r.get<uint64_t>();
    return r.ok();
}

inline size_t buildSessionOpen(std::span<uint8_t> out, uint32_t caps, uint32_t allow, uint64_t nonce) {
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ReliableApp::SessionOpen));
    w.put(caps);
    w.put(allow);
    w.put(nonce);
    return w.ok() ? w.size() : 0;
}

inline size_t buildAllowUpdate(std::span<uint8_t> out, uint64_t revision, uint32_t allow) {
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ReliableApp::AllowUpdate));
    w.put(revision);
    w.put(allow);
    return w.ok() ? w.size() : 0;
}

inline bool parseAllowUpdate(std::span<const uint8_t> msg, AllowUpdateMsg& out) {
    if (msg.size() != 1 + kAllowUpdateBodySize)
        return false;
    ByteReader r(msg.subspan(1));
    out.revision = r.get<uint64_t>();
    out.allow = r.get<uint32_t>();
    return r.ok();
}

inline bool parseSessionOpen(std::span<const uint8_t> msg, SessionOpenMsg& out) {
    if (msg.size() != 1 + kSessionOpenBodySize)
        return false;
    ByteReader r(msg.subspan(1));
    out.caps = r.get<uint32_t>();
    out.allow = r.get<uint32_t>();
    out.nonce = r.get<uint64_t>();
    return r.ok() && out.nonce != 0;
}

inline size_t buildSessionConfig(std::span<uint8_t> out, const SessionConfigMsg& m) {
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ReliableApp::SessionConfig));
    w.put(m.revision);
    w.put(m.bitrateCapMbps);
    w.put(m.fpsCap);
    w.put(m.codec);
    w.put(m.chroma);
    return w.ok() ? w.size() : 0;
}

inline bool parseSessionConfig(std::span<const uint8_t> msg, SessionConfigMsg& out) {
    if (msg.size() != 1 + kSessionConfigBodySize)
        return false;
    ByteReader r(msg.subspan(1));
    out.revision = r.get<uint64_t>();
    out.bitrateCapMbps = r.get<uint32_t>();
    out.fpsCap = r.get<uint16_t>();
    out.codec = r.get<uint8_t>();
    out.chroma = r.get<uint8_t>();
    return r.ok();
}

inline size_t buildMediaInfo(std::span<uint8_t> out, const MediaInfoMsg& m) {
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ReliableApp::MediaInfo));
    w.put(m.codecCaps);
    w.put(m.chromaCaps);
    w.put(m.maxFps);
    w.put(m.maxBitrateMbps);
    return w.ok() ? w.size() : 0;
}

inline bool parseMediaInfo(std::span<const uint8_t> msg, MediaInfoMsg& out) {
    if (msg.size() != 1 + kMediaInfoBodySize)
        return false;
    ByteReader r(msg.subspan(1));
    out.codecCaps = r.get<uint8_t>();
    out.chromaCaps = r.get<uint8_t>();
    out.maxFps = r.get<uint16_t>();
    out.maxBitrateMbps = r.get<uint16_t>();
    return r.ok();
}

inline void buildInputOpHeader(ByteWriter& w, const AllowAuth& auth, uint64_t seq, InputOpKind kind) {
    w.put(static_cast<uint8_t>(ReliableApp::InputOp));
    write(w, auth);
    w.put(seq);
    w.put(static_cast<uint8_t>(kind));
}

inline size_t buildInputOpKey(std::span<uint8_t> out, const AllowAuth& auth, uint64_t seq, uint16_t page,
                              uint16_t usage, uint8_t down) {
    ByteWriter w(out);
    buildInputOpHeader(w, auth, seq, InputOpKind::Key);
    w.put(page);
    w.put(usage);
    w.put(down);
    return w.ok() ? w.size() : 0;
}

inline size_t buildInputOpCommitText(std::span<uint8_t> out, const AllowAuth& auth, uint64_t seq,
                                     std::span<const uint8_t> utf8) {
    ByteWriter w(out);
    buildInputOpHeader(w, auth, seq, InputOpKind::CommitText);
    w.putBytes(utf8);
    return w.ok() ? w.size() : 0;
}

inline size_t buildInputOpEdit(std::span<uint8_t> out, const AllowAuth& auth, uint64_t seq, uint8_t action) {
    ByteWriter w(out);
    buildInputOpHeader(w, auth, seq, InputOpKind::Edit);
    w.put(action);
    return w.ok() ? w.size() : 0;
}

inline size_t buildInputOpButton(std::span<uint8_t> out, const AllowAuth& auth, uint64_t seq, uint8_t button,
                                 uint8_t down, uint16_t x, uint16_t y, uint64_t pointerSeq) {
    ByteWriter w(out);
    buildInputOpHeader(w, auth, seq, InputOpKind::Button);
    w.put(button);
    w.put(down);
    w.put(x);
    w.put(y);
    w.put(pointerSeq);
    return w.ok() ? w.size() : 0;
}

inline size_t buildInputOpWheel(std::span<uint8_t> out, const AllowAuth& auth, uint64_t seq, int16_t dx, int16_t dy,
                                uint16_t x, uint16_t y, uint64_t pointerSeq) {
    ByteWriter w(out);
    buildInputOpHeader(w, auth, seq, InputOpKind::Wheel);
    w.put(dx);
    w.put(dy);
    w.put(x);
    w.put(y);
    w.put(pointerSeq);
    return w.ok() ? w.size() : 0;
}

inline size_t buildInputOpReleaseAll(std::span<uint8_t> out, const AllowAuth& auth, uint64_t seq) {
    ByteWriter w(out);
    buildInputOpHeader(w, auth, seq, InputOpKind::ReleaseAll);
    return w.ok() ? w.size() : 0;
}

inline size_t buildInputOpPaste(std::span<uint8_t> out, const AllowAuth& auth, uint64_t seq, uint64_t clock) {
    ByteWriter w(out);
    buildInputOpHeader(w, auth, seq, InputOpKind::Paste);
    w.put(clock);
    return w.ok() ? w.size() : 0;
}

// Parses an InputOp message body after the ReliableApp tag. Validates the
// exact body size per kind (CommitText: 1..kCommitTextMaxBytes).
inline bool parseInputOp(std::span<const uint8_t> msg, InputOpMsg& out) {
    if (msg.size() < 1 + kAllowAuthSize + 8 + 1)
        return false;
    ByteReader r(msg);
    if (static_cast<ReliableApp>(r.get<uint8_t>()) != ReliableApp::InputOp)
        return false;
    if (!read(r, out.auth))
        return false;
    out.seq = r.get<uint64_t>();
    out.kind = static_cast<InputOpKind>(r.get<uint8_t>());
    if (!r.ok())
        return false;
    const size_t body = r.rest().size();
    switch (out.kind) {
    case InputOpKind::Key: {
        if (body != 5)
            return false;
        out.page = r.get<uint16_t>();
        out.usage = r.get<uint16_t>();
        out.down = r.get<uint8_t>();
        return r.ok() && r.rest().empty();
    }
    case InputOpKind::CommitText: {
        if (body < 1 || body > kCommitTextMaxBytes)
            return false;
        out.text = r.rest();
        return true;
    }
    case InputOpKind::Edit: {
        if (body != 1)
            return false;
        out.action = r.get<uint8_t>();
        return r.ok() && out.action >= 1 && out.action <= 3 && r.rest().empty();
    }
    case InputOpKind::Button: {
        if (body != 14)
            return false;
        out.button = r.get<uint8_t>();
        out.down = r.get<uint8_t>();
        out.x = r.get<uint16_t>();
        out.y = r.get<uint16_t>();
        out.pointerSeq = r.get<uint64_t>();
        return r.ok() && out.button <= kInputMouseButtonMax && r.rest().empty();
    }
    case InputOpKind::Wheel: {
        if (body != 16)
            return false;
        out.dx = r.get<int16_t>();
        out.dy = r.get<int16_t>();
        out.x = r.get<uint16_t>();
        out.y = r.get<uint16_t>();
        out.pointerSeq = r.get<uint64_t>();
        return r.ok() && r.rest().empty();
    }
    case InputOpKind::ReleaseAll: return body == 0;
    case InputOpKind::Paste: {
        if (body != 8)
            return false;
        out.clock = r.get<uint64_t>();
        return r.ok() && r.rest().empty();
    }
    }
    return false;
}

inline size_t buildClipUpdate(std::span<uint8_t> out, const AllowAuth& auth, uint64_t clock, ClipMode mode,
                              std::span<const uint8_t> text) {
    if (mode == ClipMode::Text && text.size() > kClipTextMaxBytes)
        return 0;
    if (mode == ClipMode::Clear && !text.empty())
        return 0;
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ReliableApp::ClipUpdate));
    write(w, auth);
    w.put(clock);
    w.put(static_cast<uint8_t>(mode));
    w.putBytes(text);
    return w.ok() ? w.size() : 0;
}

inline bool parseClipUpdate(std::span<const uint8_t> msg, ClipUpdateMsg& out) {
    if (msg.size() < 1 + kAllowAuthSize + 8 + 1)
        return false;
    ByteReader r(msg);
    if (static_cast<ReliableApp>(r.get<uint8_t>()) != ReliableApp::ClipUpdate)
        return false;
    if (!read(r, out.auth))
        return false;
    out.clock = r.get<uint64_t>();
    out.mode = r.get<uint8_t>();
    out.data = r.rest();
    if (!r.ok() ||
        (out.mode != static_cast<uint8_t>(ClipMode::Text) && out.mode != static_cast<uint8_t>(ClipMode::Clear)))
        return false;
    if (out.mode == static_cast<uint8_t>(ClipMode::Clear) && !out.data.empty())
        return false;
    return out.data.size() <= kClipTextMaxBytes;
}

inline size_t buildClipResult(std::span<uint8_t> out, uint64_t clock, ClipStatus status) {
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ReliableApp::ClipResult));
    w.put(clock);
    w.put(static_cast<uint8_t>(status));
    return w.ok() ? w.size() : 0;
}

inline bool parseClipResult(std::span<const uint8_t> msg, ClipResultMsg& out) {
    if (msg.size() != 1 + kClipResultBodySize)
        return false;
    ByteReader r(msg.subspan(1));
    out.clock = r.get<uint64_t>();
    out.status = r.get<uint8_t>();
    return r.ok() && r.rest().empty() && out.status <= 3;
}

inline size_t buildPasteResult(std::span<uint8_t> out, uint64_t seq, PasteStatus status) {
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ReliableApp::PasteResult));
    w.put(seq);
    w.put(static_cast<uint8_t>(status));
    return w.ok() ? w.size() : 0;
}

inline bool parsePasteResult(std::span<const uint8_t> msg, PasteResultMsg& out) {
    if (msg.size() != 1 + kPasteResultBodySize)
        return false;
    ByteReader r(msg.subspan(1));
    out.seq = r.get<uint64_t>();
    out.status = r.get<uint8_t>();
    return r.ok() && r.rest().empty() && out.status <= 3;
}

inline size_t buildFileResult(std::span<uint8_t> out, uint32_t fileId, uint32_t part, FileStatus status) {
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ReliableApp::FileResult));
    w.put(fileId);
    w.put(part);
    w.put(static_cast<uint8_t>(status));
    return w.ok() ? w.size() : 0;
}

inline bool parseFileResult(std::span<const uint8_t> msg, FileResultMsg& out) {
    if (msg.size() != 1 + kFileResultBodySize)
        return false;
    ByteReader r(msg.subspan(1));
    out.fileId = r.get<uint32_t>();
    out.part = r.get<uint32_t>();
    out.status = r.get<uint8_t>();
    return r.ok() && r.rest().empty() && out.status <= 2;
}

inline size_t buildFileResume(std::span<uint8_t> out, uint32_t fileId, uint32_t bitmapOffset, bool last,
                              std::span<const uint8_t> bitmap) {
    ByteWriter w(out);
    w.put(static_cast<uint8_t>(ReliableApp::FileResume));
    w.put(fileId);
    w.put(bitmapOffset);
    w.put(static_cast<uint8_t>(last));
    w.putBytes(bitmap);
    return w.ok() ? w.size() : 0;
}

inline bool parseFileResume(std::span<const uint8_t> msg, FileResumeMsg& out) {
    if (msg.size() < 1 + kFileResumeHeaderSize || msg.size() > 1 + kFileResumeHeaderSize + kFileResumeSliceBytes)
        return false;
    ByteReader r(msg.subspan(1));
    out.fileId = r.get<uint32_t>();
    out.bitmapOffset = r.get<uint32_t>();
    const uint8_t last = r.get<uint8_t>();
    out.last = last == 1;
    out.bitmap = r.rest();
    return r.ok() && last <= 1;
}

// ---------------------------------------------------------------------------
// Reliable chunk framing (unchanged from v2)
// ---------------------------------------------------------------------------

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
