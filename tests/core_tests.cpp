#include <algorithm>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include "remoteflash/adaptive.h"
#include "remoteflash/auth_limiter.h"
#include "remoteflash/clock.h"
#include "remoteflash/crypto.h"
#include "remoteflash/known_hosts.h"
#include "remoteflash/mailbox.h"
#include "remoteflash/nat_probe.h"
#include "remoteflash/packetizer.h"
#include "remoteflash/protocol.h"
#include "remoteflash/reassembler.h"
#include "remoteflash/relay_protocol.h"
#include "remoteflash/reliable.h"
#include "remoteflash/replay_window.h"
#include "remoteflash/udp_socket.h"
#include "remoteflash/uv_socket.h"

using namespace remoteflash;

static int g_failures = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            ++g_failures;                                                \
        }                                                                \
    } while (0)

using Datagram = std::vector<uint8_t>;

static std::vector<uint8_t> makeData(size_t n, uint8_t seed) {
    std::vector<uint8_t> d(n);
    for (size_t i = 0; i < n; ++i)
        d[i] = static_cast<uint8_t>(seed + i * 7);
    return d;
}

static std::vector<Datagram> packetize(uint32_t id, FrameType type, const std::vector<uint8_t>& data, std::atomic<uint64_t>& seq) {
    std::vector<Datagram> out;
    const bool ok = packetizeFrame({id, type, Codec::Hevc, 1000 + id}, data, 7, seq,
                                   [&](std::span<const uint8_t> d) { out.emplace_back(d.begin(), d.end()); });
    CHECK(ok);
    return out;
}

static uint64_t g_now = 1'000'000;

static void feed(Reassembler& r, const Datagram& d, std::vector<CompleteFrame>& out) {
    ByteReader rd(d);
    const PacketHeader ph = readPacketHeader(rd);
    CHECK(ph.channel == Channel::Video);
    const VideoHeader vh = readVideoHeader(rd);
    CHECK(rd.ok());
    r.push(vh, rd.rest(), g_now, out);
}

static void testHeaderRoundTrip() {
    uint8_t buf[64];
    ByteWriter w(buf);
    write(w, PacketHeader{Channel::Video, 3, 0x1234, 0x0102030405060708ull});
    VideoHeader vh{42, 3, 9, FrameType::Key, Codec::H264, 0, 0xAABBCCDDEEFF0011ull, 12345};
    write(w, vh);
    CHECK(w.ok());
    CHECK(w.size() == kPacketHeaderSize + kVideoHeaderSize);
    CHECK(buf[2] == 0x34 && buf[3] == 0x12);  // little-endian

    ByteReader r({buf, w.size()});
    const PacketHeader ph = readPacketHeader(r);
    const VideoHeader v2 = readVideoHeader(r);
    CHECK(r.ok());
    CHECK(ph.channel == Channel::Video && ph.flags == 3 && ph.session == 0x1234 && ph.seq == 0x0102030405060708ull);
    CHECK(v2.frameId == 42 && v2.fragIndex == 3 && v2.fragCount == 9 && v2.type == FrameType::Key);
    CHECK(v2.codec == Codec::H264 && v2.captureTsUs == 0xAABBCCDDEEFF0011ull && v2.frameSize == 12345);

    ByteReader shortR({buf, 5});
    readPacketHeader(shortR);
    CHECK(!shortR.ok());
}

static void testPacketizeSizes() {
    std::atomic<uint64_t> seq{0};
    const auto one = packetize(1, FrameType::Key, makeData(kMaxVideoPayload, 1), seq);
    CHECK(one.size() == 1);
    const auto two = packetize(2, FrameType::Delta, makeData(kMaxVideoPayload + 1, 1), seq);
    CHECK(two.size() == 2);
    CHECK(seq == 3);
    for (const auto& d : two)
        CHECK(d.size() + kAeadTagSize <= kMaxDatagram);
    std::atomic<uint64_t> s2{0};
    CHECK(!packetizeFrame({}, {}, 0, s2, [](std::span<const uint8_t>) {}));
}

static void testInOrder() {
    Reassembler r;
    std::vector<CompleteFrame> out;
    std::atomic<uint64_t> seq{0};
    const auto d0 = makeData(5000, 1), d1 = makeData(300, 2);
    for (const auto& p : packetize(10, FrameType::Key, d0, seq))
        feed(r, p, out);
    for (const auto& p : packetize(11, FrameType::Delta, d1, seq))
        feed(r, p, out);
    CHECK(out.size() == 2);
    CHECK(out[0].frameId == 10 && out[0].data == d0 && out[0].captureTsUs == 1010);
    CHECK(out[1].frameId == 11 && out[1].data == d1);
    CHECK(!r.needKeyFrame());
    CHECK(r.lossEvents() == 0);
}

static void testReorderedAndDuplicateFragments() {
    Reassembler r;
    std::vector<CompleteFrame> out;
    std::atomic<uint64_t> seq{0};
    const auto d = makeData(9000, 3);
    auto pk = packetize(1, FrameType::Key, d, seq);
    std::reverse(pk.begin(), pk.end());
    feed(r, pk[0], out);
    feed(r, pk[0], out);  // duplicate
    for (const auto& p : pk)
        feed(r, p, out);
    CHECK(out.size() == 1 && out[0].data == d);
    for (const auto& p : pk)  // late duplicates of a delivered frame
        feed(r, p, out);
    CHECK(out.size() == 1);
}

