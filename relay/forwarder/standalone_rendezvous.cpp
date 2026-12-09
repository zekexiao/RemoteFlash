#include "standalone_rendezvous.h"

#include <remoteflash/relay_auth.h>

#include <cstring>
#include <utility>

namespace relayd {
namespace {

namespace wire = remoteflash::relay;
using namespace std::chrono_literals;

constexpr auto kRegistrationTtl = 35s;
constexpr auto kUdpCollisionWindow = 10s;
constexpr auto kPendingTtl = 30s;
constexpr size_t kMaxPending = 8192;
constexpr size_t kMaxReplay = 131072;
constexpr size_t kMaxRateSources = 16384;

bool sameEndpoint(const sockaddr_in& a, const sockaddr_in& b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

}  // namespace

bool StandaloneRendezvous::open(const std::filesystem::path& path, std::string accessKey, uint32_t advertisedIp,
                                uint16_t advertisedPort, bool relayOnly) {
    tokenSecret_.resize(32);
    if (sodium_init() < 0 || accessKey.empty() ||
        !randomBytes(reinterpret_cast<uint8_t*>(tokenSecret_.data()), tokenSecret_.size()) || !bindings_.open(path))
        return false;
    accessKey_ = std::move(accessKey);
    advertisedIp_ = advertisedIp;
    advertisedPort_ = htons(advertisedPort);
    relayOnly_ = relayOnly;
    return true;
}

bool StandaloneRendezvous::forget(const std::filesystem::path& path, const std::string& id) {
    BindingStore store;
    return id.size() == wire::kIdSize && wire::validId(id.data()) && sodium_init() >= 0 && store.open(path) &&
           store.forget(id);
}

bool StandaloneRendezvous::allowRequest(const sockaddr_in& sender) {
    const auto now = Clock::now();
    const auto charge = [now](Rate& rate, unsigned max) {
        if (now - rate.start >= 1s)
            rate = {now, 0};
        if (rate.used >= max)
            return false;
        ++rate.used;
        return true;
    };
    if (!charge(totalRate_, 2048))
        return false;
    auto source = rates_.find(sender.sin_addr.s_addr);
    if (source == rates_.end()) {
        if (rates_.size() >= kMaxRateSources)
            return false;
        source = rates_.emplace(sender.sin_addr.s_addr, Rate{}).first;
    }
    return charge(source->second, 64);
}

std::vector<StandaloneRendezvous::Record> StandaloneRendezvous::request(const Peer& sender, const uint8_t* data,
                                                                        size_t size) {
    if (!allowRequest(sender.address) || size < wire::kHeaderSize || !wire::isControl(data, size))
        return {};
    const auto type = static_cast<wire::Type>(data[4]);
    const bool registration = type == wire::Type::Register;
    if (!registration && type != wire::Type::LookupId)
        return {};
    const auto baseSize = registration ? wire::kRegisterSize : wire::kLookupIdSize;
    Record reply{sender};
    const auto respond = [&](wire::Status status) -> std::vector<Record> {
        reply.size = registration ? wire::writeRegisterAck(reply.bytes.data(), status)
                                  : wire::writeLookupReply(reply.bytes.data(), status);
        return {reply};
    };
    if (size < baseSize || !wire::validId(reinterpret_cast<const char*>(data + wire::kHeaderSize)) ||
        (registration && sodium_is_zero(data + wire::kHeaderSize + wire::kIdSize, wire::kIdentityKeySize)))
        return {};
    wire::AuthInfo auth;
    if (size != baseSize + wire::kAccessKeyAuthSize ||
        !wire::verifyAuth(data, size, baseSize, accessKey_, nullptr, auth) || auth.mode != wire::AuthMode::AccessKey)
        return respond(wire::Status::Unauthorized);
    std::array<uint8_t, crypto_hash_sha256_BYTES> hash{};
    crypto_hash_sha256(hash.data(), data, size);
    if (replay_.size() >= kMaxReplay || !replay_.emplace(hash, auth.timestamp + wire::kAuthTimestampSkewSec).second)
        return {};

    const auto now = Clock::now();
    const std::string id(reinterpret_cast<const char*>(data + wire::kHeaderSize), wire::kIdSize);
    auto& registry = sender.stream ? tcp_ : udp_;
    const auto present = registry.find(id);
    const auto* saved = bindings_.find(id);
    if (registration) {
        IdentityKey key{};
        std::memcpy(key.data(), data + wire::kHeaderSize + wire::kIdSize, key.size());
        if (saved && *saved != key)
            return respond(wire::Status::IdMismatch);
        if (sender.stream) {
            const auto owner = idsByStream_.find(sender.stream);
            if (owner != idsByStream_.end() && owner->second != id)
                return respond(wire::Status::IdCollision);
            if (present != registry.end() && present->second.peer.stream != sender.stream &&
                !present->second.peer.stream->closing && now - present->second.updated < kRegistrationTtl)
                return respond(wire::Status::IdCollision);
        } else if (present != registry.end() && now - present->second.updated < kUdpCollisionWindow &&
                   !sameEndpoint(present->second.peer.address, sender.address)) {
            return respond(wire::Status::IdCollision);
        }
        if (!saved && !bindings_.add(id, key))
            return respond(wire::Status::NoForwarder);
        if (sender.stream)
            idsByStream_.insert_or_assign(sender.stream, id);
        registry.insert_or_assign(id, Presence{sender, now});
        return respond(wire::Status::Ok);
    }
    if (!saved || present == registry.end() || now - present->second.updated >= kRegistrationTtl ||
        (sender.stream && present->second.peer.stream->closing))
        return respond(wire::Status::NotFound);
    if (pending_.size() >= kMaxPending)
        return respond(wire::Status::NoForwarder);
    const auto& host = present->second.peer;
    Token token{};
    if (!randomBytes(token.data(), token.size()) ||
        !pending_.emplace(token, Pending{now + kPendingTtl, host, sender}).second)
        return respond(wire::Status::NoForwarder);
    uint8_t mac[wire::kRelayTokenMacSize];
    wire::buildTokenMac(mac, token.data(), tokenSecret_);
    const auto* ip = reinterpret_cast<const uint8_t*>(&advertisedIp_);
    const auto* port = reinterpret_cast<const uint8_t*>(&advertisedPort_);
    reply.size = wire::writeLookupReplyOk(reply.bytes.data(), token.data(), ip, port, saved->data(), mac);
    Record offer{host};
    offer.size = wire::writePairOffer(offer.bytes.data(), token.data(), ip, port, mac);
    if (sender.stream || relayOnly_)
        return {reply, offer};

    const auto info = [](const Peer& destination, const Peer& peer) {
        Record record{destination};
        record.size = wire::writePeerInfo(record.bytes.data(), reinterpret_cast<const uint8_t*>(&peer.address.sin_addr),
                                          reinterpret_cast<const uint8_t*>(&peer.address.sin_port));
        return record;
    };
    return {reply, offer, info(host, sender), info(sender, host)};
}

bool StandaloneRendezvous::validateBind(const uint8_t* data, size_t size, const Peer& sender, bool established) const {
    if (size != wire::kBindMacSize)
        return false;
    Token token;
    std::memcpy(token.data(), data + wire::kHeaderSize, token.size());
    if (!established) {
        const auto it = pending_.find(token);
        if (it == pending_.end() || Clock::now() >= it->second.expires ||
            (it->second.client.stream != nullptr) != (sender.stream != nullptr))
            return false;
        if (!sender.stream && !sameEndpoint(sender.address, it->second.host.address) &&
            !sameEndpoint(sender.address, it->second.client.address))
            return false;
    }
    return wire::verifyTokenMac(token.data(), data + wire::kHeaderSize + token.size(), tokenSecret_);
}

void StandaloneRendezvous::consumeToken(const uint8_t* raw) {
    Token token;
    std::memcpy(token.data(), raw, token.size());
    pending_.erase(token);
}

void StandaloneRendezvous::closed(TcpStream& stream) {
    const auto owner = idsByStream_.find(&stream);
    if (owner == idsByStream_.end())
        return;
    const auto entry = tcp_.find(owner->second);
    if (entry != tcp_.end() && entry->second.peer.stream == &stream)
        tcp_.erase(entry);
    idsByStream_.erase(owner);
}

void StandaloneRendezvous::sweep() {
    const auto now = Clock::now();
    const auto seconds = wire::authNowSec();
    std::erase_if(udp_, [now](const auto& entry) { return now - entry.second.updated >= kRegistrationTtl; });
    std::erase_if(tcp_, [now](const auto& entry) { return now - entry.second.updated >= kRegistrationTtl; });
    std::erase_if(replay_, [seconds](const auto& entry) { return seconds > entry.second; });
    std::erase_if(pending_, [now](const auto& entry) { return now >= entry.second.expires; });
    std::erase_if(rates_, [now](const auto& entry) { return now - entry.second.start >= 1s; });
}

}  // namespace relayd
