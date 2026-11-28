#include "desktop_decoder.h"

#include <algorithm>
#include <chrono>

#include <unknwn.h>

extern "C" {
#include <libavutil/frame.h>
}

#include "remoteflash/clock.h"

namespace remoteflash {

void DesktopDecoder::start(std::function<void()> onFrame) {
    stop();
    onFrame_ = std::move(onFrame);
    run_ = true;
    th_ = std::thread(&DesktopDecoder::loop, this);
}

void DesktopDecoder::stop() {
    if (!run_.exchange(false))
        return;
    if (th_.joinable())
        th_.join();
    if (auto* dev = static_cast<IUnknown*>(device_.exchange(nullptr)))
        dev->Release();
    frames.take();
}

void DesktopDecoder::setDevice(void* d3d11Device) {
    auto* unk = static_cast<IUnknown*>(d3d11Device);
    unk->AddRef();
    if (auto* old = static_cast<IUnknown*>(device_.exchange(d3d11Device)))
        old->Release();
    client_.requestKeyFrame();
}

void DesktopDecoder::loop() {
    VideoDecoder decoder;
    void* decoderDevice = nullptr;
    auto& stats = client_.stats;

    while (run_) {
        CompleteFrame in;
        if (!client_.popCompressedFrame(in, 50))
            continue;  // timeout or shutdown; run_ is re-checked by the while

        void* device = device_.load();
        if (!device)
            continue;  // renderer not up yet; the stream restarts on a key frame
        if (!decoder.ready() || decoder.codec() != in.codec || decoderDevice != device) {
            if (in.type != FrameType::Key || !decoder.init(in.codec, device)) {
                client_.requestKeyFrame();
                continue;
            }
            decoderDevice = device;
        }

        const uint64_t t0 = nowUs();
        std::shared_ptr<DecodedFrame> out;
        if (!decoder.decode(in, out)) {
            decoder.close();
            client_.requestKeyFrame();
            continue;
        }
        if (!out)
            continue;
        const uint64_t t1 = nowUs();
        ++stats.framesDecoded;
        stats.videoWidth = out->frame->width;
        stats.videoHeight = out->frame->height;
        stats.decodeTimeUs += t1 - t0;
        const int64_t latency = static_cast<int64_t>(t1) - static_cast<int64_t>(client_.toLocalUs(out->captureTsUs));
        const uint64_t latencyUs = static_cast<uint64_t>(std::max<int64_t>(latency, 0));
        stats.decodedLatencyUs += latencyUs;
        const uint64_t smooth = stats.currentDecodedLatencyUs.load();
        stats.currentDecodedLatencyUs = smooth ? (smooth * 7 + latencyUs) / 8 : latencyUs;
        frames.put(std::move(out));
        if (onFrame_)
            onFrame_();
    }

    decoder.close();
}

}  // namespace remoteflash