static void testWaitsForKeyFrame() {
    Reassembler r;
    std::vector<CompleteFrame> out;
    std::atomic<uint64_t> seq{0};
    CHECK(r.needKeyFrame());
    for (const auto& p : packetize(5, FrameType::Delta, makeData(100, 1), seq))
        feed(r, p, out);
    CHECK(out.empty() && r.needKeyFrame());
    for (const auto& p : packetize(6, FrameType::Key, makeData(100, 1), seq))
        feed(r, p, out);
    CHECK(out.size() == 1 && !r.needKeyFrame());
}

static void testLossThenRecovery() {
    Reassembler r;
    std::vector<CompleteFrame> out;
    std::atomic<uint64_t> seq{0};
    g_now = 1'000'000;
    for (const auto& p : packetize(1, FrameType::Key, makeData(3000, 1), seq))
        feed(r, p, out);
    // Frame 2 loses a fragment.
    auto f2 = packetize(2, FrameType::Delta, makeData(4000, 2), seq);
    feed(r, f2[0], out);
    CHECK(out.size() == 1 && !r.needKeyFrame());
    // Frame 3 completes: frame 2 may still be retransmitted, so nothing is lost yet.
    for (const auto& p : packetize(3, FrameType::Delta, makeData(200, 3), seq))
        feed(r, p, out);
    CHECK(out.size() == 1);
    CHECK(!r.needKeyFrame() && r.lossEvents() == 0);
    // The retransmits arrive: frame 2 and 3 are both delivered, in order.
    feed(r, f2[1], out);
    feed(r, f2[2], out);
    CHECK(out.size() == 3 && out[1].frameId == 2 && out[2].frameId == 3);
    CHECK(!r.needKeyFrame() && r.lossEvents() == 0);
}

