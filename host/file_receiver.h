#pragma once

#include <cstdint>
#include <fstream>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "remoteflash/protocol.h"

struct IncomingFile {
    std::ofstream out;
    uint32_t chunkCount = 0;
    uint64_t fileSize = 0;
    uint32_t received = 0;
    std::vector<uint64_t> bitmap;
    uint64_t lastTouchedUs = 0;
    std::string displayName;
};

// What the network thread must report back as a FileResult. `fileId`/`part`
// are parsed even when the body is rejected so the sender can correlate.
struct FileOpResult {
    uint32_t fileId = 0;
    uint32_t part = 0;
    remoteflash::FileStatus status = remoteflash::FileStatus::Rejected;
};

// v3 payloads after the ReliableApp tag: auth(16) + the v2 layout. The
// authorization check happens in the network thread before these calls.
FileOpResult handleFileMeta(std::unordered_map<uint32_t, IncomingFile>& files, std::span<const uint8_t> p);
FileOpResult handleFileChunk(std::unordered_map<uint32_t, IncomingFile>& files, std::span<const uint8_t> p);

// Revocation/session end: close every in-progress handle and forget the map.
void closeIncomingFiles(std::unordered_map<uint32_t, IncomingFile>& files);
