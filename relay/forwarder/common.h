#pragma once

// Shared kernel for remoteflash_forwarder: libuv socket glue, a record-framed
// TCP stream helper, endpoint utilities and fire-and-forget sending. The
// discovery master is the .NET service in relay/master/. The forwarder is a single
// event-loop program.
//
// v3: the forwarder listens on UDP AND TCP at its default port. TCP traffic is
// record-framed (u16 length, remoteflash/record_framing.h) for both the TFR3
// control messages and the session records it passes through.

#include <uv.h>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>

#include <remoteflash/record_framing.h>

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
// remoteflash datagram (1200 bytes) plus control messages.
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
// Signs the extension written by writeForwarderHelloExt after
// signForwarderHello filled the base HMAC; `size` is the total hello size.
void signForwarderHelloExt(uint8_t* msg, size_t size, const std::string& secret);
bool verifyForwarderHello(const uint8_t* msg, size_t size, const std::string& secret);

// ---------------------------------------------------------------------------
// Record-framed TCP stream
// ---------------------------------------------------------------------------

// One accepted or dialed-out TCP connection. Heap-allocated; the wrapper owns
// the uv handle and the frame decoder, delivers complete records to
// onRecord (never across threads), and enforces write-side backpressure so a
// slow reader cannot make the server grow queues without bound. When the
// peer closes or frames violate the grammar the stream shuts down and
// onClosed fires exactly once; the object is deleted right after, so owners
// must drop their references inside onClosed.
struct TcpStream {
    uv_tcp_t handle{};
    remoteflash::RecordFrameDecoder decoder;
    size_t inflightBytes = 0;  // framed writes queued in user space + kernel
    TcpStream* backSource = nullptr;  // upstream side to pause when we congest
    bool readPaused = false;
    bool closing = false;
    void* owner = nullptr;  // daemon-side state (registration, pairing slot, ...)

    std::function<void(TcpStream&, const uint8_t* record, size_t n)> onRecord;
    std::function<void(TcpStream&)> onClosed;
    std::function<void(TcpStream&, int status)> onConnected;  // outbound only
};

// Backpressure watermarks per direction. Session records are at most 1200
// bytes; 1 MB in flight is a deep pipe that a momentarily slow reader can
// drain without the relay ever dropping (TCP must not drop records).
inline constexpr size_t kTcpHighWater = 1024 * 1024;
inline constexpr size_t kTcpLowWater = 256 * 1024;

// Starts a TCP listener on 0.0.0.0:port. onIncoming receives a freshly
// accepted, already-reading TcpStream (owner field free for assignment).
bool startTcpListener(uv_tcp_t& server, uint16_t port, std::function<void(TcpStream&)> onIncoming);

// Dials an outbound TCP connection. The returned stream is live once
// stream.onConnected reports status 0; failures fire onClosed. Returns the
// stream (allocation only fails on OOM).
TcpStream* connectTcp(const sockaddr_in& dest);

// Queues one record (length-framed internally). Returns false when the record
// is oversized or the stream is closing. When this stream's unread backlog
// passes the high-water mark its backSource's reads pause (end-to-end
// backpressure: TCP must never drop records); write completions resume them
// once the backlog drains below the low-water mark. Set backSource on the
// destination stream when forwarding.
bool tcpSend(TcpStream& stream, const uint8_t* data, size_t size);

// Begins shutdown; onClosed fires once, then the object is deleted.
void tcpClose(TcpStream& stream);

}  // namespace relayd
