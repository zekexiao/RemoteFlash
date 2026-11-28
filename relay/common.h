#pragma once

// Shared kernel for remoteflash_master and remoteflash_forwarder: libuv UDP socket glue,
// endpoint helpers and fire-and-forget sending. Both servers are single
// event-loop programs; the differences are only in what they do with the
// datagrams.

#include <uv.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace relayd {

std::string endpointKey(const sockaddr* sa);
size_t endpointLen(const sockaddr* sa);
std::string endpointText(const sockaddr* sa);

// Fire-and-forget send: try_send does not queue, so a congested kernel buffer
// drops instead of adding server-side latency. A dropped packet is
// indistinguishable from ordinary network loss, which the remoteflash protocol
// already recovers from.
void sendTo(uv_udp_t& socket, const uint8_t* data, size_t size, const sockaddr* dest);

// Backing store lives in the receive callback's frame; large enough for any
// remoteflash datagram (1400 bytes) plus control messages.
void onAlloc(uv_handle_t*, size_t suggested, uv_buf_t* buf);

// Bind an IPv4 UDP socket on 0.0.0.0:port with enlarged buffers (video bursts
// are highly concentrated in time; default socket buffers drop them even on
// loopback) and start receiving. Returns false on bind failure.
bool startSocket(uv_udp_t& socket, uint16_t port, uv_udp_recv_cb cb);

// Resolve host[:port] into a sockaddr_in (IPv4 only, matching the protocol).
bool resolveEndpoint(const char* spec, uint16_t defaultPort, sockaddr_in* out);

// Cryptographically secure random bytes via libuv (BCrypt/uv_random).
bool randomBytes(uint8_t* out, size_t size);

// Registration authentication. The shared secret is a deployment credential
// for forwarder operators, not a per-session key: hellos carry a unix
// timestamp and an HMAC-SHA256 over the whole hello body, so a leaked secret
// is the only way in and replays expire after five minutes.
void signForwarderHello(uint8_t* msg, const std::string& secret);
bool verifyForwarderHello(const uint8_t* msg, size_t size, const std::string& secret);

}  // namespace relayd
