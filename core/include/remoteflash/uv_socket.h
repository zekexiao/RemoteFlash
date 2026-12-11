#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#include "remoteflash/endpoint.h"

namespace remoteflash {

// libuv-based UDP transport shared by the host and the client. Owns a thread
// running a libuv loop; every libuv handle is born, used and closed on that
// thread.
//
// Semantics deliberately match the raw-socket design it replaces:
// - Receives are delivered on the loop thread; processing happens inline.
// - Sends are thread-safe: callers from any thread enqueue the datagram and
//   wake the loop, which flushes with try_send. Kernel congestion drops the
//   datagram instead of queueing it - indistinguishable from network loss,
//   which the protocol already recovers from. Latency is never added to
//   carry retransmittable traffic.
// - Housekeeping runs on a repeating loop-timer so migrated logic keeps its
//   original structure: one callback, same order of operations.
//
// Lifetime contract: callers must stop sending before close() - in practice
// the worker threads that produce traffic are joined first, exactly as with
// the raw-socket design.
class UvSocket {
public:
    // `from`/`data` are valid only for the duration of the call.
    using ReceiveCallback = std::function<void(const Endpoint& from, const uint8_t* data, size_t size)>;

    UvSocket() = default;
    ~UvSocket();
    UvSocket(const UvSocket&) = delete;
    UvSocket& operator=(const UvSocket&) = delete;

    // Binds and spawns the loop thread. bindPort 0 picks an ephemeral port.
    bool open(uint16_t bindPort, ReceiveCallback cb, int bufferBytes = 4 * 1024 * 1024);

    // Stops the loop and joins the thread. Idempotent.
    void close();

    // Thread-safe fire-and-forget send. May drop under congestion.
    void send(const Endpoint& to, std::span<const uint8_t> data);

    // Video/bulk datagrams: sent directly on the socket from the calling
    // thread (the kernel serializes concurrent access; libuv only reads), so
    // unlike send() no copy, lock or loop wakeup is paid per datagram. A full
    // kernel buffer fails the non-blocking send, which is the same congestion
    // drop the queued try_send produced. Falls back to the queue if the
    // socket handle is not published yet.
    void sendVideo(const Endpoint& to, std::span<const uint8_t> data);

    // ~640 ms of 50 Mbps video: far beyond what a healthy session keeps
    // queued, yet small enough that a stalled loop cannot grow memory without
    // limit (the old queue had no cap at all).
    inline static constexpr size_t kMaxQueuedVideoBytes = 4 * 1024 * 1024;

    // Repeating callback on the loop thread; replaces the manual poll loop's
    // housekeeping pass. Must be set before open(). intervalMs of 2-5 keeps
    // input flush latency low.
    void setHousekeeping(std::function<void()> cb, uint64_t intervalMs);

    // Run a task on the loop thread (after any queued work). Lets other
    // threads - typically TcpConn callbacks - marshal into the single-
    // threaded session state instead of touching it cross-thread.
    void post(std::function<void()> task);

// internal: libuv trampolines in the .cpp reach these through the LoopState
// back-pointer; application code must not touch them.
public:
    struct QueuedSend {
        Endpoint to;
        std::vector<uint8_t> data;
    };

    ReceiveCallback recvCb_;
    std::function<void()> housekeeping_;
    uint64_t housekeepingMs_ = 2;

    std::thread thread_;
    std::atomic<bool> stopping_{false};
    void* async_ = nullptr;            // uv_async_t*, valid until close() returns
    std::atomic<intptr_t> directFd_{-1};  // raw socket, published by the loop thread for direct video sends

    std::mutex sendMutex_;
    std::deque<QueuedSend> sendQueue_;         // written by any thread, drained by the loop
    std::deque<std::function<void()>> tasks_;   // posted work, drained on the loop
    size_t queuedVideoBytes_ = 0;              // guarded by sendMutex_, video part only
    std::atomic<uint64_t> droppedVideoSends_{0};
};

}  // namespace remoteflash
