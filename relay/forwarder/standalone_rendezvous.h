#pragma once

#include "binding_store.h"
#include "common.h"

#include <array>
#include <chrono>
#include <map>
#include <string>
#include <vector>

namespace relayd {

class StandaloneRendezvous {
public:
    using Clock = std::chrono::steady_clock;

    struct Peer {
        sockaddr_in address{};
        TcpStream* stream = nullptr;
    };

    struct Record {
        Peer peer{};
        std::array<uint8_t, remoteflash::relay::kLookupReplyOkMacSize> bytes{};
        size_t size = 0;
    };

    bool open(const std::filesystem::path& path, std::string accessKey, uint32_t advertisedIp, uint16_t advertisedPort,
              bool relayOnly);
    static bool forget(const std::filesystem::path& path, const std::string& id);
    bool allowRequest(const sockaddr_in& sender);
    std::vector<Record> request(const Peer& sender, const uint8_t* data, size_t size);
    bool validateBind(const uint8_t* data, size_t size, const Peer& sender, bool established) const;
    void consumeToken(const uint8_t* token);
    void closed(TcpStream& stream);
    void sweep();

private:
    struct Presence {
        Peer peer;
        Clock::time_point updated;
    };
    using Token = std::array<uint8_t, remoteflash::relay::kTokenSize>;
    struct Pending {
        Clock::time_point expires;
        Peer host;
        Peer client;
    };
    struct Rate {
        Clock::time_point start;
        unsigned used = 0;
    };

    BindingStore bindings_;
    std::string accessKey_;
    std::string tokenSecret_;
    uint32_t advertisedIp_ = 0;
    uint16_t advertisedPort_ = 0;
    bool relayOnly_ = false;
    std::map<std::string, Presence> udp_;
    std::map<std::string, Presence> tcp_;
    std::map<TcpStream*, std::string> idsByStream_;
    std::map<std::array<uint8_t, 32>, uint64_t> replay_;
    std::map<Token, Pending> pending_;
    std::map<uint32_t, Rate> rates_;
    Rate totalRate_{};
};

}  // namespace relayd
