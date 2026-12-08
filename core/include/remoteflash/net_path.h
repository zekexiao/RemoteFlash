#pragma once

// The transport half of a session path, shared by the host's HostPath and the
// client's Candidate. A path is one remote endpoint (a UDP address or a
// forwarder TCP connection) plus the secure channel that authenticates the
// control records riding it. Sending a record, the header sequence numbering
// and the per-path record counters are identical on both ends, so they live
// here instead of being written twice.

#include <cstdint>
#include <memory>
#include <span>

#include "remoteflash/endpoint.h"
#include "remoteflash/protocol.h"
#include "remoteflash/relay_protocol.h"
#include "remoteflash/secure_channel.h"
#include "remoteflash/uv_socket.h"
#include "remoteflash/uv_tcp.h"

namespace remoteflash {

enum class PathKind : uint8_t { Udp, Tcp };

// Where one path's records go and how far its handshake has come. Both
// endpoints extend it with role-specific state: the host adds the server-side
// handshake material, the client adds measurement and switch bookkeeping.
struct PathLink {
    uint64_t id = 0;
    PathKind kind = PathKind::Udp;
    Endpoint udp{};  // UDP destination; TCP: the forwarder endpoint (display only)
    std::shared_ptr<TcpConn> tcp;
    relay::Binding binding;
    SecureChannel ch;  // keys, sequences, replay windows, reliable streams
    uint64_t createdAtUs = 0;
    uint64_t lastValidUs = 0;
    // Control-record counters for the per-path quality estimate. tx advances
    // on every sealed record, rx on every authenticated one; Pong reports both
    // so the peer can compute loss per direction without extra messages.
    uint32_t txRecords = 0;
    uint32_t rxRecords = 0;
};

inline bool sendForwarderBind(const PathLink& link) {
    return link.binding.send([&](std::span<const uint8_t> bytes) {
        return link.tcp->sendRecord(bytes, /*priority=*/true) == TcpConn::SendResult::Accepted;
    });
}

// Seals one control record and sends it on the path. `encrypt` is explicit
// because the host answers plaintext Hellos; the client derives it from its
// channel. `udpUsable` lets the client stop sending over a socket it has
// given up on while TCP paths stay live.
inline bool sendControlRecord(PathLink& link, UvSocket& sock, std::span<const uint8_t> payload, bool encrypt,
                              bool udpUsable = true) {
    uint8_t wire[kMaxDatagram + 64];
    const size_t n = link.ch.sealControl(wire, payload, encrypt);
    if (!n)
        return false;
    const std::span<const uint8_t> out{wire, n};
    ++link.txRecords;
    if (link.kind == PathKind::Tcp)
        return link.tcp && link.tcp->sendRecord(out, /*priority=*/true) == TcpConn::SendResult::Accepted;
    if (!udpUsable || !link.udp.ip)
        return false;
    sock.send(link.udp, out);
    return true;
}

template <typename Msg>
bool sendControlMessage(PathLink& link, UvSocket& sock, const Msg& msg, bool encrypt, bool udpUsable = true) {
    uint8_t payload[kMaxDatagram];
    ByteWriter w(payload);
    write(w, msg);
    return w.ok() && sendControlRecord(link, sock, {payload, w.size()}, encrypt, udpUsable);
}

}  // namespace remoteflash
