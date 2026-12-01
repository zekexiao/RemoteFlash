#include "ffmpeg_encoder.h"

#include <algorithm>
#include <climits>
#include <string_view>
#include <utility>
#include <vector>

#include <d3d11.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/opt.h>
}

#include "dxgi_frame_source.h"
#include "remoteflash/log.h"

namespace remoteflash::media::windows {

namespace {

constexpr unsigned kVendorAmd = 0x1002;
constexpr unsigned kVendorNvidia = 0x10DE;

void logAvError(const char* what, int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(err, buf, sizeof(buf));
    remoteflash::log::error("encoder: %s: %s\n", what, buf);
}

}  // namespace

FfmpegFrame::FfmpegFrame() : frame_(av_frame_alloc()) {}
FfmpegFrame::~FfmpegFrame() {
    av_frame_free(&frame_);
}
// The D3D11 converter needs the texture, not the owning AVFrame wrapper.
void* FfmpegFrame::nativeHandle() noexcept {
    return frame_ ? frame_->data[0] : nullptr;
}

FfmpegEncoder::~FfmpegEncoder() {
    close();
}

void FfmpegEncoder::close() {
    avcodec_free_context(&ctx_);
    av_packet_free(&pkt_);
    av_buffer_unref(&hwFrames_);
    av_buffer_unref(&hwDevice_);
    pts_ = 0;
    received_ = 0;
}

bool FfmpegEncoder::initialize(const FrameSource& source, const EncoderConfig& config) {
    close();
    const auto* capture = dynamic_cast<const DxgiFrameSource*>(&source);
    ID3D11Device* device = capture ? capture->device() : nullptr;
    if (!device)
        return false;

    hwDevice_ = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (!hwDevice_)
        return false;
    auto* d3d = static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(hwDevice_->data)->hwctx);
    d3d->device = device;
    device->AddRef();
    if (int err = av_hwdevice_ctx_init(hwDevice_); err < 0) {
        logAvError("hwdevice init", err);
        return false;
    }

    hwFrames_ = av_hwframe_ctx_alloc(hwDevice_);
    if (!hwFrames_)
        return false;
    auto* fc = reinterpret_cast<AVHWFramesContext*>(hwFrames_->data);
    fc->format = AV_PIX_FMT_D3D11;
    fc->sw_format = AV_PIX_FMT_NV12;
    fc->width = config.width;
    fc->height = config.height;
    fc->initial_pool_size = 0;  // individual textures, so the video processor can target them
    static_cast<AVD3D11VAFramesContext*>(fc->hwctx)->BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (int err = av_hwframe_ctx_init(hwFrames_); err < 0) {
        logAvError("hwframes init", err);
        return false;
    }

    const bool hevc = config.codec == Codec::Hevc;
    std::vector<const char*> candidates;
    if (config.vendorId == kVendorAmd)
        candidates = {hevc ? "hevc_amf" : "h264_amf"};
    else if (config.vendorId == kVendorNvidia)
        candidates = {hevc ? "hevc_nvenc" : "h264_nvenc"};
    else
        candidates = {hevc ? "hevc_amf" : "h264_amf", hevc ? "hevc_nvenc" : "h264_nvenc"};

    for (const char* n : candidates) {
        if (open(n, config)) {
            name_ = n;
            pkt_ = av_packet_alloc();
            return true;
        }
    }
    return false;
}

