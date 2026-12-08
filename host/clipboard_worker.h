#pragma once

#include <atomic>
#include <cstddef>
#include <utility>

#include "clipboard_sync.h"
#include "remoteflash/session_state.h"

template <typename Clipboard>
void runClipboardWorker(ClipboardState& clip, Clipboard& board, const std::atomic<bool>& run, size_t resultLimit) {
    using namespace remoteflash;
    while (run) {
        // Apply remote versions before polling for local changes.
        for (;;) {
            IncomingClip item;
            {
                std::lock_guard lk(clip.m);
                if (clip.incoming.empty())
                    break;
                item = std::move(clip.incoming.front());
                clip.incoming.pop_front();
            }
            const bool isText = item.mode == static_cast<uint8_t>(ClipMode::Text);
            const bool applied =
                isText ? board.write(item.utf8) : item.mode == static_cast<uint8_t>(ClipMode::Clear) && board.clear();
            board.remoteHandled();

            std::lock_guard lk(clip.m);
            if (applied) {
                clip.lastKnown = isText ? item.utf8 : std::string();
                clip.appliedSessionId = item.sessionId;
                clip.appliedClock = item.clock;
                clip.appliedOrigin = ClipOrigin::Client;
                clip.appliedLocalGen = clip.localGen;
            }
            const auto status = static_cast<uint8_t>(applied ? ClipStatus::Applied : ClipStatus::Failed);
            clip.results.push_back({item.sessionId, item.clock, status, item.mode, std::move(item.utf8)});
            while (clip.results.size() > resultLimit)
                clip.results.pop_front();
        }

        if (auto text = board.pollLocalChange()) {
            std::lock_guard lk(clip.m);
            // A local clipboard change invalidates the paste clock even
            // when the text matches and there is nothing to send back.
            ++clip.localGen;
            if (*text != clip.lastKnown) {
                clip.lastKnown = *text;
                const auto mode = static_cast<uint8_t>(text->empty() ? ClipMode::Clear : ClipMode::Text);
                clip.outgoing.push_back({mode, std::move(*text)});
                while (clip.outgoing.size() > 4)
                    clip.outgoing.pop_front();
            }
        }
        board.finishPoll();
    }
}
