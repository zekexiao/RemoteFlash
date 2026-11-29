#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "remoteflash/reassembler.h"
#include "remoteflash/uv_socket.h"

namespace remoteflash {

enum SessionFail : int {
    kSessionFailNone = 0,
    kSessionFailHostKeyChanged = 1,
    kSessionFailVersionMismatch = 2,
    kSessionFailBadSignature = 3,
    kSessionFailSocket = 4,
    kSessionFailAuth = 5
};

// Counters are summed by the worker threads and drained by the UI once a second.
struct ClientStats {
    std::atomic<uint64_t> framesDecoded{0};
    std::atomic<uint64_t> framesRendered{0};
    std::atomic<uint64_t> bytes{0};
    std::atomic<uint64_t> decodeTimeUs{0};      // sum, packet in -> picture out
    std::atomic<uint64_t> decodedLatencyUs{0};  // sum, capture -> decoded
    std::atomic<uint64_t> currentDecodedLatencyUs{0};  // smoothed, capture -> decoded
    std::atomic<uint64_t> renderLatencyUs{0};   // sum, capture -> handed to the renderer
    std::atomic<uint64_t> nacksSent{0};
    std::atomic<uint64_t> packetsLost{0};       // total, from gaps in the packet sequence
    std::atomic<uint64_t> lossEvents{0};        // total, frames given up on
    std::atomic<uint64_t> backlogDrops{0};      // total
    std::atomic<int64_t> rttUs{-1};
    std::atomic<uint32_t> cursorX{0};
    std::atomic<uint32_t> cursorY{0};
    std::atomic<bool> cursorVisible{false};
    std::atomic<uint32_t> cursorShape{0};
    std::atomic<int> videoWidth{0};
    std::atomic<int> videoHeight{0};
    std::atomic<int> failReason{0};  // SessionFail: why the session is not up; cleared by valid traffic
};

// Platform-neutral remote session: receives the encrypted video stream,
// reassembles compressed frames and handles input/clipboard/file traffic in
// the other direction. Decoding is NOT part of this class - it is inherently
// platform-specific (D3D11VA on Windows, MediaCodec on Android), so the
// platform layer runs its own decode loop consuming compressed frames through
// popCompressedFrame() and publishing them however the platform renders.
//
// Network I/O runs on libuv's loop thread; this class spawns no threads of
// its own beyond the parked netLoop frame.
class StreamClient {
public:
    StreamClient() = default;
    ~StreamClient() { stop(); }

    // `relay` is an optional "host[:port]" discovery server (remoteflash_master): in id mode
    // the client looks the id up at the relay and keeps talking through it. Traffic stays
    // end-to-end encrypted either way; the relay only forwards opaque datagrams.
    // `forceRelay` requires `relay` and disables the direct path entirely: no direct
    // handshake attempt, no hole punching, no endpoint upgrade.
    bool start(const std::string& host, uint16_t port, std::string password,
               const std::string& relay = "", const std::string& id = "", bool forceRelay = false);
    void stop();

    // Directory for per-device state (known_hosts today). Call before start;
    // empty falls back to the platform default (%APPDATA% on Windows).
    void setStateDir(std::string dir);

    // Platform decode-loop interface. popCompressedFrame blocks up to
    // timeoutMs for the next reassembled compressed frame; returns false on
    // timeout or shutdown. requestKeyFrame drops everything queued and asks
    // the host for a key frame - call it whenever the platform decoder loses
    // its reference chain (init, reset, decode error).
    bool popCompressedFrame(CompleteFrame& out, int timeoutMs);
    void requestKeyFrame() { decoderNeedsKey_ = true; }

    // Queues one input event for the host; thread-safe. Mouse positions are
    // normalized to 0..1 over the video area, wheel in angles, scan is the
    // host-platform scan code.
    void postMouseMove(float x, float y);
    void postMouseButton(int button, bool down, float x, float y);
    void postWheel(int deltaY);
    void postKey(int scan, bool down);

// Types text as unicode keystrokes on the host. Unlike scan-code keys this
// carries actual characters, so it works for every language and IME output.
// Delivered reliably; coalescing is the caller's job.
void postText(const std::string& utf8);

