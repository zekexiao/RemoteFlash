#include "file_receiver.h"

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#include <wtsapi32.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#ifdef _WIN32
#include "utf8_conv.h"
#endif
#include "remoteflash/clock.h"
#include "remoteflash/log.h"

using namespace remoteflash;

namespace {

#ifdef _WIN32
// The service-launched host runs as SYSTEM inside the user's session. Its own
// process token resolves Downloads to the system profile, so every received
// file would land somewhere the user never sees. WTSQueryUserToken only works
// for SYSTEM (SeTcbPrivilege); a portable per-user host gets nullptr and keeps
// its own profile.
HANDLE sessionUserToken() {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session))
        return nullptr;
    HANDLE token = nullptr;
    if (!WTSQueryUserToken(session, &token))
        return nullptr;
    return token;
}

// Impersonates the session user for the lifetime of the object. Creating the
// file as the user rather than as SYSTEM is a security property, not just a
// convenience: a local user can replace their Downloads folder with a junction,
// and SYSTEM must not follow it with its own rights.
class UserImpersonation {
public:
    UserImpersonation() : token_(sessionUserToken()) {
        if (token_)
            active_ = ImpersonateLoggedOnUser(token_) != FALSE;
    }
    ~UserImpersonation() {
        if (active_)
            RevertToSelf();
        if (token_)
            CloseHandle(token_);
    }
    UserImpersonation(const UserImpersonation&) = delete;
    UserImpersonation& operator=(const UserImpersonation&) = delete;

    HANDLE token() const { return token_; }

private:
    HANDLE token_ = nullptr;
    bool active_ = false;
};

