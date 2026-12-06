#include "platform.h"

#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <thread>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

namespace remoteflash::host_platform {

namespace {

std::atomic<bool>* g_run = nullptr;

void onSignal(int) {
    if (g_run)
        g_run->store(false);
}

}  // namespace

void sleepMs(unsigned ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void cpuRelax() {
#if defined(__x86_64__) || defined(__i386__)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
}

void initProcess(std::atomic<bool>& run) {
    g_run = &run;
    struct sigaction sa {};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGHUP, &sa, nullptr);
    // A control center that dies mid-write must not kill us with SIGPIPE;
    // sockets report EPIPE instead.
    signal(SIGPIPE, SIG_IGN);
}

void shutdownProcess() {}

bool stdinIsPipe() {
    struct stat st {};
    return fstat(STDIN_FILENO, &st) == 0 && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode));
}

int readStdin(char* buffer, size_t size, int timeoutMs) {
    pollfd pfd{STDIN_FILENO, POLLIN, 0};
    const int ready = poll(&pfd, 1, timeoutMs);
    if (ready == 0 || (ready < 0 && errno == EINTR))
        return 0;
    if (ready < 0)
        return -1;
    const ssize_t n = read(STDIN_FILENO, buffer, size);
    if (n < 0)
        return errno == EINTR || errno == EAGAIN ? 0 : -1;
    return n == 0 ? -1 : static_cast<int>(n);
}

}  // namespace remoteflash::host_platform
