#include "remoteflash/log.h"

#include <android/log.h>

#include <cstdarg>
#include <cstdio>
#include <string>

namespace remoteflash::log {

namespace {

void write(android_LogPriority priority, const char* fmt, va_list ap) {
    char stack[2048];
    va_list copy;
    va_copy(copy, ap);
    const int needed = std::vsnprintf(stack, sizeof(stack), fmt, copy);
    va_end(copy);
    if (needed < 0)
        return;

    std::string heap;
    const char* text = stack;
    if (static_cast<size_t>(needed) >= sizeof(stack)) {
        heap.resize(static_cast<size_t>(needed) + 1);
        std::vsnprintf(heap.data(), heap.size(), fmt, ap);
        text = heap.data();
    }

    size_t length = static_cast<size_t>(needed);
    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r'))
        --length;
    if (length > 0)
        __android_log_print(priority, "remoteflash", "%.*s", static_cast<int>(length), text);
}

}  // namespace

void init(const char*) {}

void shutdown() {}

std::filesystem::path dir() {
    return std::filesystem::temp_directory_path();
}

int clearAll() {
    return 0;
}

void debug(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    write(ANDROID_LOG_DEBUG, fmt, ap);
    va_end(ap);
}

void info(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    write(ANDROID_LOG_INFO, fmt, ap);
    va_end(ap);
}

void warn(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    write(ANDROID_LOG_WARN, fmt, ap);
    va_end(ap);
}

void error(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    write(ANDROID_LOG_ERROR, fmt, ap);
    va_end(ap);
}

}  // namespace remoteflash::log
