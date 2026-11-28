#pragma once

#include <deque>
#include <mutex>
#include <string>

struct ClipboardState {
    std::mutex m;
    std::deque<std::string> outgoing;  // local copies awaiting transmission
    std::deque<std::string> incoming;  // remote texts awaiting local application
    std::string lastKnown;             // utf8 of the newest known content, either direction
};

void clipboardThread(ClipboardState& clip);
