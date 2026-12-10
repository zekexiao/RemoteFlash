#include "common.h"

#include <remoteflash/relay_protocol.h>

#include <sodium.h>

#include <array>
#include <chrono>
#include <cstring>
#include <vector>

namespace relayd {

namespace {

struct TcpWriteReq {
    uv_write_t req;
    uint8_t framed[remoteflash::kMaxRecordFramedSize];
    size_t size = 0;
    TcpStream* stream = nullptr;
};

void onTcpRead(uv_stream_t*, ssize_t, const uv_buf_t*);

void tcpMaybePause(TcpStream& s) {
    if (s.inflightBytes > kTcpHighWater && s.backSource && !s.backSource->readPaused && !s.backSource->closing) {
        s.backSource->readPaused = true;
        uv_read_stop(reinterpret_cast<uv_stream_t*>(&s.backSource->handle));
    }
};

void onTcpAlloc(uv_handle_t*, size_t, uv_buf_t* buf) {
    static thread_local std::vector<uint8_t> storage(64 * 1024);
    buf->base = reinterpret_cast<char*>(storage.data());
    buf->len = static_cast<unsigned>(storage.size());
}

// Stream-owned write accounting: pause the upstream reader once our backlog
// grows, resume it once the drain gets comfortably below the low mark.
void tcpResumeSourceIfNeeded(TcpStream& s) {
    if (s.backSource && s.backSource->readPaused && s.inflightBytes < kTcpLowWater && !s.backSource->closing) {
        s.backSource->readPaused = false;
        uv_read_start(reinterpret_cast<uv_stream_t*>(&s.backSource->handle), onTcpAlloc, onTcpRead);
    }
}

void onTcpWriteDone(uv_write_t* req, int status) {
    auto* wr = reinterpret_cast<TcpWriteReq*>(req);
    TcpStream& s = *wr->stream;
    s.inflightBytes -= wr->size;
    delete wr;
    if (status != 0) {
        tcpClose(s);
        return;
    }
    tcpResumeSourceIfNeeded(s);
}

void onTcpRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
    auto& s = *static_cast<TcpStream*>(stream->data);
    if (s.closing)
        return;
    if (nread < 0) {
        tcpClose(s);  // EOF or error: a truncated partial record dies with the connection
        return;
    }
    if (nread == 0)
        return;  // EAGAIN/EWOULDBLOCK: the stream is healthy, just empty
    const auto* data = reinterpret_cast<const uint8_t*>(buf->base);
    const bool ok = s.decoder.feed(data, static_cast<size_t>(nread), [&](const uint8_t* rec, size_t n) {
        if (!s.closing && s.onRecord)
            s.onRecord(s, rec, n);
    });
    if (!ok && !s.closing)
        tcpClose(s);  // framing violation is fatal
}

void onTcpHandleClosed(uv_handle_t* handle) {
    auto& s = *static_cast<TcpStream*>(handle->data);
    if (s.onClosed)
        s.onClosed(s);
    delete &s;
}

void onUnconnectedHandleClosed(uv_handle_t* handle) {
    delete static_cast<TcpStream*>(handle->data);
}

void onIncomingConnection(uv_stream_t* server, int status) {
    auto* cb = static_cast<std::function<void(TcpStream&)>*>(server->data);
    if (status != 0 || !cb)
        return;  // transient accept failure: keep listening
    auto* stream = new TcpStream();
    uv_tcp_init(server->loop, &stream->handle);
    if (uv_accept(server, reinterpret_cast<uv_stream_t*>(&stream->handle)) != 0) {
        stream->handle.data = stream;
        uv_close(reinterpret_cast<uv_handle_t*>(&stream->handle), onUnconnectedHandleClosed);
        return;
    }
    stream->handle.data = stream;
    uv_read_start(reinterpret_cast<uv_stream_t*>(&stream->handle), onTcpAlloc, onTcpRead);
    (*cb)(*stream);
}

void onOutboundConnect(uv_connect_t* req, int status) {
    auto& s = *static_cast<TcpStream*>(req->data);
    delete req;
    if (s.closing)
        return;
    if (status != 0) {
        if (s.onConnected)
            s.onConnected(s, status);
        tcpClose(s);
        return;
    }
    if (s.onConnected)
        s.onConnected(s, 0);
    if (!s.closing)
        uv_read_start(reinterpret_cast<uv_stream_t*>(&s.handle), onTcpAlloc, onTcpRead);
}

}  // namespace

