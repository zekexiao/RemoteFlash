// Shared session holder for the Android mobile client (Kotlin and Flutter
// embeddings alike). One holder per connection: the session runs its own
// libuv network thread, the decode loop here feeds reassembled frames into
// MediaCodec configured onto the ANativeWindow - compressed bytes in, pixels
// on screen, nothing ever copied through the CPU.
//
// The struct is binding-agnostic: the JNI shim uses it for surface passing,
// the FFI layer uses it for everything Dart can drive directly.
#pragma once

#include <android/log.h>
#include <android/native_window.h>

#include <atomic>
#include <mutex>
#include <thread>

#include "mediacodec_decoder.h"
#include "remoteflash/clock.h"
#include "stream_client.h"

#define RF_LOG_TAG "rf_jni"
#define RF_LOGI(...) __android_log_print(ANDROID_LOG_INFO, RF_LOG_TAG, __VA_ARGS__)

struct SessionHolder {
    remoteflash::StreamClient client;
    std::thread decodeThread;
    std::atomic<bool> decodeRun{false};
    std::mutex windowMutex;
    ANativeWindow* window = nullptr;  // reference held; null when no surface

    void decodeLoop() {
        remoteflash::MediaCodecDecoder decoder;
        ANativeWindow* decoderWindow = nullptr;
        auto& stats = client.stats;
        bool awaitingKey = false;  // reference chain broken; skip until key frame

        while (decodeRun) {
            remoteflash::CompleteFrame in;
            if (!client.popCompressedFrame(in, 50))
                continue;

            ANativeWindow* window;
            {
                std::lock_guard lk(windowMutex);
                window = this->window;
            }
            if (!window)
                continue;  // no surface yet; the stream restarts on a key frame

            if (!decoder.ready() || decoder.codec() != in.codec || decoderWindow != window) {
                if (in.type != remoteflash::FrameType::Key || !decoder.init(in.codec, window)) {
                    client.requestKeyFrame();
                    continue;
                }
                decoderWindow = window;
                awaitingKey = false;
                RF_LOGI("decoder initialized for codec %d", static_cast<int>(in.codec));
            }

            if (awaitingKey && in.type != remoteflash::FrameType::Key)
                continue;

            const uint64_t t0 = remoteflash::nowUs();
            const auto result = decoder.decode(in, [&](uint64_t captureTsUs) {
                const uint64_t t1 = remoteflash::nowUs();
                ++stats.framesDecoded;
                const int64_t latency =
                    static_cast<int64_t>(t1) - static_cast<int64_t>(client.toLocalUs(captureTsUs));
                const uint64_t latencyUs = static_cast<uint64_t>(std::max<int64_t>(latency, 0));
                stats.decodedLatencyUs += latencyUs;
                const uint64_t smooth = stats.currentDecodedLatencyUs.load();
                stats.currentDecodedLatencyUs = smooth ? (smooth * 7 + latencyUs) / 8 : latencyUs;
                ++stats.framesRendered;  // released to the surface == rendered here
                stats.renderLatencyUs += latencyUs;
            });
            using FeedResult = remoteflash::MediaCodecDecoder::FeedResult;
            if (result == FeedResult::Fatal) {
                decoder.close();
                decoderWindow = nullptr;
                awaitingKey = false;
                client.requestKeyFrame();
                continue;
            }
            if (result == FeedResult::Behind) {
                // Decoder is slower than the stream. Dropping broke the
                // reference chain, so skip everything until a key frame -
                // but leave the codec alone: what is already inside still
                // decodes and displays, and a reset would only guarantee the
                // same starvation on the next frame.
                if (!awaitingKey || in.type == remoteflash::FrameType::Key)
                    client.requestKeyFrame();
                awaitingKey = true;
                continue;
            }
            awaitingKey = false;
            const uint64_t t1 = remoteflash::nowUs();
            stats.decodeTimeUs += t1 - t0;
            if (decoder.width() > 0) {
                stats.videoWidth = decoder.width();
                stats.videoHeight = decoder.height();
            }
        }
        decoder.close();
    }

    void startDecode() {
        stopDecode();
        decodeRun = true;
        decodeThread = std::thread(&SessionHolder::decodeLoop, this);
    }

    void stopDecode() {
        if (!decodeRun.exchange(false))
            return;
        if (decodeThread.joinable())
            decodeThread.join();
    }

    void setWindow(ANativeWindow* win) {
        std::lock_guard lk(windowMutex);
        if (window)
            ANativeWindow_release(window);
        window = win;
    }

    void shutdown() {
        stopDecode();
        client.stop();
        setWindow(nullptr);
    }
};

inline SessionHolder* rfHolder(long long h) {
    return reinterpret_cast<SessionHolder*>(h);
}
