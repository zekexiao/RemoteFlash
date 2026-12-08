#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "remoteflash/endpoint.h"

namespace remoteflash {

struct TcpProxy {
    std::string host;
    uint16_t port = 0;
    bool socks5 = false;

    explicit operator bool() const { return !host.empty() && port != 0; }
};

// Outbound TCP record connection for the endpoints (master lookup/registration
// and forwarder sessions). One libuv loop on its own thread, mirroring the
// UvSocket design: every libuv handle is born, used and closed on that thread.
//
// Records go out u16-length-framed (record_framing.h); inbound bytes are
// re-assembled into complete records delivered to the callback on the loop
// thread. A malformed frame closes the connection - framing violations are
// fatal per spec.
//
// Sends are thread-safe: callers enqueue a framed copy and wake the loop.
// The queue is deliberately bounded; sendRecord reports whether the record
// was accepted, refused for backpressure, or dropped because the connection
// is gone, so the session layer can decide degradation (lower media rate,
// terminate) instead of growing an unbounded latency stack. Write buffers are
// owned by the request until its completion callback runs, even after close.
class TcpConn {
public:
    // Backpressure budget: framed bytes waiting for the kernel. ~1 MB is
    // several hundred control/reliable records - far beyond what a healthy
    // session keeps in flight, yet small enough that a stalled reader cannot
    // make us grow without limit.
    inline static constexpr size_t kMaxQueuedBytes = 1024 * 1024;
    inline static constexpr uint64_t kDefaultConnectTimeoutMs = 8000;

    // Record payload (length prefix excluded) is valid only during the call.
    using RecordCallback = std::function<void(const uint8_t* record, size_t n)>;

    TcpConn() = default;
    ~TcpConn();
    TcpConn(const TcpConn&) = delete;
    TcpConn& operator=(const TcpConn&) = delete;

    // Spawns the loop thread and starts connecting. onConnected / onRecord /
    // onClosed all run on the loop thread; onConnected waits for any proxy tunnel.
    // onClosed fires exactly once for any
    // termination (peer close, error, timeout, our close()).
    bool start(const Endpoint& dest, std::function<void()> onConnected, RecordCallback onRecord,
               std::function<void()> onClosed, uint64_t connectTimeoutMs = kDefaultConnectTimeoutMs,
               const TcpProxy& proxy = {}, std::string targetHost = "");

    // Stops the loop and joins the thread. Idempotent; safe from any thread
    // except the loop thread itself.
    void close();

    enum class SendResult : uint8_t { Accepted, Backpressure, Closed };
    // Control records (authorization, reliable chunks, pings) go to a separate
    // priority queue that is always drained before queued video: §2 requires
    // control to overtake video that has not reached the socket yet.
    SendResult sendRecord(std::span<const uint8_t> record, bool priority = false);

    bool connected() const { return connected_.load(); }
    bool closed() const { return closed_.load(); }
    std::string localIp() const;

// internal: libuv trampolines reach the state through handle back-pointers.
public:
    struct QueuedWrite {
        std::vector<uint8_t> framed;
    };

    RecordCallback recordCb_;
    std::function<void()> connectCb_;
    std::function<void()> closeCb_;

    std::thread thread_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> closed_{true};
    // Guards async_ so a concurrent uv_close (loop thread) and uv_async_send
    // (any thread) can never overlap, and start() can publish the handle
    // before returning without racing close().
    std::mutex asyncMutex_;
    // Serializes close(): two threads must never join the same thread.
    std::mutex closeMutex_;
    void* async_ = nullptr;  // uv_async_t*, valid while the loop runs

    // Wakes the loop thread, if it is still accepting wakeups. Thread-safe.
    void wakeLoop();

    mutable std::mutex queueMutex_;
    std::deque<QueuedWrite> writeQueue_;       // video / bulk
    std::deque<QueuedWrite> controlQueue_;     // priority control, drained first
    size_t queuedBytes_ = 0;                   // guarded by queueMutex_
    size_t queuedControlBytes_ = 0;            // guarded by queueMutex_
    std::string localIp_;                      // guarded by queueMutex_
};

}  // namespace remoteflash
