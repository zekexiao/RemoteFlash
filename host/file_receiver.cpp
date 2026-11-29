#include "file_receiver.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>

#include "utf8_conv.h"
#include "remoteflash/log.h"
#include "remoteflash/clock.h"
#include "remoteflash/protocol.h"
#include "remoteflash/reliable.h"

using namespace remoteflash;

namespace {

std::filesystem::path receiveDir() {
    wchar_t* wide = nullptr;
    std::filesystem::path dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &wide)) && wide) {
        dir = std::filesystem::path(wide) / L"remoteflash";
        CoTaskMemFree(wide);
    } else {
        dir = std::filesystem::temp_directory_path() / L"remoteflash";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::string sanitizeFileName(const std::string& raw) {
    // Strip any path components the sender may have included - only the bare
    // name is meaningful, and separators are a traversal hazard.
    std::string name;
    for (const char c : raw) {
        if (c == '/' || c == '\\' || c == ':' || c < 32) {
            name.clear();  // everything before a separator was a directory
            continue;
        }
        name.push_back(c);
    }
    if (name.empty() || name == "." || name == "..")
        name = "remoteflash-file";
    return name;
}

std::filesystem::path dedupePath(const std::filesystem::path& dir, const std::string& name) {
    const std::filesystem::path base = dir / utf8ToWide(name);
    if (!std::filesystem::exists(base))
        return base;
    const std::wstring stem = base.stem().wstring();
    const std::wstring ext = base.extension().wstring();
    for (int i = 1; i < 100; ++i) {
        std::filesystem::path candidate = dir / (stem + L" (" + std::to_wstring(i) + L")" + ext);
        if (!std::filesystem::exists(candidate))
            return candidate;
    }
    return base;  // overwrite is better than silently dropping the file
}


}  // namespace

void handleFileMeta(std::unordered_map<uint32_t, IncomingFile>& files, std::span<const uint8_t> p) {
    // fileId(4) chunkCount(4) fileSize(8) nameLen(2) name(utf8)
    if (p.size() < 18)
        return;
    auto rd32 = [&](size_t off) {
        uint32_t v;
        std::memcpy(&v, p.data() + off, 4);
        return v;
    };
    const uint32_t fileId = rd32(0);
    const uint32_t chunkCount = rd32(4);
    uint64_t fileSize;
    std::memcpy(&fileSize, p.data() + 8, 8);
    uint16_t nameLen;
    std::memcpy(&nameLen, p.data() + 16, 2);
    if (nameLen == 0 || nameLen > remoteflash::kFileMetaMaxName || p.size() < 18ull + nameLen)
        return;
    if (fileSize > 64ull * 1024 * 1024 * 1024)  // sanity cap, far beyond any realistic transfer
        return;
    const std::string name = sanitizeFileName(std::string(reinterpret_cast<const char*>(p.data() + 18), nameLen));
    const uint64_t expectedChunks = fileSize == 0 ? 0 : (fileSize + remoteflash::kFileChunkSize - 1) / remoteflash::kFileChunkSize;
    if (chunkCount != expectedChunks)
        return;  // inconsistent sender; refuse rather than write garbage
    if (const auto existing = files.find(fileId); existing != files.end() &&
        existing->second.chunkCount == chunkCount && existing->second.fileSize == fileSize &&
        existing->second.displayName == name) {
        existing->second.lastTouchedUs = nowUs();
        remoteflash::log::info("file transfer: resuming %s (%llu bytes)\n", name.c_str(),
                     static_cast<unsigned long long>(fileSize));
        return;
    }

    IncomingFile f;
    f.chunkCount = chunkCount;
    f.fileSize = fileSize;
    f.bitmap.resize((chunkCount + 63) / 64, 0);
    f.displayName = name;
    f.lastTouchedUs = nowUs();
    const std::filesystem::path path = dedupePath(receiveDir(), name);
    f.out.open(path, std::ios::binary | std::ios::trunc);
    if (!f.out)
        return;
    if (fileSize > 0) {
        // Pre-size so out-of-order chunks never extend the file wrongly.
        f.out.seekp(static_cast<std::streamoff>(fileSize) - 1);
        f.out.put('\0');
    }
    remoteflash::log::info("file transfer: receiving %s (%llu bytes, %u chunks) -> %ls\n", name.c_str(),
                 static_cast<unsigned long long>(fileSize), chunkCount, path.filename().wstring().c_str());
    files[fileId] = std::move(f);
    if (chunkCount == 0) {
        files[fileId].out.close();
        remoteflash::log::info("file transfer: %s complete (empty file)\n", name.c_str());
    }
}

void handleFileChunk(std::unordered_map<uint32_t, IncomingFile>& files, std::span<const uint8_t> p) {
    // fileId(4) chunkIndex(4) data(...)
    if (p.size() < 8)
        return;
    uint32_t fileId, chunkIndex;
    std::memcpy(&fileId, p.data(), 4);
    std::memcpy(&chunkIndex, p.data() + 4, 4);
    const auto it = files.find(fileId);
    if (it == files.end())
        return;
    IncomingFile& f = it->second;
    if (chunkIndex >= f.chunkCount)
        return;
    const std::span<const uint8_t> data = p.subspan(8);
    const size_t expected = chunkIndex == f.chunkCount - 1
                                ? static_cast<size_t>(f.fileSize - static_cast<uint64_t>(chunkIndex) * remoteflash::kFileChunkSize)
                                : remoteflash::kFileChunkSize;
    if (data.size() != expected)
        return;
    const uint64_t bit = 1ull << (chunkIndex % 64);
    if (f.bitmap[chunkIndex / 64] & bit)
        return;  // duplicate chunk message
    f.out.seekp(static_cast<std::streamoff>(static_cast<uint64_t>(chunkIndex) * remoteflash::kFileChunkSize));
    f.out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    f.out.flush();
    f.bitmap[chunkIndex / 64] |= bit;
    ++f.received;
    f.lastTouchedUs = nowUs();
    if (f.received == f.chunkCount) {
        f.out.close();
        remoteflash::log::info("file transfer: %s complete (%llu bytes)\n", f.displayName.c_str(),
                     static_cast<unsigned long long>(f.fileSize));
    }
}

