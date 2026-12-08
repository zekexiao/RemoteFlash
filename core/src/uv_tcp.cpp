#include "remoteflash/uv_tcp.h"

#include <uv.h>

#include <algorithm>
#include <future>
#include <string_view>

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
    uv_getaddrinfo_t resolve;
    enum class Tunnel { None, Http, SocksMethod, SocksConnect } tunnel = Tunnel::None;
    std::vector<uint8_t> proxyReply;
    std::string targetHost;
    uint16_t targetPort = 0;
    std::vector<sockaddr_storage> proxyAddresses;
    size_t nextProxyAddress = 0;
    uint64_t connectDeadline = 0;
    bool retrying = false;
    bool dialingProxy = false;
    bool resolving = false;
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
void onHandleClosed(uv_handle_t* handle);
void onConnect(uv_connect_t* req, int status);
void onConnectTimeout(uv_timer_t* timer);

void dialProxy(LoopState* st);

void retryProxy(LoopState* st) {
    if (st->nextProxyAddress == st->proxyAddresses.size() || uv_now(st->timer->loop) >= st->connectDeadline) {
        beginClose(st);
        return;
    }
    st->retrying = true;
    uv_timer_stop(st->timer);
    uv_close(reinterpret_cast<uv_handle_t*>(st->tcp), [](uv_handle_t* handle) {
        auto* st = static_cast<LoopState*>(handle->data);
        st->retrying = false;
        if (st->closing) {
            onHandleClosed(handle);
            return;
        }
        uv_tcp_init(st->timer->loop, st->tcp);
        st->tcp->data = st;
        dialProxy(st);
    });
}

void dialProxy(LoopState* st) {
    auto* loop = st->timer->loop;
    const auto now = uv_now(loop);
    const auto remaining = st->proxyAddresses.size() - st->nextProxyAddress;
    if (remaining == 0 || now >= st->connectDeadline) {
        beginClose(st);
        return;
    }
    st->dialingProxy = true;
    const auto& addr = st->proxyAddresses[st->nextProxyAddress++];
    const auto attemptMs = std::max<uint64_t>(1, (st->connectDeadline - now) / remaining);
    if (uv_tcp_connect(&st->connect, st->tcp, reinterpret_cast<const sockaddr*>(&addr), onConnect) == 0)
        uv_timer_start(st->timer, onConnectTimeout, attemptMs, 0);
    else
        retryProxy(st);
}

void onAlloc(uv_handle_t*, size_t, uv_buf_t* buf) {
    static thread_local std::vector<uint8_t> storage(64 * 1024);
    buf->base = reinterpret_cast<char*>(storage.data());
    buf->len = static_cast<unsigned>(storage.size());
}

struct ProxyWrite {
    uv_write_t request{};
    std::string bytes;
};

void writeProxy(LoopState* st, std::string bytes) {
    auto write = std::make_unique<ProxyWrite>();
    write->bytes = std::move(bytes);
    write->request.data = write.get();
    auto buf = uv_buf_init(write->bytes.data(), static_cast<unsigned>(write->bytes.size()));
    const int result = uv_write(&write->request, reinterpret_cast<uv_stream_t*>(st->tcp), &buf, 1,
                                [](uv_write_t* request, int status) {
                                    auto* st = static_cast<LoopState*>(request->handle->data);
                                    delete static_cast<ProxyWrite*>(request->data);
                                    if (status != 0)
                                        beginClose(st);
                                });
    if (result == 0)
        write.release();
    else
        beginClose(st);
}

void finishConnect(LoopState* st) {
    st->tunnel = LoopState::Tunnel::None;
    uv_timer_stop(st->timer);
    st->self->connected_.store(true);
    if (st->self->connectCb_)
        st->self->connectCb_();
    st->self->wakeLoop();
}

