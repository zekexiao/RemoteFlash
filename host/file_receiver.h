#pragma once

#include <cstdint>
#include <fstream>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

struct IncomingFile {
    std::ofstream out;
    uint32_t chunkCount = 0;
    uint64_t fileSize = 0;
    uint32_t received = 0;
    std::vector<uint64_t> bitmap;
    uint64_t lastTouchedUs = 0;
    std::string displayName;
};

void handleFileMeta(std::unordered_map<uint32_t, IncomingFile>& files, std::span<const uint8_t> p);
void handleFileChunk(std::unordered_map<uint32_t, IncomingFile>& files, std::span<const uint8_t> p);
