#include "remoteflash/endpoint.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace remoteflash {

namespace {

void ensureNetInit() {
#ifdef _WIN32
    static const bool once = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    (void)once;
#endif
}

}  // namespace

std::string Endpoint::toString() const {
    char buf[INET_ADDRSTRLEN] = {};
    in_addr a{};
    a.s_addr = ip;
    inet_ntop(AF_INET, &a, buf, sizeof(buf));
    return std::string(buf) + ":" + std::to_string(port);
}

std::optional<Endpoint> Endpoint::resolve(const std::string& host, uint16_t port) {
    ensureNetInit();
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
        return std::nullopt;
    Endpoint e{reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr, port};
    freeaddrinfo(res);
    return e;
}

}  // namespace remoteflash
