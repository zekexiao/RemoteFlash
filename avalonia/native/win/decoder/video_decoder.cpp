#include "video_decoder.h"

#include <d3d11.h>

#include <cstdio>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/pixdesc.h>
}

#include "remoteflash/log.h"

namespace remoteflash {

namespace {

void logAvError(const char* what, int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(err, buf, sizeof(buf));
    remoteflash::log::error("decoder: %s: %s\n", what, buf);
}

// Number of pictures the renderer may hold on to beyond the decoder's needs.
constexpr int kExtraFrames = 4;

// Picks the output format for one stream. Hardware is preferred, but 4:4:4 has
// no D3D11VA decoder on desktop GPUs, so those streams fall back to system
// memory and the renderer uploads the planes.
AVPixelFormat getFormat(AVCodecContext* c, const AVPixelFormat* fmts) {
    const auto* self = static_cast<const VideoDecoder*>(c->opaque);
    if (!self || self->allowHardware()) {
        for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p) {
            if (*p != AV_PIX_FMT_D3D11)
                continue;
            AVBufferRef* frames = nullptr;
            if (avcodec_get_hw_frames_parameters(c, c->hw_device_ctx, AV_PIX_FMT_D3D11, &frames) < 0)
                break;
            auto* fc = reinterpret_cast<AVHWFramesContext*>(frames->data);
            // The renderer samples the decoder's textures directly.
            static_cast<AVD3D11VAFramesContext*>(fc->hwctx)->BindFlags |= D3D11_BIND_SHADER_RESOURCE;
            if (fc->initial_pool_size > 0)
                fc->initial_pool_size += kExtraFrames;
            if (av_hwframe_ctx_init(frames) < 0) {
                av_buffer_unref(&frames);
                break;
            }
            av_buffer_unref(&c->hw_frames_ctx);
            c->hw_frames_ctx = frames;
            return AV_PIX_FMT_D3D11;
        }
        remoteflash::log::warn("decoder: no D3D11 hardware decoding for this stream, using software\n");
    }
    // A 4:2:0 stream never offers 4:4:4, so preferring it here cannot
    // silently downgrade a normal stream.
    for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p)
        if (*p == AV_PIX_FMT_YUV444P)
            return AV_PIX_FMT_YUV444P;
    for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p)
        if (*p == AV_PIX_FMT_YUV420P)
            return AV_PIX_FMT_YUV420P;
    return AV_PIX_FMT_NONE;
}

}  // namespace

DecodedFrame::~DecodedFrame() {
    av_frame_free(&frame);
}

VideoDecoder::~VideoDecoder() {
    close();
}

void VideoDecoder::close() {
    avcodec_free_context(&ctx_);
    av_packet_free(&pkt_);
    av_buffer_unref(&hwDevice_);
}

bool VideoDecoder::init(Codec codec, void* d3d11Device, bool allowHardware) {
    close();
    codec_ = codec;
    allowHardware_ = allowHardware;
    const AVCodec* dec = avcodec_find_decoder(codec == Codec::Hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
    if (!dec)
        return false;

    if (allowHardware_) {
        hwDevice_ = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
        if (!hwDevice_)
            return false;
        auto* device = static_cast<ID3D11Device*>(d3d11Device);
        auto* d3d = static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(hwDevice_->data)->hwctx);
        d3d->device = device;
        device->AddRef();
        if (int err = av_hwdevice_ctx_init(hwDevice_); err < 0) {
            logAvError("hwdevice init", err);
            close();
            return false;
        }
    }

    ctx_ = avcodec_alloc_context3(dec);
    if (!ctx_)
        return false;
    ctx_->opaque = this;
    if (hwDevice_)
        ctx_->hw_device_ctx = av_buffer_ref(hwDevice_);
    ctx_->get_format = getFormat;
    ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    // Hardware decoding keeps one thread; software 4:4:4 needs the cores.
    ctx_->thread_count = allowHardware_ ? 1 : 0;
    if (int err = avcodec_open2(ctx_, dec, nullptr); err < 0) {
        logAvError("open", err);
        close();
        return false;
    }
    pkt_ = av_packet_alloc();
    return true;
}

bool VideoDecoder::decode(const CompleteFrame& in, std::shared_ptr<DecodedFrame>& out) {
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

    AVFrame* f = av_frame_alloc();
    err = avcodec_receive_frame(ctx_, f);
    if (err == AVERROR(EAGAIN)) {
        av_frame_free(&f);
        return true;
    }
    if (err < 0) {
        logAvError("receive_frame", err);
        av_frame_free(&f);
        return false;
    }
    // Hardware frames stay as D3D11 textures; software frames are planar YUV
    // that the renderer uploads.
    const auto format = static_cast<AVPixelFormat>(f->format);
    if (format != AV_PIX_FMT_D3D11 && format != AV_PIX_FMT_YUV444P && format != AV_PIX_FMT_YUV420P) {
        remoteflash::log::error("decoder: unsupported pixel format %s\n", av_get_pix_fmt_name(format));
        av_frame_free(&f);
        return false;
    }
    out = std::make_shared<DecodedFrame>();
    out->frame = f;
    out->frameId = static_cast<uint32_t>(f->pts);
    out->captureTsUs = captureTs_[out->frameId % captureTs_.size()];
    return true;
}

}  // namespace remoteflash
