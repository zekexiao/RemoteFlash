// JNI bridge between the Kotlin app and the platform-neutral remoteflash
// session. One SessionHolder per connection; the app drives a single
// connection at a time but the holder model imposes no such limit.
//
// Threading: the session spawns its own libuv network thread. The decode
// loop runs on a dedicated thread here, feeding reassembled frames into
// MediaCodec configured onto the SurfaceView's ANativeWindow - compressed
// bytes in, pixels on screen, nothing ever copied through the CPU.

#include <jni.h>

#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

#include "mediacodec_decoder.h"
#include "remoteflash/clock.h"
#include "stream_client.h"

#define LOG_TAG "rf_jni"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

namespace {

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
                LOGI("decoder initialized for codec %d", static_cast<int>(in.codec));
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

SessionHolder* holder(jlong h) {
    return reinterpret_cast<SessionHolder*>(h);
}

jstring str(JNIEnv* env, const std::optional<std::string>& s) {
    return s ? env->NewStringUTF(s->c_str()) : nullptr;
}

}  // namespace

extern "C" {

JNIEXPORT jlong JNICALL Java_com_remoteflash_mobile_NativeSession_create(JNIEnv*, jclass) {
    return reinterpret_cast<jlong>(new SessionHolder());
}

JNIEXPORT void JNICALL Java_com_remoteflash_mobile_NativeSession_destroy(JNIEnv*, jclass, jlong h) {
    auto* s = holder(h);
    if (s) {
        s->shutdown();
        delete s;
    }
}

JNIEXPORT jboolean JNICALL Java_com_remoteflash_mobile_NativeSession_start(JNIEnv* env, jclass, jlong h,
                                                                           jstring host, jint port, jstring password,
                                                                           jstring relay, jstring id,
                                                                           jboolean forceRelay, jint codecCaps) {
    auto* s = holder(h);
    if (!s)
        return JNI_FALSE;
    if (codecCaps != 0)
        s->client.setCodecCaps(static_cast<uint8_t>(codecCaps));
    const auto get = [&](jstring j) {
        const char* p = env->GetStringUTFChars(j, nullptr);
        std::string out = p ? p : "";
        env->ReleaseStringUTFChars(j, p);
        return out;
    };
    const bool ok = s->client.start(get(host), static_cast<uint16_t>(port), get(password), get(relay), get(id),
                                    forceRelay == JNI_TRUE);
    if (ok)
        s->startDecode();
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_com_remoteflash_mobile_NativeSession_stop(JNIEnv*, jclass, jlong h) {
    if (auto* s = holder(h)) {
        s->stopDecode();
        s->client.stop();
    }
}

JNIEXPORT void JNICALL Java_com_remoteflash_mobile_NativeSession_setSurface(JNIEnv* env, jclass, jlong h,
                                                                            jobject surface) {
    auto* s = holder(h);
    if (!s)
        return;
    ANativeWindow* win = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    s->setWindow(win);  // takes over the reference; null clears
    s->client.requestKeyFrame();  // surface change always means decoder reinit
}

JNIEXPORT void JNICALL Java_com_remoteflash_mobile_NativeSession_mouseMove(JNIEnv*, jclass, jlong h, jfloat x,
                                                                           jfloat y) {
    if (auto* s = holder(h))
        s->client.postMouseMove(x, y);
}

JNIEXPORT void JNICALL Java_com_remoteflash_mobile_NativeSession_mouseButton(JNIEnv*, jclass, jlong h, jint button,
                                                                             jboolean down, jfloat x, jfloat y) {
    if (auto* s = holder(h))
        s->client.postMouseButton(button, down == JNI_TRUE, x, y);
}

JNIEXPORT void JNICALL Java_com_remoteflash_mobile_NativeSession_wheel(JNIEnv*, jclass, jlong h, jint deltaY) {
    if (auto* s = holder(h))
        s->client.postWheel(deltaY);
}

JNIEXPORT void JNICALL Java_com_remoteflash_mobile_NativeSession_key(JNIEnv*, jclass, jlong h, jint scan,
                                                                     jboolean down) {
    if (auto* s = holder(h))
        s->client.postKey(scan, down == JNI_TRUE);
}

JNIEXPORT void JNICALL Java_com_remoteflash_mobile_NativeSession_postText(JNIEnv* env, jclass, jlong h,
                                                                          jstring text) {
    auto* s = holder(h);
    if (!s)
        return;
    const char* p = env->GetStringUTFChars(text, nullptr);
    if (p) {
        LOGI("postText: %s", p);
        s->client.postText(p);
        env->ReleaseStringUTFChars(text, p);
    }
}

JNIEXPORT void JNICALL Java_com_remoteflash_mobile_NativeSession_setSessionConfig(JNIEnv*, jclass, jlong h,
                                                                                  jint bitrateMbps, jint fps) {
    if (auto* s = holder(h))
        s->client.setSessionConfig(static_cast<uint32_t>(bitrateMbps), static_cast<int>(fps), true);
}

JNIEXPORT void JNICALL Java_com_remoteflash_mobile_NativeSession_postClipboard(JNIEnv* env, jclass, jlong h,
                                                                               jstring text) {
    auto* s = holder(h);
    if (!s)
        return;
    const char* p = env->GetStringUTFChars(text, nullptr);
    if (p) {
        s->client.postClipboardText(p);
        env->ReleaseStringUTFChars(text, p);
    }
}

JNIEXPORT jstring JNICALL Java_com_remoteflash_mobile_NativeSession_fetchClipboard(JNIEnv* env, jclass, jlong h) {
    auto* s = holder(h);
    if (!s)
        return nullptr;
    return str(env, s->client.fetchClipboardText());
}

// Fills `out` with a stats snapshot, draining the per-second accumulators
// exactly like the desktop stats timer does. Layout:
//   0 framesDecoded/s  1 framesRendered/s  2 bits/s(raw bytes*8 accumulator)
//   3 rttUs  4 videoWidth  5 videoHeight  6 decodeTimeUs(sum)  7 decodedLatencyUs(sum)
//   8 packetsLost(total)  9 lossEvents(total)  10 backlogDrops(total)  11 nacksSent(total)
//   12 cursorX  13 cursorY  14 cursorVisible  15 cursorShape
JNIEXPORT jboolean JNICALL Java_com_remoteflash_mobile_NativeSession_fillStats(JNIEnv* env, jclass, jlong h,
                                                                               jlongArray out) {
    auto* s = holder(h);
    if (!s || env->GetArrayLength(out) < 16)
        return JNI_FALSE;
    auto& st = s->client.stats;
    jlong v[16];
    v[0] = static_cast<jlong>(st.framesDecoded.exchange(0));
    v[1] = static_cast<jlong>(st.framesRendered.exchange(0));
    v[2] = static_cast<jlong>(st.bytes.exchange(0));
    v[3] = static_cast<jlong>(st.rttUs.load());
    v[4] = st.videoWidth.load();
    v[5] = st.videoHeight.load();
    v[6] = static_cast<jlong>(st.decodeTimeUs.exchange(0));
    v[7] = static_cast<jlong>(st.decodedLatencyUs.exchange(0));
    v[8] = static_cast<jlong>(st.packetsLost.load());
    v[9] = static_cast<jlong>(st.lossEvents.load());
    v[10] = static_cast<jlong>(st.backlogDrops.load());
    v[11] = static_cast<jlong>(st.nacksSent.load());
    v[12] = st.cursorX.load();
    v[13] = st.cursorY.load();
    v[14] = st.cursorVisible.load() ? 1 : 0;
    v[15] = st.cursorShape.load();
    env->SetLongArrayRegion(out, 0, 16, v);
    return JNI_TRUE;
}

}  // extern "C"