bool FfmpegEncoder::open(const char* encoderName, const EncoderConfig& config) {
    const AVCodec* codec = avcodec_find_encoder_by_name(encoderName);
    if (!codec)
        return false;
    avcodec_free_context(&ctx_);
    ctx_ = avcodec_alloc_context3(codec);
    const bool amf = std::string_view(encoderName).ends_with("_amf");

    ctx_->width = config.width;
    ctx_->height = config.height;
    ctx_->time_base = {1, config.fps};
    ctx_->framerate = {config.fps, 1};
    ctx_->pix_fmt = AV_PIX_FMT_D3D11;
    ctx_->sw_pix_fmt = AV_PIX_FMT_NV12;
    ctx_->hw_device_ctx = av_buffer_ref(hwDevice_);
    ctx_->hw_frames_ctx = av_buffer_ref(hwFrames_);
    ctx_->bit_rate = config.bitrate;
    ctx_->rc_max_rate = config.bitrate;
    // About two frames of VBV: tight enough to keep frame sizes even.
    ctx_->rc_buffer_size = static_cast<int>(config.bitrate * 2 / config.fps);
    // No periodic key frames; they are sent on demand. AMF rejects huge GOPs.
    ctx_->gop_size = amf ? INT16_MAX : INT_MAX;
    ctx_->keyint_min = ctx_->gop_size;
    ctx_->max_b_frames = 0;
    ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx_->color_range = AVCOL_RANGE_MPEG;
    ctx_->colorspace = AVCOL_SPC_BT709;
    ctx_->color_primaries = AVCOL_PRI_BT709;
    ctx_->color_trc = AVCOL_TRC_BT709;

    void* p = ctx_->priv_data;
    if (amf) {
        av_opt_set(p, "usage", "ultralowlatency", 0);
        av_opt_set(p, "quality", "speed", 0);
        av_opt_set(p, "rc", "cbr", 0);
        av_opt_set(p, "forced_idr", "1", 0);
        av_opt_set(p, "header_insertion_mode", "idr", 0);  // HEVC only; ignored by H.264
        av_opt_set(p, "filler_data", "0", 0);
        av_opt_set(p, "preencode", "0", 0);
        // Frames allowed in the encoder at once before submit() blocks.
        av_opt_set(p, "async_depth", "4", 0);
    } else {
        av_opt_set(p, "preset", "p1", 0);
        av_opt_set(p, "tune", "ull", 0);
        av_opt_set(p, "rc", "cbr", 0);
        av_opt_set(p, "zerolatency", "1", 0);
        av_opt_set(p, "delay", "0", 0);
        av_opt_set(p, "forced-idr", "1", 0);
    }

    if (int err = avcodec_open2(ctx_, codec, nullptr); err < 0) {
        logAvError(encoderName, err);
        avcodec_free_context(&ctx_);
        return false;
    }
    return true;
}

FramePtr FfmpegEncoder::acquireFrame() {
    auto frame = std::make_unique<FfmpegFrame>();
    if (!frame->valid() || av_hwframe_get_buffer(hwFrames_, frame->get(), 0) < 0)
        return {};
    return frame;
}

bool FfmpegEncoder::submit(Frame& frame, bool forceKey, uint64_t captureTsUs) {
    AVFrame* native = static_cast<FfmpegFrame&>(frame).get();
    native->pts = pts_++;
    native->pict_type = forceKey ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    if (forceKey)
        native->flags |= AV_FRAME_FLAG_KEY;
    else
        native->flags &= ~AV_FRAME_FLAG_KEY;
    captureTs_[static_cast<size_t>(native->pts) % captureTs_.size()] = captureTsUs;

    if (int err = avcodec_send_frame(ctx_, native); err < 0) {
        logAvError("send_frame", err);
        return false;
    }
    return true;
}

bool FfmpegEncoder::supportsRuntimeBitrate() const {
    return std::string_view(name_).ends_with("_nvenc");
}

bool FfmpegEncoder::setBitrate(int64_t bitrate) {
    if (!ctx_ || !supportsRuntimeBitrate() || bitrate <= 0)
        return false;
    ctx_->bit_rate = bitrate;
    ctx_->rc_max_rate = bitrate;
    const int fps = std::max(1, ctx_->framerate.num / std::max(1, ctx_->framerate.den));
    ctx_->rc_buffer_size = static_cast<int>(bitrate * 2 / fps);
    return true;
}

bool FfmpegEncoder::poll(const Output& out) {
    for (;;) {
        const int err = avcodec_receive_packet(ctx_, pkt_);
        if (err == AVERROR(EAGAIN) || err == AVERROR_EOF)
            return true;
        if (err < 0) {
            logAvError("receive_packet", err);
            return false;
        }
        out({pkt_->data, static_cast<size_t>(pkt_->size)}, (pkt_->flags & AV_PKT_FLAG_KEY) != 0,
            captureTs_[static_cast<size_t>(pkt_->pts) % captureTs_.size()]);
        av_packet_unref(pkt_);
        ++received_;
    }
}

}  // namespace remoteflash::media::windows
