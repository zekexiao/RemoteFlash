#pragma once

#include <remoteflash/relay_protocol.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

namespace relayd {

using IdentityKey = std::array<uint8_t, remoteflash::relay::kIdentityKeySize>;

class BindingStore {
public:
    ~BindingStore();
    BindingStore() = default;
    BindingStore(const BindingStore&) = delete;
    BindingStore& operator=(const BindingStore&) = delete;

    bool open(const std::filesystem::path& path);
    const IdentityKey* find(const std::string& id) const;
    bool add(const std::string& id, const IdentityKey& key);
    bool forget(const std::string& id);

private:
    bool save(const std::map<std::string, IdentityKey>& bindings);

    std::filesystem::path path_;
    std::intptr_t lock_ = -1;
    std::map<std::string, IdentityKey> bindings_;
};

}  // namespace relayd