std::filesystem::path receiveDir(HANDLE token) {
    wchar_t* wide = nullptr;
    std::filesystem::path dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, token, &wide)) && wide) {
        dir = std::filesystem::path(wide) / L"remoteflash";
        CoTaskMemFree(wide);
    } else {
        dir = std::filesystem::temp_directory_path() / L"remoteflash";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::filesystem::path nativeName(const std::string& utf8) {
    return std::filesystem::path(utf8ToWide(utf8));
}
#else
// The Linux host runs as the desktop user, so no impersonation is needed.
class UserImpersonation {
public:
    void* token() const { return nullptr; }
};

// XDG_DOWNLOAD_DIR from $XDG_CONFIG_HOME/user-dirs.dirs (xdg-user-dirs), which
// holds localized or relocated folders as `XDG_DOWNLOAD_DIR="$HOME/..."`.
std::filesystem::path xdgDownloadDir(const std::string& home) {
    std::filesystem::path config;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
        config = xdg;
    else if (!home.empty())
        config = std::filesystem::path(home) / ".config";
    else
        return {};
    std::ifstream in(config / "user-dirs.dirs");
    std::string line;
    while (std::getline(in, line)) {
        constexpr std::string_view key = "XDG_DOWNLOAD_DIR=\"";
        if (line.rfind(key, 0) != 0 || line.size() < key.size() + 1 || line.back() != '"')
            continue;
        std::string value = line.substr(key.size(), line.size() - key.size() - 1);
        if (value.rfind("$HOME", 0) == 0) {
            if (home.empty())
                return {};
            value = home + value.substr(5);
        }
        if (value.empty() || value.front() != '/')
            return {};
        return value;
    }
    return {};
}

std::filesystem::path receiveDir(void*) {
    std::filesystem::path dir;
    const char* homeEnv = std::getenv("HOME");
    const std::string home = homeEnv ? homeEnv : "";
    if (const char* xdg = std::getenv("XDG_DOWNLOAD_DIR"); xdg && *xdg)
        dir = xdg;
    else if (auto configured = xdgDownloadDir(home); !configured.empty())
        dir = std::move(configured);
    else if (!home.empty())
        dir = std::filesystem::path(home) / "Downloads";
    else
        dir = std::filesystem::temp_directory_path();
    dir /= "remoteflash";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

// Linux paths are byte strings; the UTF-8 name is used as is.
std::filesystem::path nativeName(const std::string& utf8) {
    return std::filesystem::path(utf8);
}
#endif

std::string sanitizeFileName(const std::string& raw) {
    std::string name;
    for (const char c : raw) {
        if (c == '/' || c == '\\' || c == ':' || c < 32) {
            name.clear();
            continue;
        }
        name.push_back(c);
    }
    if (name.empty() || name == "." || name == "..")
        name = "remoteflash-file";
    return name;
}

std::filesystem::path dedupePath(const std::filesystem::path& dir, const std::string& name) {
    // A name whose status cannot be read counts as taken, so an existing file
    // is never truncated; an empty result makes the following open fail.
    const auto isFree = [](const std::filesystem::path& p) {
        std::error_code ec;
        return !std::filesystem::exists(p, ec) && !ec;
    };
    const std::filesystem::path base = dir / nativeName(name);
    if (isFree(base))
        return base;
    const auto stem = base.stem().native();
    const auto ext = base.extension().native();
    for (int i = 1; i < 100; ++i) {
        std::filesystem::path candidate =
            dir / std::filesystem::path(stem).concat(" (" + std::to_string(i) + ")").concat(ext);
        if (isFree(candidate))
            return candidate;
    }
    return {};
}

bool reopenForResume(IncomingFile& f) {
    if (f.out.is_open())
        f.out.close();
    f.out.open(f.path, std::ios::binary | std::ios::in | std::ios::out);
    if (!f.out)
        return false;
    f.out.seekp(0, std::ios::end);
    const auto end = f.out.tellp();
    if (end < 0 || static_cast<uint64_t>(end) != f.fileSize) {
        f.out.close();
        return false;
    }
    return true;
}

}  // namespace

FileOpResult handleFileMeta(IncomingFileMap& files, uint64_t sessionNonce, std::span<const uint8_t> p) {
    // auth(16) fileId(4) chunkCount(4) fileSize(8) nameLen(2) name(utf8)
    FileOpResult result;
    result.part = kFileResultMetaPart;
    if (p.size() < kAllowAuthSize + 18) {
        result.status = FileStatus::Rejected;
        return result;
    }
    const uint8_t* b = p.data() + kAllowAuthSize;
    auto rd32 = [&](size_t off) {
        uint32_t v;
        std::memcpy(&v, b + off, 4);
        return v;
    };
    result.fileId = rd32(0);
    const uint32_t chunkCount = rd32(4);
    uint64_t fileSize;
    std::memcpy(&fileSize, b + 8, 8);
    uint16_t nameLen;
    std::memcpy(&nameLen, b + 16, 2);
    result.status = FileStatus::Rejected;
    if (nameLen == 0 || nameLen > kFileMetaMaxName || p.size() < kAllowAuthSize + 18ull + nameLen)
        return result;
    if (fileSize > 64ull * 1024 * 1024 * 1024)
        return result;
    const std::string name = sanitizeFileName(std::string(reinterpret_cast<const char*>(b + 18), nameLen));
    const uint64_t expectedChunks = fileSize == 0 ? 0 : (fileSize + kFileChunkSize - 1) / kFileChunkSize;
    if (chunkCount != expectedChunks)
        return result;

    const FileKey key{sessionNonce, result.fileId};
    if (const auto existing = files.find(key); existing != files.end()) {
        IncomingFile& f = existing->second;
        const bool same = f.chunkCount == chunkCount && f.fileSize == fileSize && f.displayName == name;
        const bool owned = f.ownerNonce == sessionNonce;
        if (same && owned) {
            // A complete upload (including an empty file) needs no handle; an
            // incomplete one was retired with the previous session and gets
            // reopened at its current length.
            std::error_code ignore;
            bool usable = f.received == f.chunkCount ? std::filesystem::exists(f.path, ignore) : true;
            if (f.received < f.chunkCount && !(f.retiredAtUs == 0 && f.out.is_open()))
                usable = reopenForResume(f);
            if (usable) {
                f.retiredAtUs = 0;
                f.lastTouchedUs = nowUs();
                result.status = FileStatus::Accepted;
                remoteflash::log::info("file transfer: resuming %s (%llu bytes, %u/%u chunks)\n", name.c_str(),
                                       static_cast<unsigned long long>(fileSize), f.received, f.chunkCount);
                return result;
            }
        }
        files.erase(existing);  // stale, another owner, or the partial file vanished
    }

    IncomingFile f;
    f.ownerNonce = sessionNonce;
    f.chunkCount = chunkCount;
    f.fileSize = fileSize;
    f.bitmap.resize((chunkCount + 63) / 64, 0);
    f.displayName = name;
    f.lastTouchedUs = nowUs();
    // The directory lookup, dedupe probing and open all happen as the session
    // user; the later chunk writes go through the already-open handle.
    UserImpersonation imp;
    const std::filesystem::path path = dedupePath(receiveDir(imp.token()), name);
    f.path = path;
    f.out.open(path, std::ios::binary | std::ios::out | std::ios::trunc);
    if (!f.out)
        return result;
    if (fileSize > 0) {
        f.out.seekp(static_cast<std::streamoff>(fileSize) - 1);
        f.out.put('\0');
    }
    remoteflash::log::info("file transfer: receiving %s (%llu bytes, %u chunks) -> %s\n", name.c_str(),
                           static_cast<unsigned long long>(fileSize), chunkCount,
                           reinterpret_cast<const char*>(path.filename().u8string().c_str()));
    files[key] = std::move(f);
    if (chunkCount == 0) {
        files[key].out.close();
        remoteflash::log::info("file transfer: %s complete (empty file)\n", name.c_str());
    }
    result.status = FileStatus::Accepted;
    return result;
}

FileOpResult handleFileChunk(IncomingFileMap& files, uint64_t sessionNonce, std::span<const uint8_t> p) {
    // auth(16) fileId(4) chunkIndex(4) data(...)
    FileOpResult result;
    result.status = FileStatus::Rejected;
    if (p.size() < kAllowAuthSize + 8) {
        if (p.size() >= kAllowAuthSize + 4)
            std::memcpy(&result.fileId, p.data() + kAllowAuthSize, 4);
        return result;
    }
    const uint8_t* b = p.data() + kAllowAuthSize;
    std::memcpy(&result.fileId, b, 4);
    std::memcpy(&result.part, b + 4, 4);
    const auto it = files.find(FileKey{sessionNonce, result.fileId});
    if (it == files.end())
        return result;
    IncomingFile& f = it->second;
    if (f.ownerNonce != sessionNonce || f.retiredAtUs != 0 || result.part >= f.chunkCount)
        return result;
    const std::span<const uint8_t> data = p.subspan(kAllowAuthSize + 8);
    const size_t expected = result.part == f.chunkCount - 1
                                ? static_cast<size_t>(f.fileSize - static_cast<uint64_t>(result.part) * kFileChunkSize)
                                : kFileChunkSize;
    if (data.size() != expected) {
        remoteflash::log::warn("file transfer: %s part %u has %zu bytes, expected %zu\n", f.displayName.c_str(),
                               result.part, data.size(), expected);
        result.status = FileStatus::Failed;
        return result;
    }
    const uint64_t bit = 1ull << (result.part % 64);
    if (f.bitmap[result.part / 64] & bit) {
        result.status = FileStatus::Accepted;  // duplicate chunk message
        return result;
    }
    f.out.seekp(static_cast<std::streamoff>(static_cast<uint64_t>(result.part) * kFileChunkSize));
    f.out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    f.out.flush();
    if (!f.out) {
        result.status = FileStatus::Failed;
        return result;
    }
    f.bitmap[result.part / 64] |= bit;
    ++f.received;
    f.lastTouchedUs = nowUs();
    if (f.received == f.chunkCount) {
        f.out.close();
        remoteflash::log::info("file transfer: %s complete (%llu bytes)\n", f.displayName.c_str(),
                               static_cast<unsigned long long>(f.fileSize));
    }
    result.status = FileStatus::Accepted;
    return result;
}

void closeIncomingFiles(IncomingFileMap& files, uint64_t ownerNonce) {
    for (auto it = files.begin(); it != files.end();) {
        if (it->first.ownerNonce != ownerNonce) {
            ++it;
            continue;
        }
        IncomingFile& f = it->second;
        if (f.out.is_open()) {
            if (f.received != f.chunkCount)
                remoteflash::log::warn("file transfer: %s incomplete, authorization ended - keeping partial file\n",
                                       f.displayName.c_str());
            f.out.close();
        }
        it = files.erase(it);
    }
}

void retireIncomingFiles(IncomingFileMap& files, uint64_t ownerNonce, uint64_t nowUs) {
    for (auto& [key, f] : files) {
        if (key.ownerNonce != ownerNonce)
            continue;
        if (f.out.is_open())
            f.out.close();
        f.retiredAtUs = nowUs;
        f.lastTouchedUs = nowUs;
    }
}

std::vector<uint8_t> incomingFileBitmap(const IncomingFile& f) {
    std::vector<uint8_t> bytes(fileBitmapBytes(f.chunkCount), 0);
    for (uint32_t i = 0; i < f.chunkCount; ++i) {
        if (f.bitmap[i / 64] & (1ull << (i % 64)))
            bytes[i / 8] |= static_cast<uint8_t>(1u << (i % 8));
    }
    return bytes;
}
