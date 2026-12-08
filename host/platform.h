#pragma once

#include <atomic>
#include <cstddef>

// Process and timing seams the host pipeline needs on every desktop platform.
namespace remoteflash::host_platform {

void sleepMs(unsigned ms);
// Busy-wait hint for the sub-millisecond send pacing loop.
void cpuRelax();

// Raises timer resolution, sets DPI awareness and routes Ctrl+C/SIGTERM to
// `run = false`. shutdown() undoes the timer change.
void initProcess(std::atomic<bool>& run);
void shutdownProcess();

// The control center owns the host's stdin pipe. Returns false when stdin is
// not a pipe (interactive console): the control channel is then disabled.
bool stdinIsPipe();
// Reads available bytes, waiting at most `timeoutMs`. Returns the byte count,
// 0 on timeout and -1 once the pipe is closed or broken.
int readStdin(char* buffer, size_t size, int timeoutMs);

}  // namespace remoteflash::host_platform
