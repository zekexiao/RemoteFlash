// remoteflash_forwarder: stateless data-plane forwarder for remoteflash.
//
// Learns pairings purely from the data plane: the first two endpoints that
// present the same 128-bit pairing token in a Bind datagram are paired, and
// all subsequent non-control datagrams are forwarded between them verbatim.
// The token is minted by remoteflash_master per pairing and reaches the endpoints
// through it, so this server needs no control channel of its own - it only
// heartbeats its existence to the master. It never sees plaintext or keys:
// remoteflash traffic is end-to-end encrypted before it reaches here.
//
// Run as many of these as bandwidth requires; the master distributes pairings
// across all live ones.

#include <remoteflash/relay_protocol.h>

#include <uv.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

#include "common.h"

namespace {

using Clock = std::chrono::steady_clock;
using relayd::endpointKey;
using relayd::endpointText;

constexpr auto kBindingIdleTtl = std::chrono::seconds(90);
// A pairing slot whose owner has been silent this long may be taken over by a
// new endpoint presenting the same token. Live endpoints rebind every 1-2 s,
// so this only fires when a NAT remapping moved the endpoint - without it the
// relayed path stayed dead until the 90 s idle expiry.
constexpr auto kSlotReplaceAfterSilence = std::chrono::seconds(15);
constexpr size_t kMaxBindings = 8192;
// Rate limit on new bindings per source IP: presenting random tokens is the
// one way to fill the binding table, so cap how fast one address may create.
constexpr int kMaxNewBindingsPerWindow = 20;
constexpr auto kNewBindingWindow = std::chrono::seconds(10);

struct Binding {
    sockaddr_storage a{}, b{};      // the two endpoints that presented the token
    bool hasA = false, hasB = false;
    Clock::time_point lastActive{};
    Clock::time_point lastActiveA{}, lastActiveB{};  // per-side liveness for slot replacement
};

struct Server {
    uv_udp_t socket{};
    uv_timer_t sweepTimer{};
    uv_timer_t heartbeatTimer{};
    sockaddr_in master{};
    bool hasMaster = false;
    std::string masterSecret;  // registration credential, must match the master's --forwarder-secret
    uint16_t listenPort = remoteflash::relay::kDefaultForwarderPort;
    uint16_t advertisePort = 0;  // 0 = advertise the listen port; override when published/NATed elsewhere
    uint32_t advertiseNbo = 0;  // 0 = master uses the source address of the hello
    std::map<std::string, Binding> bindings;        // token hex -> endpoints
    std::map<std::string, std::string> tokenByEndpoint;  // endpoint key -> token hex
    std::map<std::string, std::pair<int, Clock::time_point>> newBindingsByIp;  // ip key -> (count, window start)
};

// Fixed-window rate limiter keyed by source IP (address bytes only, not the
// port). Returns true when the creation of a new binding from this address
// is within budget.
bool newBindingAllowed(Server& srv, const sockaddr* from) {
    if (from->sa_family != AF_INET)
        return true;
    const std::string key(reinterpret_cast<const char*>(&reinterpret_cast<const sockaddr_in*>(from)->sin_addr), 4);
    const auto t = Clock::now();
    auto& e = srv.newBindingsByIp[key];
    if (t - e.second > kNewBindingWindow)
        e = {0, t};
    if (e.first >= kMaxNewBindingsPerWindow)
        return false;
    ++e.first;
    return true;
}

Clock::time_point now() {
    return Clock::now();
}

std::string tokenHex(const uint8_t* token) {
    char hex[remoteflash::relay::kTokenSize * 2 + 1] = {};
    for (size_t i = 0; i < remoteflash::relay::kTokenSize; ++i)
        std::snprintf(hex + i * 2, 3, "%02x", token[i]);
    return hex;
}

void sweep(uv_timer_t* timer) {
    auto& srv = *static_cast<Server*>(timer->data);
    const auto t = now();
    for (auto it = srv.bindings.begin(); it != srv.bindings.end();) {
        if (t - it->second.lastActive > kBindingIdleTtl) {
            if (it->second.hasA)
                srv.tokenByEndpoint.erase(endpointKey(reinterpret_cast<const sockaddr*>(&it->second.a)));
            if (it->second.hasB)
                srv.tokenByEndpoint.erase(endpointKey(reinterpret_cast<const sockaddr*>(&it->second.b)));
            it = srv.bindings.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = srv.newBindingsByIp.begin(); it != srv.newBindingsByIp.end();) {
        if (t - it->second.second > kNewBindingWindow)
            it = srv.newBindingsByIp.erase(it);
        else
            ++it;
    }
}

void heartbeat(uv_timer_t* timer) {
    auto& srv = *static_cast<Server*>(timer->data);
    if (!srv.hasMaster)
        return;
    uint8_t msg[64];  // kForwarderHelloSize is 51 with the timestamp and HMAC
    const uint16_t port = srv.advertisePort ? srv.advertisePort : srv.listenPort;
    uint8_t portNbo[2] = {static_cast<uint8_t>(port >> 8), static_cast<uint8_t>(port & 0xff)};
    uint8_t adv[4];
    std::memcpy(adv, &srv.advertiseNbo, 4);
    const size_t n = remoteflash::relay::writeForwarderHello(msg, portNbo, adv);
    relayd::signForwarderHello(msg, srv.masterSecret);
    relayd::sendTo(srv.socket, msg, n, reinterpret_cast<const sockaddr*>(&srv.master));
}

void onBind(Server& srv, const uint8_t* data, size_t size, const sockaddr* from, const std::string& fromKey) {
    if (size < remoteflash::relay::kBindSize)
        return;
    const std::string token = tokenHex(data + 5);
    const auto t = now();
    auto it = srv.bindings.find(token);
    if (it == srv.bindings.end()) {
        if (srv.bindings.size() >= kMaxBindings || !newBindingAllowed(srv, from))
            return;
        Binding b;
        std::memcpy(&b.a, from, relayd::endpointLen(from));
        b.hasA = true;
        b.lastActive = t;
        b.lastActiveA = t;
        srv.bindings[token] = b;
        srv.tokenByEndpoint[fromKey] = token;
        return;
    }
    Binding& b = it->second;
    const bool isA = b.hasA && endpointKey(reinterpret_cast<const sockaddr*>(&b.a)) == fromKey;
    const bool isB = b.hasB && endpointKey(reinterpret_cast<const sockaddr*>(&b.b)) == fromKey;
    if (isA || isB) {
        b.lastActive = t;
        (isA ? b.lastActiveA : b.lastActiveB) = t;
        return;
    }
    if (!b.hasB) {
        std::memcpy(&b.b, from, relayd::endpointLen(from));
        b.hasB = true;
        b.lastActive = t;
        b.lastActiveB = t;
        srv.tokenByEndpoint[fromKey] = token;
        std::printf("paired %s with %s (token %s...)\n", endpointText(from).c_str(),
                    endpointText(reinterpret_cast<const sockaddr*>(&b.a)).c_str(), token.substr(0, 8).c_str());
        return;
    }
    // Both slots are owned by other endpoints. Normally the established
    // pairing wins - except when one owner has gone silent, which is what a
    // NAT remapping of that endpoint looks like: its traffic simply stops
    // arriving from the old address. Hand the dead slot to the newcomer so
    // the relayed session heals instead of dying with the old mapping.
    const bool deadA = t - b.lastActiveA > kSlotReplaceAfterSilence;
    const bool deadB = t - b.lastActiveB > kSlotReplaceAfterSilence;
    if (!deadA && !deadB)
        return;
    sockaddr_storage& slot = deadA ? b.a : b.b;
    srv.tokenByEndpoint.erase(endpointKey(reinterpret_cast<const sockaddr*>(&slot)));
    std::memcpy(&slot, from, relayd::endpointLen(from));
    (deadA ? b.lastActiveA : b.lastActiveB) = t;
    b.lastActive = t;
    srv.tokenByEndpoint[fromKey] = token;
    std::printf("slot replaced for %s after peer silence (token %s...)\n", endpointText(from).c_str(), token.substr(0, 8).c_str());
}

void onRecv(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const sockaddr* from, unsigned) {
    auto& srv = *static_cast<Server*>(handle->data);
    if (nread <= 0 || !from)
        return;
    const auto* data = reinterpret_cast<const uint8_t*>(buf->base);
    const auto size = static_cast<size_t>(nread);
    const std::string fromKey = endpointKey(from);

    if (remoteflash::relay::isControl(data, size)) {
        if (static_cast<remoteflash::relay::Type>(data[4]) == remoteflash::relay::Type::Bind)
            onBind(srv, data, size, from, fromKey);
        return;
    }

    // Opaque remoteflash traffic: forward to the token-bound peer verbatim.
    auto tokIt = srv.tokenByEndpoint.find(fromKey);
    if (tokIt == srv.tokenByEndpoint.end())
        return;
    auto bindIt = srv.bindings.find(tokIt->second);
    if (bindIt == srv.bindings.end())
        return;
    Binding& b = bindIt->second;
    const bool isA = b.hasA && endpointKey(reinterpret_cast<const sockaddr*>(&b.a)) == fromKey;
    const sockaddr_storage& peer = isA ? b.b : b.a;
    if (!(isA ? b.hasB : b.hasA))
        return;
    b.lastActive = now();
    (isA ? b.lastActiveA : b.lastActiveB) = b.lastActive;
    relayd::sendTo(srv.socket, data, size, reinterpret_cast<const sockaddr*>(&peer));
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Server srv;
    std::string masterSpec;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc)
            srv.listenPort = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--master") == 0 && i + 1 < argc)
            masterSpec = argv[++i];
        else if (std::strcmp(argv[i], "--advertise-ip") == 0 && i + 1 < argc) {
            sockaddr_in tmp{};
            if (uv_ip4_addr(argv[++i], 0, &tmp) == 0)
                srv.advertiseNbo = tmp.sin_addr.s_addr;
        } else if (std::strcmp(argv[i], "--advertise-port") == 0 && i + 1 < argc)
            srv.advertisePort = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--master-secret") == 0 && i + 1 < argc)
            srv.masterSecret = argv[++i];
    }
    if (masterSpec.empty()) {
        std::fprintf(stderr, "usage: remoteflash_forwarder --master host[:port] [--port N] [--advertise-ip A.B.C.D] [--advertise-port N]\n");
        return 2;
    }
    if (!relayd::resolveEndpoint(masterSpec.c_str(), remoteflash::relay::kDefaultPort, &srv.master)) {
        std::fprintf(stderr, "cannot resolve master %s\n", masterSpec.c_str());
        return 1;
    }
    srv.hasMaster = true;

    uv_udp_init(uv_default_loop(), &srv.socket);
    srv.socket.data = &srv;
    if (!relayd::startSocket(srv.socket, srv.listenPort, onRecv)) {
        std::fprintf(stderr, "bind UDP %u failed\n", srv.listenPort);
        return 1;
    }
    std::printf("remoteflash_forwarder listening on UDP %u, registering with master %s\n", srv.listenPort,
                endpointText(reinterpret_cast<const sockaddr*>(&srv.master)).c_str());

    uv_timer_init(uv_default_loop(), &srv.sweepTimer);
    srv.sweepTimer.data = &srv;
    uv_timer_start(&srv.sweepTimer, sweep, 5000, 5000);

    // The heartbeat socket is the data-plane socket itself, so the master
    // observes exactly the address endpoints will use.
    uv_timer_init(uv_default_loop(), &srv.heartbeatTimer);
    srv.heartbeatTimer.data = &srv;
    uv_timer_start(&srv.heartbeatTimer, heartbeat, 0, 5000);

    return uv_run(uv_default_loop(), UV_RUN_DEFAULT);
}