size_t proxyReplySize(LoopState* st) {
    const auto& reply = st->proxyReply;
    if (st->tunnel == LoopState::Tunnel::Http) {
        constexpr size_t maxHeader = 16 * 1024;
        const std::string_view text(reinterpret_cast<const char*>(reply.data()), reply.size());
        const auto end = text.find("\r\n\r\n");
        if (end != std::string_view::npos && end <= maxHeader) {
            const auto first = text.substr(0, text.find("\r\n"));
            if ((first.starts_with("HTTP/1.1 2") || first.starts_with("HTTP/1.0 2")) && first.size() >= 12 &&
                first[10] >= '0' && first[10] <= '9' && first[11] >= '0' && first[11] <= '9' &&
                (first.size() == 12 || first[12] == ' '))
                return end + 4;
        } else if (reply.size() <= maxHeader) {
            return 0;
        }
    } else if (st->tunnel == LoopState::Tunnel::SocksMethod) {
        if (reply.size() < 2)
            return 0;
        if (reply.size() == 2 && reply[0] == 5 && reply[1] == 0) {
            std::string request("\x05\x01\x00", 3);
            sockaddr_in ip4;
            sockaddr_in6 ip6;
            if (uv_ip4_addr(st->targetHost.c_str(), 0, &ip4) == 0) {
                request.push_back(1);
                request.append(reinterpret_cast<const char*>(&ip4.sin_addr), 4);
            } else if (uv_ip6_addr(st->targetHost.c_str(), 0, &ip6) == 0) {
                request.push_back(4);
                request.append(reinterpret_cast<const char*>(&ip6.sin6_addr), 16);
            } else {
                request.push_back(3);
                request.push_back(static_cast<char>(st->targetHost.size()));
                request += st->targetHost;
            }
            request.push_back(static_cast<char>(st->targetPort >> 8));
            request.push_back(static_cast<char>(st->targetPort & 0xff));
            st->tunnel = LoopState::Tunnel::SocksConnect;
            st->proxyReply.clear();
            writeProxy(st, std::move(request));
            return 0;
        }
    } else {
        if (reply.size() < 5)
            return 0;
        if (reply[0] == 5 && reply[1] == 0 && reply[2] == 0) {
            size_t size = 0;
            switch (reply[3]) {
            case 1: size = 10; break;
            case 3: size = 7 + reply[4]; break;
            case 4: size = 22; break;
            }
            if (size != 0)
                return reply.size() >= size ? size : 0;
        }
    }
    remoteflash::log::warn("tcp: proxy tunnel rejected\n");
    beginClose(st);
    return 0;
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
    size_t size = static_cast<size_t>(nread);
    if (st->tunnel != LoopState::Tunnel::None) {
        st->proxyReply.insert(st->proxyReply.end(), data, data + size);
        const auto consumed = proxyReplySize(st);
        if (!consumed)
            return;
        data = st->proxyReply.data() + consumed;
        size = st->proxyReply.size() - consumed;
        finishConnect(st);
    }
    bool ok = st->decoder.feed(data, size, [&](const uint8_t* rec, size_t n) {
        if (st->self->recordCb_)
            st->self->recordCb_(rec, n);
    });
    st->proxyReply.clear();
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
    if (st->closing || st->retrying)
        return;
    if (status != 0) {
        remoteflash::log::warn("tcp: connect failed: %s\n", uv_strerror(status));
        if (st->dialingProxy)
            retryProxy(st);
        else
            beginClose(st);
        return;
    }
    if (st->dialingProxy) {
        st->dialingProxy = false;
        const auto now = uv_now(st->timer->loop);
        if (now >= st->connectDeadline) {
            beginClose(st);
            return;
        }
        uv_timer_start(st->timer, onConnectTimeout, st->connectDeadline - now, 0);
    }
    const int rc = uv_read_start(reinterpret_cast<uv_stream_t*>(st->tcp), onAlloc, onRead);
    if (rc != 0) {
        beginClose(st);
        return;
    }
    {
        sockaddr_storage ss{};
        int slen = sizeof(ss);
        if (uv_tcp_getsockname(st->tcp, reinterpret_cast<sockaddr*>(&ss), &slen) == 0) {
            char ipBuf[INET6_ADDRSTRLEN]{};
            bool ok = false;
            if (ss.ss_family == AF_INET)
                ok = uv_ip4_name(reinterpret_cast<const sockaddr_in*>(&ss), ipBuf, sizeof(ipBuf)) == 0;
            else if (ss.ss_family == AF_INET6)
                ok = uv_ip6_name(reinterpret_cast<const sockaddr_in6*>(&ss), ipBuf, sizeof(ipBuf)) == 0;
            if (ok && ipBuf[0] != '\0') {
                std::lock_guard lk(st->self->queueMutex_);
                st->self->localIp_ = ipBuf;
            }
        }
    }
    if (st->tunnel == LoopState::Tunnel::Http) {
        auto authority = st->targetHost.find(':') == std::string::npos ? st->targetHost : "[" + st->targetHost + "]";
        authority += ":" + std::to_string(st->targetPort);
        writeProxy(st, "CONNECT " + authority + " HTTP/1.1\r\nHost: " + authority + "\r\n\r\n");
    } else if (st->tunnel == LoopState::Tunnel::SocksMethod) {
        writeProxy(st, std::string("\x05\x01\x00", 3));
    } else {
        finishConnect(st);
    }
}