    // Clipboard sync, thread-safe. postClipboardText queues local clipboard
    // text for reliable delivery to the host; fetchClipboardText drains a
    // text the host sent us (empty optional = nothing new).
    void postClipboardText(std::string text);
    std::optional<std::string> fetchClipboardText();

    // File transfer, thread-safe. sendFile queues a local file for upload;
    // files are sent one at a time in queue order. The UI polls progress
    // through the atomics below plus currentFileName().
    void sendFile(std::string path);
    std::string currentFileName();

    // Client-driven session configuration. Thread-safe; the net thread sends
    // it reliably after the encrypted session comes up and again whenever it
    // changes. The host clamps its adaptive ceilings to these values.
    void setSessionConfig(uint32_t bitrateCapMbps, int fpsCap, bool clipboardSync);

    // Decode capabilities advertised to the host in every hello (kCodecCap*
    // bitmask). Static per device; call once before connecting. Zero means
    // unknown - the host falls back to its own codec preference.
    void setCodecCaps(uint8_t caps);
    std::atomic<uint64_t> fileBytesDone{0};
    std::atomic<uint64_t> fileBytesTotal{0};
    std::atomic<uint32_t> fileQueueCount{0};  // files waiting behind the active one

    // Converts a host timestamp to the local clock.
    uint64_t toLocalUs(uint64_t hostTsUs) const {
        return static_cast<uint64_t>(static_cast<int64_t>(hostTsUs) - clockOffsetUs_.load());
    }

    ClientStats stats;

private:
    // netLoop sets up the socket callbacks on its own thread, then parks:
    // the frame keeps the session state alive while libuv's loop thread runs
    // the actual networking (same pattern as the host).
    void netLoop();

    // More than this many frames waiting for the decoder means we are falling
    // behind: drop them all and resync on a key frame instead of adding delay.
    static constexpr size_t kMaxBacklog = 3;

    UvSocket sock_;
    Endpoint host_;
    std::string hostName_;
    uint16_t hostPort_ = 0;
    std::string relaySpec_;
    Endpoint relayEp_;  // remoteflash_master: control channel (lookup/pairing)
    bool relayEnabled_ = false;
    bool forceRelay_ = false;
    bool idMode_ = false;
    std::string deviceId_;
    std::string password_;
    std::string stateDir_;
    std::thread net_;
    std::atomic<bool> run_{false};

    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<CompleteFrame> queue_;

    std::atomic<bool> decoderNeedsKey_{false};
    struct PendingInput {
        InputEvent ev;
        int sends = 0;
    };
    std::mutex clipMutex_;
    std::deque<std::string> clipOut_;       // written by the UI thread
    std::deque<std::string> textOut_;       // unicode keystroke batches, same lifecycle
    std::optional<std::string> clipIn_;     // written by the net thread

    std::mutex cfgMutex_;
    uint32_t cfgBitrateMbps_ = 0;
    int cfgFps_ = 0;
    bool cfgClipboard_ = true;
    uint64_t cfgGeneration_ = 0;  // bumped on every change; net thread re-sends

    std::atomic<uint8_t> codecCaps_{0};  // kCodecCap* bitmask, written once at startup

    std::mutex fileMutex_;
    std::deque<std::string> fileQueue_;   // paths written by the UI thread
    std::string fileActiveName_;          // written by the net thread

    std::mutex inputMutex_;
    std::deque<InputEvent> inputIn_;  // written by the UI thread
    std::deque<PendingInput> inputPending_;  // net thread only
    uint32_t nextInputId_ = 1;

    std::atomic<int64_t> clockOffsetUs_{0};  // host clock - local clock
};

}  // namespace remoteflash
