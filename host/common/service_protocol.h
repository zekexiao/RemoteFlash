#pragma once

#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

// Contract between remoteflash_service.exe (SYSTEM) and the control center.
// Deliberately plain C++ with no UI toolkit and no Windows headers so the
// service, the Avalonia control center and the portable host can share it.
//
// Transport: one byte-mode named-pipe connection per control center instance.
// Both directions are line based UTF-8 ending in '\n'.
//
// The portable control center (no service installed) speaks this same protocol
// to an in-process broker that owns a child host process, so this header is the
// single host-control contract for both modes.
//
// client -> service:
//   start port=47800 fps=0 bitrate=0 codec=auto chroma=auto monitor=0 adaptive=1
//         relay=host:port forceRelay=0 tempmode=0
//   (fps=0 / bitrate=0 / codec=auto / chroma=auto mean "no host override": the
//    host derives its ceiling from the display and encoder, and each client
//    sends what it actually wants over SessionConfig.)
//   stop
//   rotate
//   permanent <password>          (bare "permanent" clears it)
//   tempmode after-use|daily
//   account-pubkey                 (replies with the host ed25519 public key)
//   account-status                 (replies with account.id/account.cert/account.refresh)
//   account-cert <base64> <id> <refresh>
//                                   (writes account.cert/account.id/account.refresh;
//                                    the refresh token stays on the host, not in
//                                    the control center's settings)
//   account-clear                  (removes the account enrollment)
//   restart                        (stops and relaunches the host)
//
// service -> client:
//   every host stdout line verbatim (ordinary log lines and @event lines), plus
//   @event service starting|running|waiting-session|stopped|exited <code>|
//           failed <reason>|error <text>|account-pubkey <base64>|
//           account-status <id|-> <certExpiry|0> <refresh|->|
//           account-cert ok|account-clear ok
//
// A start that would launch the host is refused for a non-elevated sender
// (`error elevation-required`); the control center answers with a UAC helper.
// The permanent password is accepted only over this pipe; the service stores a
// machine-DPAPI-protected copy and hands it to the host on stdin, so it never
// appears on a command line.
namespace remoteflash::service {

inline constexpr wchar_t kServiceName[] = L"remoteflash";
inline constexpr wchar_t kServiceDisplayName[] = L"RemoteFlash Host Service";
inline constexpr const char* kPipeName = "remoteflash-service";
inline constexpr wchar_t kPipePath[] = L"\\\\.\\pipe\\remoteflash-service";
inline constexpr const char* kDefaultStateDir = "C:\\ProgramData\\remoteflash";

struct HostConfig {
    bool wanted = false;
    int port = 47800;
    int fps = 0;  // 0 = follow the display refresh; a positive value is a developer/policy cap
    int bitrateMbps = 0;  // 0 = no fixed host ceiling; clients choose their own
    std::string codec = "auto";   // auto, h264 or hevc
    std::string chroma = "auto";  // auto, 420, 444 or gray
    int monitor = 0;
    bool adaptive = true;
    std::string relay;
    std::string relayKey;
    bool forceRelay = false;
    int tempPasswordMode = 0;  // 0 after-use, 1 daily

