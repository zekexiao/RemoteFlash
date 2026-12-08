#pragma once

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <functional>
#include <memory>

#include "remoteflash/clock.h"
#include "remoteflash/mailbox.h"
#include "stream_client.h"

namespace remoteflash {

static inline uint64_t recordDecodedLatency(StreamClient& client, uint64_t decodedAt, uint64_t captureTsUs) {
    const int64_t latency = static_cast<int64_t>(decodedAt) - static_cast<int64_t>(client.toLocalUs(captureTsUs));
    const uint64_t latencyUs = static_cast<uint64_t>(std::max<int64_t>(latency, 0));
    auto& stats = client.stats;
    stats.decodedLatencyUs += latencyUs;
    const uint64_t smooth = stats.currentDecodedLatencyUs.load();
    stats.currentDecodedLatencyUs = smooth ? (smooth * 7 + latencyUs) / 8 : latencyUs;
    return latencyUs;
}

inline bool forceSoftwareDecode() {
    const char* force = std::getenv("REMOTEFLASH_FORCE_SOFTWARE_DECODE");
    return force && force[0] != '\0' && force[0] != '0';
}

template <typename Frame, typename Prepare, typename Decode>
void decodeLoop(StreamClient& client, const std::atomic<bool>& run, Mailbox<std::shared_ptr<Frame>>& frames,
                const std::function<void()>& onFrame, int waitMs, Prepare prepare, Decode decode,
                const std::function<void()>& onIdle = {}) {
    auto& stats = client.stats;
    while (run) {
        CompleteFrame in;
        if (!client.popCompressedFrame(in, waitMs)) {
            if (onIdle)
                onIdle();
            continue;
        }
        if (!prepare(in))
            continue;

        const uint64_t t0 = nowUs();
        auto out = decode(in);
        if (!out)
            continue;
        const uint64_t t1 = nowUs();
        ++stats.framesDecoded;
        if constexpr (requires { out->frame; }) {
            stats.videoWidth = out->frame->width;
            stats.videoHeight = out->frame->height;
        } else {
            stats.videoWidth = out->width;
            stats.videoHeight = out->height;
        }
        stats.decodeTimeUs += t1 - t0;
        recordDecodedLatency(client, t1, out->captureTsUs);
        frames.put(std::move(out));
        if (onFrame)
            onFrame();
    }
}

}  // namespace remoteflash
