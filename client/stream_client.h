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

#include "remoteflash/mailbox.h"
#include "remoteflash/reassembler.h"
#include "remoteflash/uv_socket.h"
#include "video_decoder.h"

namespace remoteflash {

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
};

// Receives the video stream and decodes it. Network I/O and decoding run on
// their own threads; the renderer picks up the newest picture from `frames`.
class StreamClient {
public:
    StreamClient() = default;
    ~StreamClient() { stop(); }

    // `onFrame` is called from the decode thread whenever a new picture is ready.
    // `relay` is an optional "host[:port]" discovery server (remoteflash_master): if the direct path
    // does not authenticate within a few seconds the client looks the id up at
    // the relay and keeps talking through it instead. Traffic stays end-to-end
    // encrypted either way; the relay only forwards opaque datagrams.
    // `forceRelay` requires `relay` and disables the direct path entirely: no direct
    // handshake attempt, no hole punching, no endpoint upgrade.
    bool start(const std::string& host, uint16_t port, std::string password, std::function<void()> onFrame,
               const std::string& relay = "", const std::string& id = "", bool forceRelay = false);
    void stop();

    // Queues one input event for the host; thread-safe. Mouse positions are
    // normalized to 0..1 over the video area, wheel in angles, scan is the
    // Windows scan code.
    void postMouseMove(float x, float y);
    void postMouseButton(int button, bool down, float x, float y);
    void postWheel(int deltaY);
    void postKey(int scan, bool down);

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
    std::atomic<uint64_t> fileBytesDone{0};
    std::atomic<uint64_t> fileBytesTotal{0};
    std::atomic<uint32_t> fileQueueCount{0};  // files waiting behind the active one

    // Called from the render thread once its ID3D11Device exists; decoding
    // starts after that. The device must have multithread protection enabled.
    void setDevice(void* d3d11Device);

    // Converts a host timestamp to the local clock.
    uint64_t toLocalUs(uint64_t hostTsUs) const {
        return static_cast<uint64_t>(static_cast<int64_t>(hostTsUs) - clockOffsetUs_.load());
    }

    Mailbox<std::shared_ptr<DecodedFrame>> frames;
    ClientStats stats;

private:
    // netLoop sets up the socket callbacks on its own thread, then parks:
    // the frame keeps the session state alive while libuv's loop thread runs
    // the actual networking (same pattern as the host).
    void netLoop();
    void decodeLoop();

    // More than this many frames waiting for the decoder means we are falling
    // behind: drop them all and resync on a key frame instead of adding delay.
    static constexpr size_t kMaxBacklog = 3;

    UvSocket sock_;
    Endpoint host_;
    Endpoint relayEp_;  // remoteflash_master: control channel (lookup/pairing)
    bool relayEnabled_ = false;
    bool forceRelay_ = false;
    bool idMode_ = false;
    std::string deviceId_;
    std::string password_;
    std::function<void()> onFrame_;
    std::thread net_;
    std::thread dec_;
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
    std::optional<std::string> clipIn_;     // written by the net thread

    std::mutex cfgMutex_;
    uint32_t cfgBitrateMbps_ = 0;
    int cfgFps_ = 0;
    bool cfgClipboard_ = true;
    uint64_t cfgGeneration_ = 0;  // bumped on every change; net thread re-sends

    std::mutex fileMutex_;
    std::deque<std::string> fileQueue_;   // paths written by the UI thread
    std::string fileActiveName_;          // written by the net thread

    std::mutex inputMutex_;
    std::deque<InputEvent> inputIn_;  // written by the UI thread
    std::deque<PendingInput> inputPending_;  // net thread only
    uint32_t nextInputId_ = 1;

    std::atomic<void*> device_{nullptr};
    std::atomic<int64_t> clockOffsetUs_{0};  // host clock - local clock
};

}  // namespace remoteflash
