#include "common.h"

#include <remoteflash/relay_protocol.h>

#include <sodium.h>

#include <array>
#include <chrono>
#include <cstring>

namespace relayd {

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
    uv_udp_recv_start(&socket, onAlloc, cb);
    return true;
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
