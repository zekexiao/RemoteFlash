#include "platform.h"

#include <windows.h>
#include <timeapi.h>

namespace remoteflash::host_platform {

namespace {

std::atomic<bool>* g_run = nullptr;

BOOL WINAPI onConsoleCtrl(DWORD) {
    if (g_run)
        *g_run = false;
    return TRUE;
}

}  // namespace

void sleepMs(unsigned ms) {
    Sleep(ms);
}

void cpuRelax() {
    YieldProcessor();
}

void initProcess(std::atomic<bool>& run) {
    g_run = &run;
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        SetProcessDPIAware();
    SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
    timeBeginPeriod(1);
}

void shutdownProcess() {
    timeEndPeriod(1);
}

bool stdinIsPipe() {
    return GetFileType(GetStdHandle(STD_INPUT_HANDLE)) == FILE_TYPE_PIPE;
}

int readStdin(char* buffer, size_t size, int timeoutMs) {
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD available = 0;
    if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr))
        return -1;
    if (available == 0) {
        Sleep(static_cast<DWORD>(timeoutMs));
        return 0;
    }
    DWORD count = 0;
    if (!ReadFile(input, buffer, static_cast<DWORD>(size), &count, nullptr) || count == 0)
        return -1;
    return static_cast<int>(count);
}

}  // namespace remoteflash::host_platform