bool startTcpListener(uv_tcp_t& server, uint16_t port, std::function<void(TcpStream&)> onIncoming) {
    sockaddr_in addr{};
    uv_ip4_addr("0.0.0.0", port, &addr);
    if (uv_tcp_init(uv_default_loop(), &server) != 0)
        return false;
    if (uv_tcp_bind(&server, reinterpret_cast<const sockaddr*>(&addr), 0) != 0)
        return false;
    server.data = new std::function<void(TcpStream&)>(std::move(onIncoming));
    if (uv_listen(reinterpret_cast<uv_stream_t*>(&server), 128, onIncomingConnection) != 0) {
        delete static_cast<std::function<void(TcpStream&)>*>(server.data);
        server.data = nullptr;
        return false;
    }
    return true;
}

TcpStream* connectTcp(const sockaddr_in& dest) {
    auto* stream = new TcpStream();
    uv_tcp_init(uv_default_loop(), &stream->handle);
    stream->handle.data = stream;
    auto* req = new uv_connect_t();
    req->data = stream;
    if (uv_tcp_connect(req, &stream->handle, reinterpret_cast<const sockaddr*>(&dest), onOutboundConnect) != 0) {
        delete req;
        uv_close(reinterpret_cast<uv_handle_t*>(&stream->handle), onUnconnectedHandleClosed);
        return nullptr;
    }
    return stream;
}

bool tcpSend(TcpStream& stream, const uint8_t* data, size_t size) {
    if (stream.closing || size < 1 || size > remoteflash::kMaxRecordSize)
        return false;
    auto* wr = new TcpWriteReq();
    const size_t n = remoteflash::writeRecordFramed({wr->framed, sizeof(wr->framed)}, {data, size});
    if (n == 0) {
        delete wr;
        return false;
    }
    wr->size = n;
    wr->stream = &stream;
    wr->req.data = &stream;
    uv_buf_t buf = uv_buf_init(reinterpret_cast<char*>(wr->framed), static_cast<unsigned>(n));
    stream.inflightBytes += n;
    const int rc = uv_write(&wr->req, reinterpret_cast<uv_stream_t*>(&stream.handle), &buf, 1, onTcpWriteDone);
    if (rc != 0) {
        stream.inflightBytes -= n;
        delete wr;
        return false;
    }
    tcpMaybePause(stream);
    return true;
}

void tcpClose(TcpStream& stream) {
    if (stream.closing)
        return;
    stream.closing = true;
    uv_read_stop(reinterpret_cast<uv_stream_t*>(&stream.handle));
    uv_close(reinterpret_cast<uv_handle_t*>(&stream.handle), onTcpHandleClosed);
}
std::string endpointKey(const sockaddr* sa) {
    if (sa->sa_family == AF_INET)
        return std::string(reinterpret_cast<const char*>(sa), sizeof(sockaddr_in));
    if (sa->sa_family == AF_INET6)
        return std::string(reinterpret_cast<const char*>(sa), sizeof(sockaddr_in6));
    return {};
}

size_t endpointLen(const sockaddr* sa) {
    return sa->sa_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
}

std::string endpointText(const sockaddr* sa) {
    char buf[INET6_ADDRSTRLEN] = {};
    uint16_t port = 0;
    if (sa->sa_family == AF_INET) {
        const auto* a = reinterpret_cast<const sockaddr_in*>(sa);
        uv_inet_ntop(AF_INET, &a->sin_addr, buf, sizeof(buf));
        port = ntohs(a->sin_port);
    } else if (sa->sa_family == AF_INET6) {
        const auto* a = reinterpret_cast<const sockaddr_in6*>(sa);
        uv_inet_ntop(AF_INET6, &a->sin6_addr, buf, sizeof(buf));
        port = ntohs(a->sin6_port);
    }
    return std::string(buf) + ":" + std::to_string(port);
}

void sendTo(uv_udp_t& socket, const uint8_t* data, size_t size, const sockaddr* dest) {
    uv_buf_t buf = uv_buf_init(reinterpret_cast<char*>(const_cast<uint8_t*>(data)), static_cast<unsigned>(size));
    uv_udp_try_send(&socket, &buf, 1, dest);
}

void onAlloc(uv_handle_t*, size_t suggested, uv_buf_t* buf) {
    static thread_local std::array<char, 2048> storage;
    buf->base = storage.data();
    buf->len = static_cast<unsigned>(storage.size());
    (void)suggested;
}

