#include "desktop.h"

#include <windows.h>

#include <cstdint>
#include <string>

#include "remoteflash/clock.h"
#include "remoteflash/log.h"

namespace {

// The last desktop this thread attached to. The system owns the thread's
// original desktop handle (GetThreadDesktop must not be closed), so only
// handles we opened ourselves are tracked and released on the next switch.
thread_local HDESK t_attached = nullptr;
thread_local uint64_t t_lastCheckUs = 0;

constexpr uint64_t kCheckIntervalUs = 250'000;

std::wstring desktopName(HDESK desk) {
    wchar_t buffer[128] = {};
    DWORD needed = 0;
    if (!GetUserObjectInformationW(desk, UOI_NAME, buffer, sizeof(buffer), &needed))
        return {};
    return buffer;
}

bool attach(HDESK input) {
    const std::wstring target = desktopName(input);
    const HDESK current = GetThreadDesktop(GetCurrentThreadId());
    if (current && !target.empty() && desktopName(current) == target) {
        CloseDesktop(input);
        return true;
    }
    if (!SetThreadDesktop(input)) {
        CloseDesktop(input);
        return false;
    }
    if (t_attached)
        CloseDesktop(t_attached);
    t_attached = input;
    if (!target.empty())
        remoteflash::log::info("desktop: following input desktop %ls\n", target.c_str());
    return true;
}

bool openAndAttach() {
    // GENERIC_ALL is what input injection needs; capture only needs read, but
    // one handle serves both this thread's use cases.
    HDESK input = OpenInputDesktop(0, FALSE, GENERIC_ALL);
    if (!input)
        return false;
    return attach(input);
}

}  // namespace

bool followInputDesktopNow() {
    t_lastCheckUs = remoteflash::nowUs();
    return openAndAttach();
}

bool followInputDesktop() {
    const uint64_t now = remoteflash::nowUs();
    if (now - t_lastCheckUs < kCheckIntervalUs)
        return true;
    t_lastCheckUs = now;
    return openAndAttach();
}
