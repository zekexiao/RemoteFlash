#include "remoteflash/uv_tcp.h"

#include <uv.h>

#include <future>

#include "remoteflash/log.h"
#include "remoteflash/record_framing.h"

namespace remoteflash {

namespace {

struct WriteReq {
    uv_write_t req;
    std::vector<uint8_t> framed;  // owned until the completion callback runs
    bool priority = false;
};

struct LoopState {
    TcpConn* self = nullptr;
    uv_tcp_t* tcp = nullptr;
    uv_async_t* async = nullptr;
    uv_timer_t* timer = nullptr;
    RecordFrameDecoder decoder;
    uv_connect_t connect;
    bool closing = false;
    int closesRemaining = 0;
};

sockaddr_in toSockaddr(const Endpoint& e) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = e.ip;
    a.sin_port = htons(e.port);
    return a;
}

void beginClose(LoopState* st);

void onAlloc(uv_handle_t*, size_t, uv_buf_t* buf) {
    static thread_local std::vector<uint8_t> storage(64 * 1024);
    buf->base = reinterpret_cast<char*>(storage.data());
    buf->len = static_cast<unsigned>(storage.size());
}

void onWriteDone(uv_write_t* req, int status) {
    auto* wr = reinterpret_cast<WriteReq*>(req);
    auto* st = static_cast<LoopState*>(req->data);
    {
        std::lock_guard lk(st->self->queueMutex_);
        st->self->queuedBytes_ -= wr->framed.size();
        if (wr->priority)
            st->self->queuedControlBytes_ -= wr->framed.size();
    }
    delete wr;
    if (status != 0) {
        remoteflash::log::warn("tcp: write failed: %s\n", uv_strerror(status));
        beginClose(st);
        return;
    }
    if (!st->closing) {
        // drain what accumulated while the kernel was busy
        uv_async_send(st->async);
    }
}

void flushWrites(LoopState* st) {
    while (!st->closing) {
        std::unique_ptr<WriteReq> wr;
        {
            std::lock_guard lk(st->self->queueMutex_);
            if (st->self->controlQueue_.empty() && st->self->writeQueue_.empty())
                return;
            wr = std::make_unique<WriteReq>();
            if (!st->self->controlQueue_.empty()) {
                wr->framed = std::move(st->self->controlQueue_.front().framed);
                st->self->controlQueue_.pop_front();
                wr->priority = true;
            } else {
                wr->framed = std::move(st->self->writeQueue_.front().framed);
                st->self->writeQueue_.pop_front();
            }
        }
        wr->req.data = st;
        uv_buf_t b = uv_buf_init(reinterpret_cast<char*>(wr->framed.data()), static_cast<unsigned>(wr->framed.size()));
        const int rc = uv_write(&wr->req, reinterpret_cast<uv_stream_t*>(st->tcp), &b, 1, onWriteDone);
        if (rc != 0) {
            std::lock_guard lk(st->self->queueMutex_);
            st->self->queuedBytes_ -= wr->framed.size();
            if (wr->priority)
                st->self->queuedControlBytes_ -= wr->framed.size();
            beginClose(st);
            return;
        }
        wr.release();  // owned by the completion callback now
    }
}

void onRead(uv_stream_t* tcp, ssize_t nread, const uv_buf_t* buf) {
    auto* st = static_cast<LoopState*>(tcp->data);
    if (nread < 0) {
        remoteflash::log::info("tcp: read side closed: %s\n", uv_strerror(static_cast<int>(nread)));
        beginClose(st);
        return;
    }
    if (nread == 0)
        return;
    const auto* data = reinterpret_cast<const uint8_t*>(buf->base);
    bool ok = st->decoder.feed(data, static_cast<size_t>(nread), [&](const uint8_t* rec, size_t n) {
        if (st->self->recordCb_)
            st->self->recordCb_(rec, n);
    });
    if (!ok) {
        // Framing violation is fatal for the connection (§2).
        beginClose(st);
        return;
    }
    if (st->closing)
        beginClose(st);  // record callback asked us to stop
}

void onConnect(uv_connect_t* req, int status) {
    auto* st = static_cast<LoopState*>(req->data);
    if (status != 0 || st->closing) {
        remoteflash::log::warn("tcp: connect failed: %s\n", uv_strerror(status));
        beginClose(st);
        return;
    }
    uv_timer_stop(st->timer);
    st->self->connected_.store(true);
    if (st->self->connectCb_)
        st->self->connectCb_();
    uv_read_start(reinterpret_cast<uv_stream_t*>(st->tcp), onAlloc, onRead);
}

void onConnectTimeout(uv_timer_t* timer) {
    auto* st = static_cast<LoopState*>(timer->data);
    if (!st->self->connected_.load()) {
        remoteflash::log::warn("tcp: connect timed out\n");
        beginClose(st);
    }
}

void onAsync(uv_async_t* async) {
    auto* st = static_cast<LoopState*>(async->data);
    if (st->self->stopping_.load()) {
        beginClose(st);
        return;
    }
    flushWrites(st);
}

void onHandleClosed(uv_handle_t* handle) {
    auto* st = static_cast<LoopState*>(handle->data);
    if (--st->closesRemaining == 0 && st->self->closeCb_)
        st->self->closeCb_();
}

void beginClose(LoopState* st) {
    if (st->closing)
        return;
    st->closing = true;
    st->self->connected_.store(false);
    {
        // Stop accepting new wakeups before the handle is closed. Every other
        // thread takes the same lock around its uv_async_send, so no send can
        // start once async_ is cleared.
        std::lock_guard lk(st->self->asyncMutex_);
        st->self->async_ = nullptr;
    }
    uv_read_stop(reinterpret_cast<uv_stream_t*>(st->tcp));
    uv_timer_stop(st->timer);
    st->closesRemaining = 3;
    uv_close(reinterpret_cast<uv_handle_t*>(st->tcp), onHandleClosed);
    uv_close(reinterpret_cast<uv_handle_t*>(st->async), onHandleClosed);
    uv_close(reinterpret_cast<uv_handle_t*>(st->timer), onHandleClosed);
}

}  // namespace