static void testDeadlineLossAndNacks() {
    Reassembler r;
    std::vector<CompleteFrame> out;
    std::atomic<uint64_t> seq{0};
    g_now = 2'000'000;
    for (const auto& p : packetize(1, FrameType::Key, makeData(100, 1), seq))
        feed(r, p, out);
    auto f2 = packetize(2, FrameType::Delta, makeData(4000, 2), seq);
    feed(r, f2[0], out);
    feed(r, f2[2], out);
    CHECK(out.size() == 1);

    // The NACK covers exactly the missing middle fragment.
    std::vector<NackRequest> nacks;
    r.collectNacks(g_now + 1'000, 0, nacks);
    CHECK(nacks.size() == 1);
    CHECK(nacks[0].frameId == 2 && nacks[0].fragCount == 3);
    CHECK(nacks[0].bitmap.size() == 1 && nacks[0].bitmap[0] == 0x02);
    // Rate limited: no repeat before the interval passes.
    nacks.clear();
    r.collectNacks(g_now + 2'000, 0, nacks);
    CHECK(nacks.empty());
    nacks.clear();
    r.collectNacks(g_now + 7'000, 0, nacks);
    CHECK(nacks.size() == 1);

    // The timeout starts when the frame becomes the head blocker: the first
    // expire() call arms it, the second one past the deadline declares the loss.
    r.expire(g_now + 1'000, 25'000);
    CHECK(!r.needKeyFrame());
    r.expire(g_now + 30'000, 25'000);
    CHECK(r.needKeyFrame() && r.lossEvents() == 1);
    // Deltas are ignored until a key frame arrives.
    for (const auto& p : packetize(4, FrameType::Delta, makeData(200, 4), seq))
        feed(r, p, out);
    CHECK(out.size() == 1);
    for (const auto& p : packetize(5, FrameType::Key, makeData(200, 5), seq))
        feed(r, p, out);
    for (const auto& p : packetize(6, FrameType::Delta, makeData(200, 6), seq))
        feed(r, p, out);
    CHECK(out.size() == 3 && out[1].frameId == 5 && out[2].frameId == 6);
    CHECK(!r.needKeyFrame());
    CHECK(r.lastDelivered() == 6u);
}

static void testInterleavedFrames() {
    // The tail of frame 2 arrives after the head of frame 3: no loss.
    Reassembler r;
    std::vector<CompleteFrame> out;
    std::atomic<uint64_t> seq{0};
    for (const auto& p : packetize(1, FrameType::Key, makeData(100, 1), seq))
        feed(r, p, out);
    const auto f2 = packetize(2, FrameType::Delta, makeData(3000, 2), seq);
    const auto f3 = packetize(3, FrameType::Delta, makeData(3000, 3), seq);
    feed(r, f2[0], out);
    feed(r, f2[1], out);
    feed(r, f3[0], out);
    feed(r, f2[2], out);
    feed(r, f3[1], out);
    feed(r, f3[2], out);
    CHECK(out.size() == 3 && out[2].frameId == 3);
    CHECK(r.lossEvents() == 0);
}

static void testNacksDoNotRaceSerialization() {
    Reassembler r;
    std::vector<CompleteFrame> out;
    std::atomic<uint64_t> seq{0};
    g_now = 3'000'000;
    for (const auto& p : packetize(1, FrameType::Key, makeData(100, 1), seq))
        feed(r, p, out);

    // Only the first fragment of frame 2 has arrived. The remaining ones are
    // not provably lost yet: paced sending may simply not have reached them.
    const auto f2 = packetize(2, FrameType::Delta, makeData(4000, 2), seq);
    feed(r, f2[0], out);
    std::vector<NackRequest> nacks;
    r.collectNacks(g_now + 1'000, 0, nacks);
    CHECK(nacks.empty());

    // Once the tail grace time has passed, the missing fragments are NACKed.
    r.collectNacks(g_now + 6'000, 0, nacks);
    CHECK(nacks.size() == 1);
    CHECK(nacks[0].bitmap.size() == 1 && nacks[0].bitmap[0] == 0x06);

    // Reset the rate limiter state by using a fresh frame. A hole below a
    // received later fragment is NACKed immediately, without waiting for the
    // serialization grace period.
    Reassembler r2;
    std::vector<CompleteFrame> out2;
    for (const auto& p : packetize(1, FrameType::Key, makeData(100, 1), seq))
        feed(r2, p, out2);
    const auto f3 = packetize(2, FrameType::Delta, makeData(4000, 2), seq);
    feed(r2, f3[0], out2);
    feed(r2, f3[2], out2);
    nacks.clear();
    r2.collectNacks(g_now + 1'000, 0, nacks);
    CHECK(nacks.size() == 1);
    CHECK(nacks[0].bitmap.size() == 1 && nacks[0].bitmap[0] == 0x02);
}

static void testRejectsMalformed() {
    Reassembler r;
    std::vector<CompleteFrame> out;
    const std::vector<uint8_t> payload(10);
    r.push(VideoHeader{1, 0, 0, FrameType::Key, Codec::Hevc, 0, 0, 10}, payload, g_now, out);  // fragCount 0
    r.push(VideoHeader{1, 2, 1, FrameType::Key, Codec::Hevc, 0, 0, 10}, payload, g_now, out);  // index >= count
    r.push(VideoHeader{1, 0, 1, FrameType::Key, Codec::Hevc, 0, 0, 11}, payload, g_now, out);  // size mismatch
    r.push(VideoHeader{1, 0, 5, FrameType::Key, Codec::Hevc, 0, 0, 10}, payload, g_now, out);  // count/size mismatch
    CHECK(out.empty());
    r.push(VideoHeader{1, 0, 1, FrameType::Key, Codec::Hevc, 0, 0, 10}, payload, g_now, out);
    CHECK(out.size() == 1);
}

static void testMailbox() {
    Mailbox<int> m;
    CHECK(!m.take());
    CHECK(!m.put(1));
    CHECK(m.put(2));  // replaced an unconsumed value
    CHECK(m.take() == 2);
    CHECK(!m.take());
    std::thread t([&] { m.put(9); });
    CHECK(m.waitTake(std::chrono::seconds(5)) == 9);
    t.join();
    CHECK(!m.waitTake(std::chrono::milliseconds(1)));
}

static void testReplayWindow() {
    ReplayWindow w;
    CHECK(w.accept(10));
    CHECK(!w.accept(10));
    CHECK(w.accept(12));
    CHECK(w.accept(11));   // ordinary reordering inside the window
    CHECK(!w.accept(11));  // but not twice
    CHECK(w.accept(9));    // never seen, and still inside the window
    CHECK(!w.accept(9));
    CHECK(w.accept(100));
    CHECK(!w.accept(10));  // outside the window
    CHECK(w.accept(99));
    w.reset();
    CHECK(w.accept(3));
}

static void testCryptoRoundTrip() {
    CHECK(cryptoInit());
    KeyPair clientKeys, serverKeys;
    CHECK(generateKeyPair(clientKeys));
    CHECK(generateKeyPair(serverKeys));

    SessionKeys client, server;
    CHECK(deriveClientSessionKeys(client, clientKeys, serverKeys.publicKey, "123456"));
    CHECK(deriveServerSessionKeys(server, serverKeys, clientKeys.publicKey, "123456"));
    CHECK(client.tx == server.rx);
    CHECK(server.tx == client.rx);

    uint8_t plain[64];
    const size_t plainLen = buildControl(plain, 42, Ping{123456789});
    CHECK(plainLen > kPacketHeaderSize);
    uint8_t encrypted[96], decrypted[96];
    const size_t encryptedLen = encryptDatagram(encrypted, {plain, plainLen}, client.tx);
    CHECK(encryptedLen == plainLen + kAeadTagSize);
    const size_t decryptedLen = decryptDatagram(decrypted, {encrypted, encryptedLen}, server.rx);
    CHECK(decryptedLen == plainLen);
    CHECK(std::memcmp(decrypted, plain, plainLen) == 0);

    encrypted[encryptedLen - 1] ^= 1;
    CHECK(decryptDatagram(decrypted, {encrypted, encryptedLen}, server.rx) == 0);

    SessionKeys wrongPassword;
    CHECK(deriveServerSessionKeys(wrongPassword, serverKeys, clientKeys.publicKey, "654321"));
    CHECK(wrongPassword.rx != client.tx);

    KeyReply reply{serverKeys.publicKey, clientKeys.publicKey};
    uint8_t msg[96];
    ByteWriter w(msg);
    write(w, reply);
    CHECK(w.ok());
    ByteReader r({msg, w.size()});
    CHECK(r.get<uint8_t>() == static_cast<uint8_t>(ControlType::KeyReply));
    const KeyReply copy = readKeyReply(r);
    CHECK(r.ok());
    CHECK(copy.serverPublicKey == serverKeys.publicKey);
    CHECK(copy.clientPublicKey == clientKeys.publicKey);
}

static void testUdpLoopback() {
    UdpSocket a, b;
    CHECK(a.open(0));
    CHECK(b.open(47991));
    const auto to = Endpoint::resolve("127.0.0.1", 47991);
    CHECK(to.has_value());
    const uint8_t msg[] = {1, 2, 3, 4};
    CHECK(a.sendTo(*to, msg));
    uint8_t buf[64];
    Endpoint from;
    CHECK(b.recvFrom(from, buf, 1000) == 4);
    CHECK(buf[3] == 4);
    CHECK(b.sendTo(from, msg));  // reply to the ephemeral source port
    CHECK(a.recvFrom(from, buf, 1000) == 4);
    CHECK(from.port == 47991);
    const uint64_t t0 = nowUs();
    CHECK(a.recvFrom(from, buf, 20) == -1);  // timeout
    CHECK(nowUs() - t0 < 1'000'000);
}


static void testUvSocket() {
    // Loopback echo through the threaded libuv transport, including a
    // cross-thread send and a clean close.
    std::atomic<int> echoReceived{0};
    std::atomic<int> housekeepingTicks{0};
    UvSocket server;
    server.setHousekeeping([&] { ++housekeepingTicks; }, 2);
    Endpoint clientEp;
    std::mutex epMutex;
    CHECK(server.open(47992, [&](const Endpoint& from, const uint8_t* data, size_t size) {
        {
            std::lock_guard lk(epMutex);
            clientEp = from;
        }
        server.send(from, std::span<const uint8_t>(data, size));  // echo back
    }));
    UvSocket client;
    CHECK(client.open(0, [&](const Endpoint&, const uint8_t* data, size_t size) {
        if (size == 4 && data[3] == 4)
            ++echoReceived;
    }));
    const auto to = Endpoint::resolve("127.0.0.1", 47992);
    CHECK(to.has_value());
    const uint8_t msg[] = {1, 2, 3, 4};
    client.send(*to, msg);
    // Wait for both the echo and the first housekeeping tick: the first tick
    // fires one interval (2 ms) after the loop thread starts, while loopback
    // echo can complete faster than that - waiting only for the echo is a race.
    for (int i = 0; i < 100 && (echoReceived.load() == 0 || housekeepingTicks.load() == 0); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(echoReceived.load() >= 1);
    CHECK(housekeepingTicks.load() > 0);
    client.close();
    server.close();
    // Reopen after close: the session UI restarts transports on property edits.
    CHECK(client.open(0, [](const Endpoint&, const uint8_t*, size_t) {}));
    client.close();
}

static void testFeedbackRoundTrip() {
    Feedback in{500, 900, 25, 2, 111'000, 142'000};
    uint8_t msg[64];
    ByteWriter w(msg);
    write(w, in);
    CHECK(w.ok() && w.size() == 25);
    ByteReader r({msg, w.size()});
    CHECK(r.get<uint8_t>() == static_cast<uint8_t>(ControlType::Feedback));
    const Feedback out = readFeedback(r);
    CHECK(r.ok() && r.rest().empty());
    CHECK(out.windowMs == 500 && out.packetsReceived == 900 && out.packetsLost == 25);
    CHECK(out.framesLost == 2 && out.rttUs == 111'000 && out.latencyUs == 142'000);
}

static void testCursorRoundTrip()
{
    CursorPos in{12345, 54321, 1, static_cast<uint8_t>(CursorShape::IBeam)};
    uint8_t msg[16];
    ByteWriter w(msg);
    write(w, in);
    CHECK(w.ok() && w.size() == 7);
    ByteReader r({msg, w.size()});
    CHECK(r.get<uint8_t>() == static_cast<uint8_t>(ControlType::CursorPos));
    const CursorPos out = readCursorPos(r);
    CHECK(r.ok() && r.rest().empty());
    CHECK(out.x == 12345 && out.y == 54321 && out.visible == 1);
    CHECK(out.shape == static_cast<uint8_t>(CursorShape::IBeam));
}

static void testAdaptiveController() {
    AdaptiveConfig cfg;
    cfg.maxBitrate = 30'000'000;
    cfg.initialBitrate = 8'000'000;
    cfg.maxFps = 144;
    AdaptiveController c(cfg);
    CHECK(c.bitrate() == 8'000'000);
    CHECK(c.fps() == 144);

    uint64_t now = 10'000'000;
    const Feedback clean{500, 1000, 0, 0, 10'000, 20'000};
    for (int i = 0; i < 4; ++i)
        c.update(clean, now += 500'000);
    const uint64_t increased = c.bitrate();
    CHECK(increased > 8'000'000);

    const Feedback lossy{500, 900, 100, 2, 10'000, 20'000};
    c.update(lossy, now += 500'000);
    CHECK(c.bitrate() < increased);
    CHECK(c.fps() == 144);  // one bad window does not step the frame rate down
    c.update(lossy, now += 500'000);
    CHECK(c.fps() == 120);  // repeated unrecoverable frames are severe
    c.update(lossy, now += 5'000'000);
    CHECK(c.fps() == 90);

    AdaptiveController q(cfg);
    const uint64_t before = q.bitrate();
    q.update(Feedback{500, 1000, 0, 0, 100'000, 260'000}, now);
    CHECK(q.bitrate() < before);  // queueing latency alone is congestion
    const uint64_t reduced = q.bitrate();
    q.update(Feedback{500, 0, 0, 0, 100'000, 500'000}, now + 500'000);
    CHECK(q.bitrate() == reduced);  // too little traffic: static screen, hold
}

// ---------------------------------------------------------------------------
// Reliable layer: fragment loss, reordering and duplication must all still
// deliver the complete message exactly once.
// ---------------------------------------------------------------------------

struct Wire {
    // Captured fragments in flight; tests drop/reorder/duplicate at will.
    struct Frag {
        uint32_t id;
        uint16_t idx, count;
        std::vector<uint8_t> payload;
    };
    std::vector<Frag> frags;

    static void capture(void* self, uint32_t id, uint16_t idx, uint16_t count, std::span<const uint8_t> payload) {
        auto* w = static_cast<Wire*>(self);
        w->frags.push_back({id, idx, count, std::vector<uint8_t>(payload.begin(), payload.end())});
    }
};

static void drainTx(ReliableTx& tx, Wire& wire, uint64_t now) {
    tx.poll(now, 0, [&](uint32_t id, uint16_t idx, uint16_t count, std::span<const uint8_t> payload) {
        Wire::capture(&wire, id, idx, count, payload);
    });
}

static void testReliableSimpleRoundTrip() {
    ReliableTx tx;
    ReliableRx rx;
    std::vector<uint8_t> msg(3000);
    for (size_t i = 0; i < msg.size(); ++i)
        msg[i] = static_cast<uint8_t>(i * 7 + 1);
    CHECK(tx.queue(msg));
    Wire wire;
    drainTx(tx, wire, 0);
    CHECK(wire.frags.size() == 4);  // 3000 bytes / 960 -> 4 fragments

    std::optional<std::vector<uint8_t>> complete;
    for (const auto& f : wire.frags) {
        auto got = rx.onChunk(f.id, f.idx, f.count, f.payload, 0);
        if (got)
            complete = std::move(got);
    }
    CHECK(complete.has_value());
    CHECK(complete && *complete == msg);
    // Full bitmap ack frees the sender state.
    tx.onAck(wire.frags[0].id, ~0ull);
    CHECK(tx.inFlight() == 0);
}

static void testReliableLossReorderDuplicate() {
    ReliableTx tx;
    ReliableRx rx;
    std::vector<uint8_t> msg(5000, 0xAB);
    CHECK(tx.queue(msg));
    Wire wire;
    drainTx(tx, wire, 0);
    CHECK(wire.frags.size() == 6);

    std::optional<std::vector<uint8_t>> complete;
    auto feed = [&](const Wire::Frag& f) {
        if (auto got = rx.onChunk(f.id, f.idx, f.count, f.payload, 0))
            complete = std::move(got);
    };
    // Drop fragment 2, reverse the order, duplicate fragment 0.
    feed(wire.frags[5]);
    feed(wire.frags[4]);
    feed(wire.frags[3]);
    feed(wire.frags[1]);
    feed(wire.frags[0]);
    feed(wire.frags[0]);
    CHECK(!complete.has_value());

    // Bitmap reflects exactly what arrived.
    const uint64_t mask = rx.ackMask(wire.frags[0].id);
    CHECK((mask & (1ull << 2)) == 0);
    CHECK((mask & (1ull << 0)) != 0);

    // Sender retransmits what the ack says is missing; feeding fragment 2 completes it.
    tx.onAck(wire.frags[0].id, mask);
    Wire wire2;
    drainTx(tx, wire2, 1'000'000);
    CHECK(wire2.frags.size() == 1);
    CHECK(wire2.frags[0].idx == 2);
    feed(wire2.frags[0]);
    CHECK(complete.has_value());
    CHECK(complete && *complete == msg);

    // A duplicate of the completed message must not deliver twice.
    auto dupe = rx.onChunk(wire.frags[0].id, wire.frags[0].idx, wire.frags[0].count, wire.frags[0].payload, 0);
    CHECK(!dupe.has_value());
    // ...but its ack mask is still complete so retransmissions stop.
    CHECK(rx.ackMask(wire.frags[0].id) == ((1ull << 6) - 1));
}

static void testReliableCaps() {
    ReliableTx tx;
    std::vector<uint8_t> tooBig(kReliableMaxMessage + 1, 1);
    CHECK(!tx.queue(tooBig));
    std::vector<uint8_t> empty;
    CHECK(!tx.queue(empty));
    std::vector<uint8_t> ok(100, 1);
    for (int i = 0; i < 8; ++i)
        CHECK(tx.queue(ok));
    CHECK(!tx.queue(ok));  // in-flight cap reached

    ReliableTx tagged;
    std::vector<uint8_t> clipboard{1, 2, 3};
    std::vector<uint8_t> file{2, 4, 5};
    CHECK(tagged.queue(clipboard));
    CHECK(tagged.queue(file));
    tagged.discardPayloadTag(1);
    CHECK(tagged.inFlight() == 1);
    Wire wire;
    drainTx(tagged, wire, 0);
    CHECK(wire.frags.size() == 1);
    CHECK(wire.frags[0].payload == std::vector<uint8_t>({2, 4, 5}));
}

static void testReliableRxBounds() {
    ReliableRx rx;
    std::vector<uint8_t> oversize(kReliableFragPayload + 1, 1);
    CHECK(!rx.onChunk(42, 0, 1, oversize, 0));
    CHECK(rx.ackMask(42) == 0);

    std::vector<uint8_t> shortNonFinal(100, 2);
    CHECK(!rx.onChunk(43, 0, 2, shortNonFinal, 0));
    CHECK(rx.ackMask(43) == 0);

    std::vector<uint8_t> full(kReliableFragPayload, 3);
    std::vector<uint8_t> tail(10, 4);
    CHECK(!rx.onChunk(44, 0, 2, full, 0));
    auto complete = rx.onChunk(44, 1, 2, tail, 0);
    CHECK(complete.has_value());
    CHECK(complete && complete->size() == kReliableFragPayload + 10);
    CHECK(rx.ackMask(44) == 3);
}

static void testIdentitySignVerify() {
    uint8_t pk[32], sk[64];
    CHECK(generateIdentityKeyPair(pk, sk));
    const char* msg = "handshake transcript";
    uint8_t sig[64];
    CHECK(identitySign(sig, {reinterpret_cast<const uint8_t*>(msg), strlen(msg)}, sk));
    CHECK(identityVerify(sig, {reinterpret_cast<const uint8_t*>(msg), strlen(msg)}, pk));
    // Wrong message, wrong key, corrupted signature all fail.
    CHECK(!identityVerify(sig, {reinterpret_cast<const uint8_t*>("handshake transcripx"), strlen(msg)}, pk));
    uint8_t pk2[32], sk2[64];
    CHECK(generateIdentityKeyPair(pk2, sk2));
    CHECK(!identityVerify(sig, {reinterpret_cast<const uint8_t*>(msg), strlen(msg)}, pk2));
    sig[0] ^= 1;
    CHECK(!identityVerify(sig, {reinterpret_cast<const uint8_t*>(msg), strlen(msg)}, pk));
}

// Drives a NatProbe with scripted replies. The probe datagrams produced by
// poll() carry the cookies, so the helper extracts them to craft replies.
struct NatProbeHarness {
    NatProbe probe;
    Endpoint master;
    uint8_t cookieA[4] = {}, cookieB[4] = {};
    Endpoint destA, destB;

    explicit NatProbeHarness(uint64_t t0) {
        master = *Endpoint::resolve("10.0.0.1", relay::kDefaultPort);
        probe.start(master, t0);
        Endpoint dest[2];
        uint8_t out[2][relay::kNatProbeSize];
        CHECK(probe.poll(t0, dest, out) == 2);
        destA = dest[0];
        destB = dest[1];
        std::memcpy(cookieA, out[0] + 5, 4);
        std::memcpy(cookieB, out[1] + 5, 4);
        CHECK(destA.port == master.port);
        CHECK(destB.port == master.port + relay::kNatProbePortOffset);
    }

    void reply(uint8_t cookie[4], const Endpoint& from, uint8_t observedIpByte, uint16_t observedPort) {
        uint8_t ip[4] = {1, 2, 3, observedIpByte};
        uint8_t port[2] = {static_cast<uint8_t>(observedPort >> 8), static_cast<uint8_t>(observedPort & 0xff)};
        uint8_t msg[16];
        const size_t n = relay::writeNatReply(msg, cookie, ip, port);
        CHECK(probe.feed(from, msg, n));
    }
};

static void testNatProbeClassification() {
    constexpr uint64_t t0 = 10'000'000;

    // Symmetric: endpoint-dependent mapping detected as soon as both replies are in.
    {
        NatProbeHarness h(t0);
        h.reply(h.cookieA, h.destA, 4, 5000);
        h.reply(h.cookieB, h.destB, 4, 6000);
        Endpoint dest[2];
        uint8_t out[2][relay::kNatProbeSize];
        h.probe.poll(t0 + 100'000, dest, out);
        CHECK(h.probe.done());
        CHECK(h.probe.type() == NatType::Symmetric);
    }

    // Full cone: same mapping plus the unsolicited copy from the secondary socket.
    {
        NatProbeHarness h(t0);
        Endpoint secondary = *Endpoint::resolve("10.0.0.1", relay::kDefaultPort + relay::kNatProbePortOffset);
        h.reply(h.cookieA, h.destA, 4, 5000);
        h.reply(h.cookieB, h.destB, 4, 5000);
        h.reply(h.cookieA, secondary, 4, 5000);  // the filtering-test copy
        Endpoint dest[2];
        uint8_t out[2][relay::kNatProbeSize];
        h.probe.poll(t0 + 100'000, dest, out);
        CHECK(h.probe.done());
        CHECK(h.probe.type() == NatType::FullCone);
    }

    // Restricted cone: same mapping, no copy, classification waits out the window.
    {
        NatProbeHarness h(t0);
        h.reply(h.cookieA, h.destA, 4, 5000);
        h.reply(h.cookieB, h.destB, 4, 5000);
        Endpoint dest[2];
        uint8_t out[2][relay::kNatProbeSize];
        h.probe.poll(t0 + 1'100'000, dest, out);   // round 2
        h.probe.poll(t0 + 2'200'000, dest, out);   // round 3
        h.probe.poll(t0 + 2'600'000, dest, out);   // window not closed yet
        CHECK(!h.probe.done());
        h.probe.poll(t0 + 4'000'000, dest, out);   // 1.5 s after round 3
        CHECK(h.probe.done());
        CHECK(h.probe.type() == NatType::RestrictedCone);
    }

    // No replies at all: unknown - old master or blocked UDP, never a wrong verdict.
    {
        NatProbeHarness h(t0);
        Endpoint dest[2];
        uint8_t out[2][relay::kNatProbeSize];
        h.probe.poll(t0 + 1'100'000, dest, out);
        h.probe.poll(t0 + 2'200'000, dest, out);
        h.probe.poll(t0 + 4'000'000, dest, out);
        CHECK(h.probe.done());
        CHECK(h.probe.type() == NatType::Unknown);
    }
}

static void testKeyReplySignatureRoundTrip() {
    KeyPair serverKeys, clientKeys;
    CHECK(generateKeyPair(serverKeys));
    CHECK(generateKeyPair(clientKeys));
    uint8_t pk[32], sk[64];
    CHECK(generateIdentityKeyPair(pk, sk));

    KeyReply reply{serverKeys.publicKey, clientKeys.publicKey};
    uint8_t transcript[kHandshakeTranscriptSize];
    buildHandshakeTranscript(transcript, reply);
    reply.hasSignature = identitySign(reply.signature.data(), {transcript, sizeof(transcript)}, sk);
    CHECK(reply.hasSignature);

    uint8_t msg[256];
    ByteWriter w(msg);
    write(w, reply);
    CHECK(w.ok());
    CHECK(w.size() == 1 + 2 * kHandshakeKeySize + 1 + kHandshakeSignatureSize);
    ByteReader r({msg, w.size()});
    CHECK(r.get<uint8_t>() == static_cast<uint8_t>(ControlType::KeyReply));
    const KeyReply copy = readKeyReply(r);
    CHECK(r.ok());
    CHECK(r.rest().empty());
    CHECK(copy.hasSignature);
    CHECK(copy.version == kProtocolVersion);
    CHECK(identityVerify(copy.signature.data(), {transcript, sizeof(transcript)}, pk));

    // An unsigned reply parses with hasSignature false.
    KeyReply unsignedReply{serverKeys.publicKey, clientKeys.publicKey};
    ByteWriter w2(msg);
    write(w2, unsignedReply);
    ByteReader r2({msg, w2.size()});
    r2.get<uint8_t>();
    const KeyReply copy2 = readKeyReply(r2);
    CHECK(r2.ok() && r2.rest().empty());
    CHECK(!copy2.hasSignature);
    CHECK(copy2.version == kProtocolVersion);
}

static void testHelloRoundTrip() {
    Hello in;
    in.flags = kHelloRequestKeyFrame | kHelloHasLastFrame | kHelloHasKey | kHelloHasCodecCaps | kHelloHasNatType |
               kHelloHasVersion;
    in.lastFrameId = 123456;
    for (size_t i = 0; i < in.publicKey.size(); ++i)
        in.publicKey[i] = static_cast<uint8_t>(i + 1);
    in.codecCaps = kCodecCapH264 | kCodecCapHevc;
    in.natType = 3;
    in.version = kProtocolVersion;
    uint8_t msg[64];
    ByteWriter w(msg);
    write(w, in);
    CHECK(w.ok());
    CHECK(w.size() == 1 + 1 + 4 + kHandshakeKeySize + 1 + 1 + 1);
    ByteReader r({msg, w.size()});
    CHECK(r.get<uint8_t>() == static_cast<uint8_t>(ControlType::Hello));
    const Hello out = readHello(r);
    CHECK(r.ok() && r.rest().empty());
    CHECK(out.flags == in.flags);
    CHECK(out.lastFrameId == in.lastFrameId);
    CHECK(out.publicKey == in.publicKey);
    CHECK(out.codecCaps == in.codecCaps);
    CHECK(out.natType == in.natType);
    CHECK(out.version == kProtocolVersion);
}

static void testKnownHosts() {
    std::array<uint8_t, 32> a{}, b{};
    a[0] = 1;
    b[0] = 2;
    std::optional<std::array<uint8_t, 32>> expected;

    CHECK(decideHostKey(std::nullopt, std::nullopt, expected) == HostKeyDecision::Unverified);
    CHECK(!expected);
    CHECK(decideHostKey(std::nullopt, a, expected) == HostKeyDecision::Verify);
    CHECK(expected && *expected == a);
    CHECK(decideHostKey(a, std::nullopt, expected) == HostKeyDecision::Verify);
    CHECK(expected && *expected == a);
    CHECK(decideHostKey(a, b, expected) == HostKeyDecision::Refuse);

    const auto path = (std::filesystem::temp_directory_path() / "remoteflash_known_hosts_test").string();
    std::filesystem::remove(path);
    saveHostKeyPin(path, "123456789", a);
    auto loaded = loadHostKeyPin(path, "123456789");
    CHECK(loaded && *loaded == a);
    saveHostKeyPin(path, "123456789", b);
    loaded = loadHostKeyPin(path, "123456789");
    CHECK(loaded && *loaded == b);
    std::ifstream in(path);
    int lines = 0;
    std::string line;
    while (std::getline(in, line))
        ++lines;
    in.close();
    CHECK(lines == 1);
    std::filesystem::remove(path);
}

static void testAuthLimiter() {
    AuthLimiter limiter;
    constexpr uint32_t ip = 0x7f000001;
    constexpr uint64_t t0 = 1'000'000;
    for (int i = 0; i < 4; ++i) {
        CHECK(limiter.onFailure(ip, t0 + i) == 0);
        CHECK(!limiter.blocked(ip, t0 + i + 1));
    }
    CHECK(limiter.onFailure(ip, t0 + 10) == 1);
    CHECK(limiter.blocked(ip, t0 + 999'999));
    CHECK(!limiter.blocked(ip, t0 + 1'000'010));

    uint32_t seen[8] = {};
    for (int i = 5; i < 35; ++i) {
        const uint32_t secs = limiter.onFailure(ip, t0 + 2'000'000 + i);
        if (i == 5) seen[0] = secs;
        if (i == 9) seen[1] = secs;
        if (i == 14) seen[2] = secs;
        if (i == 19) seen[3] = secs;
        if (i == 24) seen[4] = secs;
        if (i == 29) seen[5] = secs;
        if (i == 34) seen[6] = secs;
    }
    CHECK(seen[0] == 1 && seen[1] == 2 && seen[2] == 4 && seen[3] == 8);
    CHECK(seen[4] == 16 && seen[5] == 30 && seen[6] == 30);

    limiter.onSuccess(ip);
    CHECK(!limiter.blocked(ip, t0 + 3'000'000));
    CHECK(limiter.onFailure(ip, t0 + 3'000'001) == 0);

    AuthLimiter decay;
    for (int i = 0; i < 4; ++i)
        CHECK(decay.onFailure(ip, t0 + i) == 0);
    CHECK(decay.onFailure(ip, t0 + 10ull * 60 * 1'000'000 + 10) == 0);
    CHECK(!decay.blocked(ip, t0 + 10ull * 60 * 1'000'000 + 11));

    AuthLimiter other;
    for (int i = 0; i < 5; ++i)
        other.onFailure(ip, t0 + i);
    CHECK(other.blocked(ip, t0 + 10));
    CHECK(!other.blocked(ip + 1, t0 + 10));

    AuthLimiter evict;
    constexpr uint32_t oldestIp = 1000;
    for (int i = 0; i < 4; ++i)
        CHECK(evict.onFailure(oldestIp, t0 + i) == 0);
    for (uint32_t x = 1; x <= 255; ++x)
        CHECK(evict.onFailure(1000 + x, t0 + 1'000'000 + x) == 0);
    CHECK(evict.onFailure(2000, t0 + 2'000'000) == 0);  // insert #257 evicts oldestIp
    CHECK(evict.onFailure(oldestIp, t0 + 3'000'000) == 0);  // would block if its 4 failures survived
    CHECK(!evict.blocked(oldestIp, t0 + 3'000'001));

    AuthLimiter hello;
    for (int i = 0; i < 10; ++i)
        CHECK(hello.allowHello(ip, t0 + i));
    CHECK(!hello.allowHello(ip, t0 + 10));
    CHECK(hello.allowHello(ip, t0 + 1'000'000));
    CHECK(hello.allowHello(ip + 1, t0 + 1'000'000));

    AuthLimiter blockedHello;
    for (int i = 0; i < 5; ++i)
        blockedHello.onFailure(ip, t0 + i);
    CHECK(!blockedHello.allowHello(ip, t0 + 10));
    CHECK(blockedHello.allowHello(ip, t0 + 1'000'010));
}



int main() {
    testHeaderRoundTrip();
    testPacketizeSizes();
    testInOrder();
    testReorderedAndDuplicateFragments();
    testWaitsForKeyFrame();
    testLossThenRecovery();
    testDeadlineLossAndNacks();
    testInterleavedFrames();
    testNacksDoNotRaceSerialization();
    testRejectsMalformed();
    testMailbox();
    testReplayWindow();
    testCryptoRoundTrip();
    testFeedbackRoundTrip();
    testCursorRoundTrip();
    testAdaptiveController();
    testUdpLoopback();
    testUvSocket();
    testReliableSimpleRoundTrip();
    testReliableLossReorderDuplicate();
    testReliableCaps();
    testReliableRxBounds();
    testIdentitySignVerify();
    testNatProbeClassification();
    testKeyReplySignatureRoundTrip();
    testHelloRoundTrip();
    testKnownHosts();
    testAuthLimiter();
    if (g_failures == 0)
        std::printf("all core tests passed\n");
    return g_failures == 0 ? 0 : 1;
}
