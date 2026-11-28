#include "stream_client.h"

#include <algorithm>
#include <chrono>
#include <memory>

#include <unknwn.h>

extern "C" {
#include <libavutil/frame.h>
}

#include "remoteflash/clock.h"
#include "video_decoder.h"

namespace remoteflash {

void StreamClient::decodeLoop() {
    VideoDecoder decoder;
    void* decoderDevice = nullptr;

    while (run_) {
        CompleteFrame in;
        {
            std::unique_lock lk(queueMutex_);
            queueCv_.wait_for(lk, std::chrono::milliseconds(50), [&] { return !queue_.empty() || !run_; });
            if (!run_)
                break;
            if (queue_.empty())
                continue;
            in = std::move(queue_.front());
            queue_.pop_front();
        }

        void* device = device_.load();
        if (!device)
            continue;  // renderer not up yet; the stream restarts on a key frame
        if (!decoder.ready() || decoder.codec() != in.codec || decoderDevice != device) {
            if (in.type != FrameType::Key || !decoder.init(in.codec, device)) {
                decoderNeedsKey_ = true;
                continue;
            }
            decoderDevice = device;
        }

        const uint64_t t0 = nowUs();
        std::shared_ptr<DecodedFrame> out;
        if (!decoder.decode(in, out)) {
            decoder.close();
            decoderNeedsKey_ = true;
            continue;
        }
        if (!out)
            continue;
        const uint64_t t1 = nowUs();
        ++stats.framesDecoded;
        stats.videoWidth = out->frame->width;
        stats.videoHeight = out->frame->height;
        stats.decodeTimeUs += t1 - t0;
        const int64_t latency = static_cast<int64_t>(t1) - static_cast<int64_t>(toLocalUs(out->captureTsUs));
        const uint64_t latencyUs = static_cast<uint64_t>(std::max<int64_t>(latency, 0));
        stats.decodedLatencyUs += latencyUs;
        const uint64_t smooth = stats.currentDecodedLatencyUs.load();
        stats.currentDecodedLatencyUs = smooth ? (smooth * 7 + latencyUs) / 8 : latencyUs;
        frames.put(std::move(out));
        if (onFrame_)
            onFrame_();
    }

    decoder.close();
    if (auto* dev = static_cast<IUnknown*>(device_.exchange(nullptr)))
        dev->Release();
}

}  // namespace remoteflash