TcpConn::~TcpConn() {
    close();
}

bool TcpConn::start(const Endpoint& dest, std::function<void()> onConnected, RecordCallback onRecord,
                    std::function<void()> onClosed, uint64_t connectTimeoutMs) {
    if (thread_.joinable())
        return false;
    connectCb_ = std::move(onConnected);
    recordCb_ = std::move(onRecord);
    closeCb_ = std::move(onClosed);
    stopping_.store(false);
    closed_.store(false);

    std::promise<bool> started;
    auto startedFuture = started.get_future();
    thread_ = std::thread([this, dest, connectTimeoutMs, &started] {
        uv_loop_t loop;
        uv_loop_init(&loop);

        uv_tcp_t tcp;
        uv_async_t async;
        uv_timer_t timer;
        uv_tcp_init(&loop, &tcp);
        uv_async_init(&loop, &async, onAsync);
        uv_timer_init(&loop, &timer);

        LoopState st;
        st.self = this;
        st.tcp = &tcp;
        st.async = &async;
        st.timer = &timer;
        tcp.data = &st;
        async.data = &st;
        timer.data = &st;
        st.connect.data = &st;

        sockaddr_in addr = toSockaddr(dest);
        const int rc = uv_tcp_connect(&st.connect, &tcp, reinterpret_cast<const sockaddr*>(&addr), onConnect);
        if (rc == 0) {
            uv_timer_start(&timer, onConnectTimeout, connectTimeoutMs, 0);
            // Publish the wakeup handle *before* start() can return. If close()
            // ran first it would see async_ == nullptr, skip the wakeup and
            // then block in join() for as long as the peer keeps the
            // connection open (uv_run never returns while the socket is live).
            std::lock_guard lk(asyncMutex_);
            async_ = &async;
        }
        started.set_value(rc == 0);
        if (rc == 0) {
            uv_run(&loop, UV_RUN_DEFAULT);
        } else {
            uv_close(reinterpret_cast<uv_handle_t*>(&tcp), nullptr);
            uv_close(reinterpret_cast<uv_handle_t*>(&async), nullptr);
            uv_close(reinterpret_cast<uv_handle_t*>(&timer), nullptr);
            uv_run(&loop, UV_RUN_DEFAULT);
        }
        uv_loop_close(&loop);
    });

    if (!startedFuture.get()) {
        thread_.join();
        closed_.store(true);
        return false;
    }
    return true;
}

void TcpConn::wakeLoop() {
    std::lock_guard lk(asyncMutex_);
    if (async_)
        uv_async_send(static_cast<uv_async_t*>(async_));
}

void TcpConn::close() {
    std::lock_guard closeLock(closeMutex_);
    if (!thread_.joinable())
        return;
    stopping_.store(true);
    wakeLoop();
    thread_.join();
    {
        std::lock_guard lk(asyncMutex_);
        async_ = nullptr;
    }
    closed_.store(true);
    {
        std::lock_guard lk(queueMutex_);
        writeQueue_.clear();
        controlQueue_.clear();
        queuedBytes_ = 0;
        queuedControlBytes_ = 0;
    }
}

TcpConn::SendResult TcpConn::sendRecord(std::span<const uint8_t> record, bool priority) {
    if (closed_.load() || stopping_.load())
        return SendResult::Closed;
    if (record.empty() || record.size() > kMaxRecordSize)
        return SendResult::Backpressure;  // caller bug or oversized: refuse, never fragment
    {
        std::lock_guard lk(queueMutex_);
        const size_t framedSize = record.size() + kRecordLenSize;
        // Video and control have independent budgets. A full video queue can
        // therefore never reject a reliable ack or authorization record, and
        // the priority queue cannot starve video accounting forever.
        const size_t bulkBytes = queuedBytes_ - queuedControlBytes_;
        if (priority) {
            if (queuedControlBytes_ + framedSize > kMaxQueuedBytes)
                return SendResult::Backpressure;
        } else if (bulkBytes + framedSize > kMaxQueuedBytes) {
            return SendResult::Backpressure;
        }
        auto& slot = (priority ? controlQueue_ : writeQueue_).emplace_back();
        slot.framed.resize(framedSize);
        slot.framed[0] = static_cast<uint8_t>(record.size() & 0xff);
        slot.framed[1] = static_cast<uint8_t>(record.size() >> 8);
        std::memcpy(slot.framed.data() + kRecordLenSize, record.data(), record.size());
        queuedBytes_ += framedSize;
        if (priority)
            queuedControlBytes_ += framedSize;
    }
    wakeLoop();
    return SendResult::Accepted;
}

}  // namespace remoteflash
