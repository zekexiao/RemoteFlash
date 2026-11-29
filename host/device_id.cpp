#include "device_id.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

#include <windows.h>

#include "remoteflash/crypto.h"
#include "remoteflash/relay_protocol.h"

using namespace remoteflash;

std::string deviceIdPath() {
    const char* appdata = std::getenv("APPDATA");
    if (!appdata)
        return {};
    return std::string(appdata) + "\\remoteflash\\device.id";
}

static std::string identityKeyPath() {
    const char* appdata = std::getenv("APPDATA");
    if (!appdata)
        return {};
    return std::string(appdata) + "\\remoteflash\\identity.key";
}

bool loadOrCreateIdentityKey(uint8_t pk[32], uint8_t sk[64]) {
    const std::string path = identityKeyPath();
    if (path.empty())
        return false;
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        if (ec)
            return false;
        if (FILE* f = std::fopen(path.c_str(), "rb")) {
            uint8_t buf[96];
            const size_t n = std::fread(buf, 1, sizeof(buf), f);
            std::fclose(f);
            if (n != sizeof(buf))
                return false;
            std::memcpy(pk, buf, 32);
            std::memcpy(sk, buf + 32, 64);
            uint8_t signature[kIdentitySignatureSize];
            constexpr uint8_t validationMessage[] = {'r', 'e', 'm', 'o', 't', 'e', 'f', 'l', 'a', 's', 'h'};
            return identitySign(signature, validationMessage, sk) &&
                   identityVerify(signature, validationMessage, pk);
        }
        return false;
    }
    if (!generateIdentityKeyPair(pk, sk))
        return false;
    const std::string dir = path.substr(0, path.find_last_of("\\"));
    std::filesystem::create_directories(dir, ec);
    if (ec)
        return false;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    uint8_t buf[96];
    std::memcpy(buf, pk, 32);
    std::memcpy(buf + 32, sk, 64);
    out.write(reinterpret_cast<const char*>(buf), sizeof(buf));
    out.close();
    return static_cast<bool>(out);
}

std::string generateDeviceId() {
    // 9 digits, never starting with 0, so every value is exactly kIdSize long.
    std::string id(remoteflash::relay::kIdSize, '0');
    id[0] = static_cast<char>('1' + cryptoRandomUniform(9));
    for (size_t i = 1; i < remoteflash::relay::kIdSize; ++i)
        id[i] = static_cast<char>('0' + cryptoRandomUniform(10));
    return id;
}

bool persistDeviceId(const std::string& id) {
    const std::string path = deviceIdPath();
    if (path.empty())
        return false;
    const std::string dir = path.substr(0, path.find_last_of("\\"));
    CreateDirectoryA(dir.c_str(), nullptr);
    if (FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(id.data(), 1, id.size(), f);
        std::fclose(f);
        return true;
    }
    return false;
}

std::string loadOrCreateDeviceId() {
    const std::string path = deviceIdPath();
    if (!path.empty()) {
        if (FILE* f = std::fopen(path.c_str(), "rb")) {
            char buf[32] = {};
            const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
            std::fclose(f);
            if (n >= remoteflash::relay::kIdSize && remoteflash::relay::validId(buf))
                return std::string(buf, remoteflash::relay::kIdSize);
        }
    }
    std::string id = generateDeviceId();
    persistDeviceId(id);
    return id;
}

// Clipboard sync shared between the clipboard thread (which owns all user32
// clipboard interaction) and the network thread (which owns the reliable
// transport). Texts on the wire are UTF-8; lastKnown echoes are suppressed by
// content comparison, which covers both directions with one mechanism.

