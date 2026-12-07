#include "mac_decoder.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include "remoteflash/clock.h"
#include "remoteflash/log.h"

namespace remoteflash {

namespace {

void logAvError(const char* what, int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(err, buf, sizeof(buf));
    log::error("mac decoder: %s: %s\n", what, buf);
}

AVPixelFormat chooseFormat(AVCodecContext* context, const AVPixelFormat* formats) {
    const auto* self = static_cast<const MacVideoDecoder*>(context->opaque);
    if (self && self->hardwareAllowed()) {
        for (const AVPixelFormat* p = formats; *p != AV_PIX_FMT_NONE; ++p)
            if (*p == AV_PIX_FMT_VIDEOTOOLBOX)
                return AV_PIX_FMT_VIDEOTOOLBOX;
    }
    // Software decoding is the fallback and the only useful path for 4:4:4.
    // The hardware pixel format often appears first in the decoder's list even
    // when no hw device context was installed, so explicitly skip it here.
    for (const AVPixelFormat* p = formats; *p != AV_PIX_FMT_NONE; ++p)
        if (*p != AV_PIX_FMT_VIDEOTOOLBOX)
            return *p;
    return formats[0];
}

bool convertToBgra(AVFrame* input, SwsContext*& sws, int& swsWidth, int& swsHeight, int& swsFormat, MacFrame& output) {
    const auto format = static_cast<AVPixelFormat>(input->format);
    if (!sws || swsWidth != input->width || swsHeight != input->height || swsFormat != input->format) {
        sws_freeContext(sws);
        sws = sws_getContext(input->width, input->height, format, input->width, input->height, AV_PIX_FMT_BGRA,
                             SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws) {
            log::error("mac decoder: no YUV->BGRA converter for %s\n", av_get_pix_fmt_name(format));
            return false;
        }
        swsWidth = input->width;
        swsHeight = input->height;
        swsFormat = input->format;
    }

    // Host encoding is tagged BT.709. Without this swscale defaults to BT.601
    // and macOS output visibly shifts saturation/brightness; fall back to the
    // frame tag and then to BT.709 rather than FFmpeg's legacy default.
    const int coefficients = input->colorspace == AVCOL_SPC_BT470BG || input->colorspace == AVCOL_SPC_SMPTE170M
                                 ? SWS_CS_ITU601
                                 : SWS_CS_ITU709;
    const int* table = sws_getCoefficients(coefficients);
    const int fullRange = input->color_range == AVCOL_RANGE_JPEG;
    sws_setColorspaceDetails(sws, table, fullRange, table, fullRange, 0, 1 << 16, 1 << 16);

    output.width = input->width;
    output.height = input->height;
    output.stride = input->width * 4;
    output.bgra.resize(static_cast<size_t>(output.stride) * output.height);
    uint8_t* dst[4] = {output.bgra.data(), nullptr, nullptr, nullptr};
    const int dstStride[4] = {output.stride, 0, 0, 0};
    const int rows = sws_scale(sws, input->data, input->linesize, 0, input->height, dst, dstStride);
    return rows == input->height;
}

}  // namespace

MacVideoDecoder::~MacVideoDecoder() {
    close();
}

void MacVideoDecoder::close() {
    sws_freeContext(sws_);
    sws_ = nullptr;
    swsWidth_ = swsHeight_ = 0;
    swsFormat_ = -1;
    avcodec_free_context(&ctx_);
    av_packet_free(&pkt_);
    av_buffer_unref(&hwDevice_);
}

bool MacVideoDecoder::hardwareAllowed() const {
    return allowHardware_ && !forceSoftware_;
}

bool MacVideoDecoder::init(Codec codec, bool allowHardware) {
    close();
    codec_ = codec;
    allowHardware_ = allowHardware;
    forceSoftware_ = false;
    if (const char* force = std::getenv("REMOTEFLASH_FORCE_SOFTWARE_DECODE"))
        forceSoftware_ = force[0] != '\0' && force[0] != '0';

    const AVCodec* decoder = avcodec_find_decoder(codec == Codec::Hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
    if (!decoder)
        return false;

    if (hardwareAllowed()) {
        if (int err = av_hwdevice_ctx_create(&hwDevice_, AV_HWDEVICE_TYPE_VIDEOTOOLBOX, nullptr, nullptr, 0); err < 0) {
            logAvError("videotoolbox device", err);
            av_buffer_unref(&hwDevice_);
        }
    }

    ctx_ = avcodec_alloc_context3(decoder);
    if (!ctx_)
        return false;
    ctx_->opaque = this;
    if (hwDevice_)
        ctx_->hw_device_ctx = av_buffer_ref(hwDevice_);
    ctx_->get_format = chooseFormat;
    ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx_->thread_count = hwDevice_ ? 1 : 0;
    if (int err = avcodec_open2(ctx_, decoder, nullptr); err < 0) {
        logAvError("open", err);
        close();
        return false;
    }
    pkt_ = av_packet_alloc();
    return pkt_ != nullptr;
}

bool MacVideoDecoder::decode(const CompleteFrame& in, std::shared_ptr<MacFrame>& out) {
    out.reset();
    if (av_new_packet(pkt_, static_cast<int>(in.data.size())) < 0)
        return false;
    std::memcpy(pkt_->data, in.data.data(), in.data.size());
    pkt_->pts = in.frameId;
    if (in.type == FrameType::Key)
        pkt_->flags |= AV_PKT_FLAG_KEY;
    captureTs_[in.frameId % captureTs_.size()] = in.captureTsUs;

    int err = avcodec_send_packet(ctx_, pkt_);
    av_packet_unref(pkt_);
    if (err < 0) {
        logAvError("send_packet", err);
        return false;
    }

    AVFrame* frame = av_frame_alloc();
    if (!frame)
        return false;
    err = avcodec_receive_frame(ctx_, frame);
    if (err == AVERROR(EAGAIN)) {
        av_frame_free(&frame);
        return true;
    }
    if (err < 0) {
        logAvError("receive_frame", err);
        av_frame_free(&frame);
        return false;
    }

    AVFrame* software = nullptr;
    AVFrame* source = frame;
    if (frame->format == AV_PIX_FMT_VIDEOTOOLBOX) {
        software = av_frame_alloc();
        if (!software || av_hwframe_transfer_data(software, frame, 0) < 0) {
            log::error("mac decoder: videotoolbox transfer failed\n");
            av_frame_free(&software);
            av_frame_free(&frame);
            return false;
        }
        software->pts = frame->pts;
        av_frame_free(&frame);
        source = software;
    }

    auto converted = std::make_shared<MacFrame>();
    const bool ok = convertToBgra(source, sws_, swsWidth_, swsHeight_, swsFormat_, *converted);
    if (ok) {
        converted->frameId = static_cast<uint32_t>(source->pts);
        converted->captureTsUs = captureTs_[converted->frameId % captureTs_.size()];
        out = std::move(converted);
    }
    av_frame_free(&source);
    return ok;
}

void MacDecoder::start(std::function<void()> onFrame) {
    stop();
    onFrame_ = std::move(onFrame);
    run_ = true;
    th_ = std::thread(&MacDecoder::loop, this);
}

void MacDecoder::stop() {
    if (!run_.exchange(false))
        return;
    if (th_.joinable())
        th_.join();
    frames.take();
}

void MacDecoder::loop() {
    MacVideoDecoder decoder;
    Codec codec = Codec::Hevc;
    bool ready = false;
    int failures = 0;
    bool hardware = true;
    auto& stats = client_.stats;

    while (run_) {
        CompleteFrame in;
        if (!client_.popCompressedFrame(in, 50))
            continue;

        if (!ready || codec != in.codec) {
            ready = in.type == FrameType::Key && decoder.init(in.codec, hardware);
            if (!ready && hardware) {
                hardware = false;
                ready = in.type == FrameType::Key && decoder.init(in.codec, false);
            }
            if (!ready) {
                client_.requestKeyFrame();
                continue;
            }
            codec = in.codec;
            failures = 0;
        }

        const uint64_t t0 = nowUs();
        std::shared_ptr<MacFrame> out;
        if (!decoder.decode(in, out)) {
            decoder.close();
            ready = false;
            client_.requestKeyFrame();
            if (hardware && ++failures >= 3)
                hardware = false;
            continue;
        }
        failures = 0;
        if (!out)
            continue;
        const uint64_t t1 = nowUs();
        ++stats.framesDecoded;
        stats.videoWidth = out->width;
        stats.videoHeight = out->height;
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
