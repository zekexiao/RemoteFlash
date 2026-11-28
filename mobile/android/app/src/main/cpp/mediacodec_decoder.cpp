#include "mediacodec_decoder.h"

#include <android/log.h>
#include <cstring>

#define LOG_TAG "rf_decode"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

namespace remoteflash {

bool MediaCodecDecoder::init(Codec codec, ANativeWindow* window) {
    close();
    const char* mime = codec == Codec::Hevc ? "video/hevc" : "video/avc";
    codec_ = AMediaCodec_createDecoderByType(mime);
    if (!codec_) {
        LOGE("no decoder for %s", mime);
        return false;
    }
    AMediaFormat* format = AMediaFormat_new();
    AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime);
    // Canvas size hint only; the real dimensions arrive with
    // INFO_OUTPUT_FORMAT_CHANGED once the parameter sets are parsed.
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, 3840);
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, 2160);
    // Low-latency decode is the whole point of this application.
    AMediaFormat_setInt32(format, "low-latency", 1);
    const media_status_t st = AMediaCodec_configure(codec_, format, window, nullptr, 0);
    AMediaFormat_delete(format);
    if (st != AMEDIA_OK) {
        LOGE("configure failed: %d", st);
        close();
        return false;
    }
    if (AMediaCodec_start(codec_) != AMEDIA_OK) {
        LOGE("start failed");
        close();
        return false;
    }
    codecType_ = codec;
    width_ = height_ = 0;
    return true;
}

void MediaCodecDecoder::close() {
    if (codec_) {
        AMediaCodec_stop(codec_);
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
    }
    width_ = height_ = 0;
}

bool MediaCodecDecoder::decode(const CompleteFrame& in, const std::function<void(uint64_t)>& onOutput) {
    if (!codec_ || in.data.empty())
        return false;

    // Feed the whole frame as one input buffer. A backed-up codec (input
    // starved over several frames) means we are falling behind; resetting
    // onto the next key frame beats adding latency.
    const ssize_t idx = AMediaCodec_dequeueInputBuffer(codec_, 3000);
    if (idx < 0) {
        LOGW("input starved, treating as fatal");
        return false;
    }
    size_t cap = 0;
    uint8_t* buf = AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(idx), &cap);
    if (!buf || cap < in.data.size()) {
        LOGE("input buffer too small: %zu < %zu", cap, in.data.size());
        return false;
    }
    std::memcpy(buf, in.data.data(), in.data.size());
    const media_status_t st = AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(idx), 0, in.data.size(),
                                                           static_cast<int64_t>(in.captureTsUs), 0);
    if (st != AMEDIA_OK) {
        LOGE("queueInputBuffer failed: %d", st);
        return false;
    }
    return drain(onOutput);
}

bool MediaCodecDecoder::drain(const std::function<void(uint64_t)>& onOutput) {
    for (;;) {
        AMediaCodecBufferInfo info;
        const ssize_t out = AMediaCodec_dequeueOutputBuffer(codec_, &info, 0);
        if (out == AMEDIACODEC_INFO_TRY_AGAIN_LATER)
            return true;
        if (out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* fmt = AMediaCodec_getOutputFormat(codec_);
            if (fmt) {
                AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, &width_);
                AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, &height_);
                AMediaFormat_delete(fmt);
            }
            continue;
        }
        if (out < 0)
            return true;  // other transient infos (e.g. output buffers changed)
        // Rendering to the configured surface: no buffer data ever leaves
        // the GPU. The timestamp round-trips the capture clock.
        AMediaCodec_releaseOutputBuffer(codec_, static_cast<size_t>(out), true);
        if (onOutput)
            onOutput(static_cast<uint64_t>(info.presentationTimeUs));
    }
}

}  // namespace remoteflash
