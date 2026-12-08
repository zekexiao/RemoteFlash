#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// TOFU pinning of host identity keys, one line per target in a known_hosts
// file ("<target> <hex key>"). Device-id connections look the key up at the
// master and use the pin to catch the key changing between sessions; direct IP
// connections have no master, so the first contact shows the fingerprint and
// the pin is what authenticates every later connection. In both cases a changed
// key means either a reinstalled host or a key compromise - the user decides
// which by knowing whether they reinstalled.
namespace remoteflash {

inline std::string hexKey(const uint8_t* key, size_t n) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out(n * 2, '0');
    for (size_t i = 0; i < n; ++i) {
        out[i * 2] = digits[key[i] >> 4];
        out[i * 2 + 1] = digits[key[i] & 15];
    }
    return out;
}

// Human-comparable fingerprint: the 32-byte key as eight groups of eight
// lowercase hex digits. The pin file stores the same key without the spaces.
inline std::string formatFingerprint(const std::array<uint8_t, 32>& key) {
    const std::string hex = hexKey(key.data(), key.size());
    std::string out;
    out.reserve(hex.size() + hex.size() / 8);
    for (size_t i = 0; i < hex.size(); i += 8) {
        if (i != 0)
            out.push_back(' ');
        out.append(hex, i, 8);
    }
    return out;
}

// Several client sessions in one process can pin hosts at the same time; the
// read-modify-write below must not lose another session's new entry.
inline std::mutex& knownHostsMutex() {
    static std::mutex m;
    return m;
}

inline std::optional<std::array<uint8_t, 32>> loadHostKeyPin(const std::string& path, const std::string& deviceId) {
    std::lock_guard lock(knownHostsMutex());
    if (path.empty())
        return std::nullopt;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() >= deviceId.size() + 1 + 64 && line.compare(0, deviceId.size(), deviceId) == 0 &&
            line[deviceId.size()] == ' ') {
            std::array<uint8_t, 32> key{};
            const std::string hex = line.substr(deviceId.size() + 1, 64);
            bool ok = true;
            for (size_t i = 0; i < 32 && ok; ++i) {
                unsigned v = 0;
                for (const char c : hex.substr(i * 2, 2)) {
                    if (c >= '0' && c <= '9')
                        v = v * 16 + static_cast<unsigned>(c - '0');
                    else if (c >= 'a' && c <= 'f')
                        v = v * 16 + static_cast<unsigned>(c - 'a' + 10);
                    else
                        ok = false;
                }
                key[i] = static_cast<uint8_t>(v);
            }
            if (ok)
                return key;
        }
    }
    return std::nullopt;
}

inline bool saveHostKeyPin(const std::string& path, const std::string& deviceId, const std::array<uint8_t, 32>& key) {
    if (path.empty())
        return false;
    std::lock_guard lock(knownHostsMutex());
    std::vector<std::string> lines;
    bool replaced = false;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) {
            if (line.size() >= deviceId.size() + 1 && line.compare(0, deviceId.size(), deviceId) == 0 &&
                line[deviceId.size()] == ' ') {
                if (!replaced) {
                    lines.push_back(deviceId + " " + hexKey(key.data(), key.size()));
                    replaced = true;
                }
                continue;
            }
            if (!line.empty())
                lines.push_back(line);
        }
    }
    if (!replaced)
        lines.push_back(deviceId + " " + hexKey(key.data(), key.size()));
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::ofstream out(path, std::ios::trunc);
    for (const auto& l : lines)
        out << l << "\n";
    return static_cast<bool>(out);
}

enum class HostKeyDecision { Unverified, Verify, Refuse };

// supplied is nullopt when the master carried no key (v1 reply or all-zero).
// A pin alone is still enough to demand a signature: refusing to verify just
// because the key supply was downgraded would make the pin worthless exactly
// in the attack it exists for.
inline HostKeyDecision decideHostKey(const std::optional<std::array<uint8_t, 32>>& pinned,
                                     const std::optional<std::array<uint8_t, 32>>& supplied,
                                     std::optional<std::array<uint8_t, 32>>& expected) {
    expected.reset();
    if (pinned && supplied && *pinned != *supplied)
        return HostKeyDecision::Refuse;
    if (supplied) {
        expected = *supplied;
        return HostKeyDecision::Verify;
    }
    if (pinned) {
        expected = *pinned;
        return HostKeyDecision::Verify;
    }
    return HostKeyDecision::Unverified;
}

}  // namespace remoteflash