bool startSocket(uv_udp_t& socket, uint16_t port, uv_udp_recv_cb cb) {
    sockaddr_in addr4{};
    uv_ip4_addr("0.0.0.0", port, &addr4);
    if (uv_udp_bind(&socket, reinterpret_cast<const sockaddr*>(&addr4), 0) != 0)
        return false;
    int bufSize = 8 * 1024 * 1024;
    uv_recv_buffer_size(reinterpret_cast<uv_handle_t*>(&socket), &bufSize);
    uv_send_buffer_size(reinterpret_cast<uv_handle_t*>(&socket), &bufSize);
    return uv_udp_recv_start(&socket, onAlloc, cb) == 0;
}

bool resolveEndpoint(const char* spec, uint16_t defaultPort, sockaddr_in* out) {
    std::string host(spec);
    uint16_t port = defaultPort;
    if (const auto colon = host.rfind(':'); colon != std::string::npos) {
        port = static_cast<uint16_t>(std::atoi(host.c_str() + colon + 1));
        host.resize(colon);
    }
    // getaddrinfo through libuv is async; for a dotted-quad or a one-shot
    // startup resolve, uv_ip4_addr plus a fallback to blocking resolution is
    // enough. Forwarders run on servers with static addresses, so keep it simple.
    if (uv_ip4_addr(host.c_str(), port, out) == 0)
        return true;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
        return false;
    *out = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
    out->sin_port = htons(port);
    freeaddrinfo(res);
    return true;
}

bool randomBytes(uint8_t* out, size_t size) {
    return uv_random(nullptr, nullptr, out, size, 0, nullptr) == 0;
}

void signForwarderHello(uint8_t* msg, const std::string& secret) {
    const auto ts = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    for (int i = 0; i < 8; ++i)
        msg[remoteflash::relay::kForwarderHelloTsOffset + i] = static_cast<uint8_t>(ts >> (8 * i));
    if (secret.empty())
        return;
    crypto_auth_hmacsha256_state st;
    crypto_auth_hmacsha256_init(&st, reinterpret_cast<const unsigned char*>(secret.data()), secret.size());
    // Everything after the type byte: port, advertise-ip, timestamp.
    crypto_auth_hmacsha256_update(&st, msg + remoteflash::relay::kHeaderSize,
                                  remoteflash::relay::kForwarderHelloHmacOffset - remoteflash::relay::kHeaderSize);
    crypto_auth_hmacsha256_final(&st, msg + remoteflash::relay::kForwarderHelloHmacOffset);
}

void signForwarderHelloExt(uint8_t* msg, size_t size, const std::string& secret) {
    if (secret.empty() || size < remoteflash::relay::kForwarderHelloExtMinSize)
        return;
    crypto_auth_hmacsha256_state st;
    crypto_auth_hmacsha256_init(&st, reinterpret_cast<const unsigned char*>(secret.data()), secret.size());
    crypto_auth_hmacsha256_update(&st, msg + remoteflash::relay::kHeaderSize,
                                  size - 32 - remoteflash::relay::kHeaderSize);
    crypto_auth_hmacsha256_final(&st, msg + size - 32);
}

bool verifyForwarderHello(const uint8_t* msg, size_t size, const std::string& secret) {
    if (secret.empty())
        return true;  // open infrastructure: registration is unauthenticated by choice
    if (size < remoteflash::relay::kForwarderHelloSize)
        return false;
    uint64_t ts = 0;
    for (int i = 0; i < 8; ++i)
        ts |= static_cast<uint64_t>(msg[remoteflash::relay::kForwarderHelloTsOffset + i]) << (8 * i);
    const auto nowSec = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    const uint64_t skew = nowSec > ts ? nowSec - ts : ts - nowSec;
    if (skew > 300)
        return false;
    uint8_t expect[32];
    crypto_auth_hmacsha256_state st;
    crypto_auth_hmacsha256_init(&st, reinterpret_cast<const unsigned char*>(secret.data()), secret.size());
    crypto_auth_hmacsha256_update(&st, msg + remoteflash::relay::kHeaderSize,
                                  remoteflash::relay::kForwarderHelloHmacOffset - remoteflash::relay::kHeaderSize);
    crypto_auth_hmacsha256_final(&st, expect);
    return sodium_memcmp(expect, msg + remoteflash::relay::kForwarderHelloHmacOffset, 32) == 0;
}

}  // namespace relayd
