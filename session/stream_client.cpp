#include "stream_client.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

#include "remoteflash/log.h"
#include "remoteflash/crypto.h"
#include "remoteflash/protocol.h"
#include "remoteflash/relay_protocol.h"

namespace remoteflash {

bool StreamClient::start(const std::string& host, uint16_t port, std::string password,
                         const std::string& relay, const std::string& id, bool forceRelay) {
    forceRelay_ = forceRelay;
    stop();
    idMode_ = !id.empty();
    deviceId_ = id;
    if (password.empty() || !cryptoInit()) {
        remoteflash::log::error("client: missing password or crypto/socket initialization failed\n");
        return false;
    }
    // ID mode rendezvous purely through the relay; there is no direct address.
    std::optional<Endpoint> ep;
    if (!idMode_) {
        ep = Endpoint::resolve(host, port);
        if (!ep) {
            remoteflash::log::error("client: cannot resolve %s:%u\n", host.c_str(), port);
            return false;
        }
        if (ep->ip == 0xFFFFFFFFu) {
            remoteflash::log::error("client: broadcast discovery was removed; specify a host address\n");
            return false;
        }
    }
    relayEnabled_ = false;
    if (!relay.empty()) {
        std::string relayHost = relay;
        uint16_t relayPort = remoteflash::relay::kDefaultPort;
        if (const auto colon = relayHost.rfind(':'); colon != std::string::npos) {
            relayPort = static_cast<uint16_t>(std::atoi(relayHost.c_str() + colon + 1));
            relayHost.resize(colon);
        }
        const auto rep = Endpoint::resolve(relayHost, relayPort);
        if (!rep) {
            remoteflash::log::error("client: cannot resolve master %s\n", relay.c_str());
            return false;
        }
        relayEp_ = *rep;
        relayEnabled_ = true;
    }
    if (forceRelay_ && !relayEnabled_) {
        remoteflash::log::error("client: forced relay mode requires a discovery server\n");
        return false;
    }
    if (idMode_ && !relayEnabled_) {
        remoteflash::log::error("client: connecting by device id requires a discovery server\n");
        return false;
    }
    host_ = ep.value_or(Endpoint{});
    password_ = std::move(password);
    run_ = true;
    net_ = std::thread(&StreamClient::netLoop, this);
    return true;
}

void StreamClient::setStateDir(std::string dir) {
    stateDir_ = std::move(dir);
}

void StreamClient::stop() {
    if (!run_.exchange(false))
        return;
    queueCv_.notify_all();
    net_.join();
    sock_.close();
    queue_.clear();
}

bool StreamClient::popCompressedFrame(CompleteFrame& out, int timeoutMs) {
    std::unique_lock lk(queueMutex_);
    queueCv_.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return !queue_.empty() || !run_; });
    if (!run_ || queue_.empty())
        return false;
    out = std::move(queue_.front());
    queue_.pop_front();
    return true;
}

void StreamClient::postMouseMove(float x, float y) {
    InputEvent e;
    e.type = InputType::MouseMove;
    e.x = static_cast<uint16_t>(std::clamp(x, 0.0f, 1.0f) * 65535.0f);
    e.y = static_cast<uint16_t>(std::clamp(y, 0.0f, 1.0f) * 65535.0f);
    std::lock_guard lk(inputMutex_);
    inputIn_.push_back(e);
}

void StreamClient::postMouseButton(int button, bool down, float x, float y) {
    InputEvent e;
    e.type = InputType::MouseButton;
    e.x = static_cast<uint16_t>(std::clamp(x, 0.0f, 1.0f) * 65535.0f);
    e.y = static_cast<uint16_t>(std::clamp(y, 0.0f, 1.0f) * 65535.0f);
    e.button = static_cast<uint8_t>(button);
    e.down = down ? 1 : 0;
    std::lock_guard lk(inputMutex_);
    inputIn_.push_back(e);
}

void StreamClient::postWheel(int deltaY) {
    InputEvent e;
    e.type = InputType::Wheel;
    e.wheel = static_cast<int16_t>(std::clamp(deltaY, -1200, 1200));
    std::lock_guard lk(inputMutex_);
    inputIn_.push_back(e);
}

void StreamClient::postKey(int scan, bool down) {
    InputEvent e;
    e.type = InputType::Key;
    e.scan = static_cast<uint16_t>(scan);
    e.down = down ? 1 : 0;
    std::lock_guard lk(inputMutex_);
    inputIn_.push_back(e);
}

void StreamClient::postClipboardText(std::string text) {
    if (text.empty() || text.size() > kClipboardMaxBytes)
        return;
    {
        std::lock_guard lk(cfgMutex_);
        if (!cfgClipboard_)
            return;  // user disabled clipboard sync for this session
    }
    std::lock_guard lk(clipMutex_);
    if (clipOut_.empty() || clipOut_.back() != text)
        clipOut_.push_back(std::move(text));
    while (clipOut_.size() > 4)
        clipOut_.pop_front();
}

void StreamClient::postText(const std::string& utf8) {
    if (utf8.empty() || utf8.size() > 1024)
        return;
    std::lock_guard lk(clipMutex_);
    textOut_.push_back(utf8);
    while (textOut_.size() > 16)
        textOut_.pop_front();  // typing faster than the wire: stale keystrokes are worthless
}

void StreamClient::setSessionConfig(uint32_t bitrateCapMbps, int fpsCap, bool clipboardSync) {
    std::lock_guard lk(cfgMutex_);
    cfgBitrateMbps_ = bitrateCapMbps;
    cfgFps_ = fpsCap;
    cfgClipboard_ = clipboardSync;
    ++cfgGeneration_;
}

void StreamClient::setCodecCaps(uint8_t caps) {
    codecCaps_.store(caps);
}

void StreamClient::sendFile(std::string path) {
    std::lock_guard lk(fileMutex_);
    fileQueue_.push_back(std::move(path));
    fileQueueCount.store(static_cast<uint32_t>(fileQueue_.size()));
}

std::string StreamClient::currentFileName() {
    std::lock_guard lk(fileMutex_);
    return fileActiveName_;
}

std::optional<std::string> StreamClient::fetchClipboardText() {
    std::lock_guard lk(clipMutex_);
    auto out = std::move(clipIn_);
    clipIn_.reset();
    return out;
}

}  // namespace remoteflash
