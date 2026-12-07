#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "remoteflash/protocol.h"

struct IncomingFile {
    std::fstream out;
    std::filesystem::path path;  // kept so a retired upload can be reopened for resume
    uint64_t ownerNonce = 0;     // SessionOpen nonce; a different client may not resume
    uint32_t chunkCount = 0;
    uint64_t fileSize = 0;
    uint32_t received = 0;
    std::vector<uint64_t> bitmap;
    uint64_t lastTouchedUs = 0;
    uint64_t retiredAtUs = 0;  // nonzero: session ended, state kept for resume
    std::string displayName;
};

// What the network thread must report back as a FileResult. `fileId`/`part`
// are parsed even when the body is rejected so the sender can correlate.
struct FileOpResult {
    uint32_t fileId = 0;
    uint32_t part = 0;
    remoteflash::FileStatus status = remoteflash::FileStatus::Rejected;
};

struct FileKey {
    uint64_t ownerNonce = 0;
    uint32_t fileId = 0;
    bool operator==(const FileKey&) const = default;
};

struct FileKeyHash {
    size_t operator()(const FileKey& k) const noexcept {
        return std::hash<uint64_t>{}(k.ownerNonce) ^ (std::hash<uint32_t>{}(k.fileId) * 0x9e3779b97f4a7c15ull);
    }
};

using IncomingFileMap = std::unordered_map<FileKey, IncomingFile, FileKeyHash>;

// v3 payloads after the ReliableApp tag: auth(16) + the v2 layout. The
// authorization check happens in the network thread before these calls.
// `sessionNonce` binds an upload to the SessionOpen that created it, so a
// different client cannot collide with or resume somebody else's partial file.
FileOpResult handleFileMeta(IncomingFileMap& files, uint64_t sessionNonce, std::span<const uint8_t> p);
FileOpResult handleFileChunk(IncomingFileMap& files, uint64_t sessionNonce, std::span<const uint8_t> p);

// Revocation: close every in-progress handle owned by `ownerNonce` and forget
// those entries, leaving other concurrent clients' uploads untouched.
void closeIncomingFiles(IncomingFileMap& files, uint64_t ownerNonce);

// Session end: close handles owned by `ownerNonce` but keep incomplete /
// completed metadata for a short resume window. A later FileMeta with the same
// fileId, size, name and session nonce reopens the same file and continues from
// its bitmap.
void retireIncomingFiles(IncomingFileMap& files, uint64_t ownerNonce, uint64_t nowUs);

// Packs IncomingFile::bitmap into the wire-order bytes used by FileResume.
std::vector<uint8_t> incomingFileBitmap(const IncomingFile& f);