    bool sameHostArgs(const HostConfig& o) const {
        return port == o.port && fps == o.fps && bitrateMbps == o.bitrateMbps && codec == o.codec &&
               chroma == o.chroma && monitor == o.monitor && adaptive == o.adaptive && relay == o.relay &&
               relayKey == o.relayKey && forceRelay == o.forceRelay && tempPasswordMode == o.tempPasswordMode;
    }
};

inline bool validHostConfig(const HostConfig& c) {
    return c.port > 0 && c.port <= 65535 && c.fps >= 0 && c.fps <= 1000 && c.bitrateMbps >= 0 &&
           c.bitrateMbps <= 1000 && c.monitor >= 0 && (c.codec == "auto" || c.codec == "hevc" || c.codec == "h264") &&
           (c.chroma == "auto" || c.chroma == "420" || c.chroma == "444" || c.chroma == "gray") &&
           c.tempPasswordMode >= 0 && c.tempPasswordMode <= 1 && (!c.forceRelay || !c.relay.empty());
}

inline std::string serializeStart(const HostConfig& c) {
    std::ostringstream out;
    out << "start port=" << c.port << " fps=" << c.fps << " bitrate=" << c.bitrateMbps << " codec=" << c.codec
        << " chroma=" << c.chroma << " monitor=" << c.monitor << " adaptive=" << (c.adaptive ? 1 : 0)
        << " relay=" << c.relay << " relayKey=" << c.relayKey << " forceRelay=" << (c.forceRelay ? 1 : 0)
        << " tempmode=" << c.tempPasswordMode;
    return out.str();
}

// Command-line arguments for remoteflash_host.exe. Both launch paths use this
// function - the service builds its CreateProcess command line from it and the
// portable broker builds its QProcess argument list - so the two modes cannot
// drift apart. stateDir is only set for the SYSTEM host (service mode).
inline std::vector<std::string> hostArgs(const HostConfig& c, const std::string& stateDir = {}) {
    std::vector<std::string> args;
    const auto add = [&args](const char* key, const std::string& value) {
        args.emplace_back(key);
        args.push_back(value);
    };
    add("--port", std::to_string(c.port));
    if (c.fps > 0)
        add("--fps", std::to_string(c.fps));
    if (c.bitrateMbps > 0)
        add("--bitrate", std::to_string(c.bitrateMbps));
    if (c.codec != "auto")
        add("--codec", c.codec);
    if (c.chroma != "auto")
        add("--chroma", c.chroma);
    add("--monitor", std::to_string(c.monitor));
    if (!c.adaptive)
        args.emplace_back("--no-adaptive");
    if (!c.relay.empty())
        add("--relay", c.relay);
    if (!c.relayKey.empty())
        add("--relay-key", c.relayKey);
    if (c.forceRelay)
        args.emplace_back("--force-relay");
    add("--temp-password-mode", c.tempPasswordMode ? "daily" : "after-use");
    if (!stateDir.empty())
        add("--state-dir", stateDir);
    return args;
}

inline std::vector<std::string> splitTokens(const std::string& line) {
    std::vector<std::string> tokens;
    size_t start = 0;
    while (start <= line.size()) {
        const size_t space = line.find(' ', start);
        if (space == std::string::npos) {
            tokens.push_back(line.substr(start));
            break;
        }
        tokens.push_back(line.substr(start, space - start));
        start = space + 1;
    }
    return tokens;
}

// Parses a start command; unknown or malformed assignments reject the whole
// command (a typo must not silently start the host with defaults).
inline bool parseStart(const std::string& line, HostConfig& out) {
    const std::vector<std::string> tokens = splitTokens(line);
    if (tokens.empty() || tokens[0] != "start")
        return false;
    HostConfig c;
    c.wanted = true;
    int seen = 0;
    for (size_t i = 1; i < tokens.size(); ++i) {
        const std::string& token = tokens[i];
        const size_t eq = token.find('=');
        if (eq == std::string::npos)
            return false;
        const std::string key = token.substr(0, eq);
        const std::string value = token.substr(eq + 1);
        if (key == "port")
            c.port = std::atoi(value.c_str());
        else if (key == "fps")
            c.fps = std::atoi(value.c_str());
        else if (key == "bitrate")
            c.bitrateMbps = std::atoi(value.c_str());
        else if (key == "codec")
            c.codec = value;
        else if (key == "chroma")
            c.chroma = value;
        else if (key == "monitor")
            c.monitor = std::atoi(value.c_str());
        else if (key == "adaptive")
            c.adaptive = value != "0";
        else if (key == "relay")
            c.relay = value;
        else if (key == "relayKey")
            c.relayKey = value;
        else if (key == "forceRelay")
            c.forceRelay = value != "0";
        else if (key == "tempmode")
            c.tempPasswordMode = std::atoi(value.c_str());
        else
            return false;
        ++seen;
    }
    if (seen == 0 || !validHostConfig(c))
        return false;
    out = c;
    return true;
}

}  // namespace remoteflash::service