void onConnectTimeout(uv_timer_t* timer) {
    auto* st = static_cast<LoopState*>(timer->data);
    if (!st->self->connected_.load()) {
        remoteflash::log::warn("tcp: connect timed out\n");
        if (st->dialingProxy)
            retryProxy(st);
        else
            beginClose(st);
    }
}

void onAsync(uv_async_t* async) {
    auto* st = static_cast<LoopState*>(async->data);
    if (st->self->stopping_.load()) {
        beginClose(st);
        return;
    }
    if (st->self->connected_.load())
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
    if (st->resolving)
        uv_cancel(reinterpret_cast<uv_req_t*>(&st->resolve));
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
    if (!st->retrying)
        uv_close(reinterpret_cast<uv_handle_t*>(st->tcp), onHandleClosed);
    uv_close(reinterpret_cast<uv_handle_t*>(st->async), onHandleClosed);
    uv_close(reinterpret_cast<uv_handle_t*>(st->timer), onHandleClosed);
}

}  // namespace

TcpConn::~TcpConn() {
    close();
}

std::string TcpConn::localIp() const {
    std::lock_guard lk(queueMutex_);
    return localIp_;
}

bool TcpConn::start(const Endpoint& dest, std::function<void()> onConnected, RecordCallback onRecord,
                    std::function<void()> onClosed, uint64_t connectTimeoutMs, const TcpProxy& proxy,
                    std::string targetHost) {
    if (thread_.joinable())
        return false;
    if (proxy) {
        if (targetHost.empty()) {
            char ip[INET_ADDRSTRLEN];
            const auto addr = toSockaddr(dest);
            if (uv_ip4_name(&addr, ip, sizeof(ip)) != 0)
                return false;
            targetHost = ip;
        }
        if (dest.port == 0 || targetHost.size() > 255 ||
            std::any_of(targetHost.begin(), targetHost.end(), [](unsigned char c) { return c <= ' ' || c >= 127; }))
            return false;
    }
    connectCb_ = std::move(onConnected);
    recordCb_ = std::move(onRecord);
    closeCb_ = std::move(onClosed);
    stopping_.store(false);
    closed_.store(false);

    std::promise<bool> started;
    auto startedFuture = started.get_future();
    thread_ = std::thread([this, dest, connectTimeoutMs, proxy, host = std::move(targetHost), &started] {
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
        st.connectDeadline = uv_now(&loop) + connectTimeoutMs;

        int rc;
        if (proxy) {
            st.tunnel = proxy.socks5 ? LoopState::Tunnel::SocksMethod : LoopState::Tunnel::Http;
            st.targetHost = host;
            st.targetPort = dest.port;
            st.resolve.data = &st;
            addrinfo hints{};
            hints.ai_socktype = SOCK_STREAM;
            const auto service = std::to_string(proxy.port);
            rc = uv_getaddrinfo(
                &loop, &st.resolve,
                [](uv_getaddrinfo_t* request, int status, addrinfo* addresses) {
                    auto* st = static_cast<LoopState*>(request->data);
                    st->resolving = false;
                    if (!st->closing) {
                        for (auto* addr = addresses; addr; addr = addr->ai_next) {
                            if (addr->ai_family != AF_INET && addr->ai_family != AF_INET6)
                                continue;
                            auto& endpoint = st->proxyAddresses.emplace_back();
                            std::memcpy(&endpoint, addr->ai_addr, addr->ai_addrlen);
                        }
                        if (status != 0 || st->proxyAddresses.empty()) {
                            remoteflash::log::warn("tcp: cannot dial proxy\n");
                            beginClose(st);
                        } else {
                            dialProxy(st);
                        }
                    }
                    if (addresses)
                        uv_freeaddrinfo(addresses);
                },
                proxy.host.c_str(), service.c_str(), &hints);
            st.resolving = rc == 0;
        } else {
            const auto addr = toSockaddr(dest);
            rc = uv_tcp_connect(&st.connect, &tcp, reinterpret_cast<const sockaddr*>(&addr), onConnect);
        }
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
        localIp_.clear();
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
