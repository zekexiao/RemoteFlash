#include "linux_decoder.h"

#include <algorithm>
#include <array>
#include <cstdlib>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
}

#include "remoteflash/clock.h"
#include "remoteflash/log.h"

namespace remoteflash {

CpuFrame::CpuFrame() : frame(av_frame_alloc()) {}
CpuFrame::~CpuFrame() {
    av_frame_free(&frame);
}

namespace {

AVPixelFormat pickVaapi(AVCodecContext*, const AVPixelFormat* formats) {
    for (const AVPixelFormat* f = formats; *f != AV_PIX_FMT_NONE; ++f)
        if (*f == AV_PIX_FMT_VAAPI)
            return *f;
    return formats[0];
}

class Decoder {
public:
    ~Decoder() { close(); }

    bool init(Codec codec, bool allowHardware) {
        close();
        const AVCodec* dec = avcodec_find_decoder(codec == Codec::Hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
        if (!dec)
            return false;
        ctx_ = avcodec_alloc_context3(dec);
        ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx_->flags2 |= AV_CODEC_FLAG2_FAST;
        // Slice threads keep latency at one frame; frame threads would add
        // one frame of delay per thread.
        ctx_->thread_type = FF_THREAD_SLICE;
        ctx_->thread_count = 0;
        if (allowHardware && av_hwdevice_ctx_create(&hwDevice_, AV_HWDEVICE_TYPE_VAAPI, nullptr, nullptr, 0) == 0) {
            ctx_->hw_device_ctx = av_buffer_ref(hwDevice_);
            ctx_->get_format = pickVaapi;
        }
        if (avcodec_open2(ctx_, dec, nullptr) < 0) {
            close();
            return false;
        }
        pkt_ = av_packet_alloc();
        codec_ = codec;
        hardware_ = hwDevice_ != nullptr;
        log::info("client: %s decoder (%s)\n", codec == Codec::Hevc ? "HEVC" : "H.264",
                  hardware_ ? "VAAPI" : "software");
        return true;
    }

    void close() {
        avcodec_free_context(&ctx_);
        av_packet_free(&pkt_);
        av_buffer_unref(&hwDevice_);
        hardware_ = false;
    }

    bool ready() const { return ctx_ != nullptr; }
    Codec codec() const { return codec_; }

    bool decode(const CompleteFrame& in, std::shared_ptr<CpuFrame>& out) {
        pkt_->data = const_cast<uint8_t*>(in.data.data());
        pkt_->size = static_cast<int>(in.data.size());
        pkt_->pts = in.frameId;
        captureTs_[in.frameId % captureTs_.size()] = in.captureTsUs;
        if (avcodec_send_packet(ctx_, pkt_) < 0)
            return false;
        for (;;) {
            auto frame = std::make_shared<CpuFrame>();
            const int err = avcodec_receive_frame(ctx_, frame->frame);
            if (err == AVERROR(EAGAIN) || err == AVERROR_EOF)
                return true;
            if (err < 0)
                return false;
            if (frame->frame->format == AV_PIX_FMT_VAAPI) {
                auto sw = std::make_shared<CpuFrame>();
                if (av_hwframe_transfer_data(sw->frame, frame->frame, 0) < 0)
                    return false;
                av_frame_copy_props(sw->frame, frame->frame);
                frame = std::move(sw);
            }
            frame->captureTsUs = captureTs_[static_cast<uint64_t>(frame->frame->pts) % captureTs_.size()];
            out = std::move(frame);
        }
    }

private:
    AVBufferRef* hwDevice_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    Codec codec_ = Codec::Hevc;
    bool hardware_ = false;
    std::array<uint64_t, 64> captureTs_{};
};

}  // namespace

void LinuxDecoder::start(std::function<void()> onFrame, std::function<void()> onIdle) {
    stop();
    onFrame_ = std::move(onFrame);
    onIdle_ = std::move(onIdle);
    run_ = true;
    client_.requestKeyFrame();
    th_ = std::thread(&LinuxDecoder::loop, this);
}

void LinuxDecoder::stop() {
    if (!run_.exchange(false))
        return;
    if (th_.joinable())
        th_.join();
    frames.take();
}

void LinuxDecoder::loop() {
    Decoder decoder;
    // VAAPI is tried first; one failure (no device, no profile, 4:4:4) falls
    // back to software for the rest of this pipeline.
    bool softwareOnly = false;
    if (const char* force = std::getenv("REMOTEFLASH_FORCE_SOFTWARE_DECODE"))
        softwareOnly = force[0] != '\0' && force[0] != '0';
    auto& stats = client_.stats;

    while (run_) {
        CompleteFrame in;
        if (!client_.popCompressedFrame(in, 16)) {
            if (onIdle_)
                onIdle_();
            continue;
        }
        if (!decoder.ready() || decoder.codec() != in.codec) {
            if (in.type != FrameType::Key) {
                client_.requestKeyFrame();
                continue;
            }
            if (!decoder.init(in.codec, !softwareOnly)) {
                softwareOnly = true;
                if (!decoder.init(in.codec, false)) {
                    client_.requestKeyFrame();
                    continue;
                }
            }
        }

        const uint64_t t0 = nowUs();
        std::shared_ptr<CpuFrame> out;
        if (!decoder.decode(in, out)) {
            decoder.close();
            softwareOnly = true;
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
