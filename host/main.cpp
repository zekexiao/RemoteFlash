#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "clipboard_sync.h"
#include "desktop.h"
#include "device_id.h"
#include "host_network.h"
#include "input_inject.h"
#include "passwords.h"
#include "media/media.h"
#include "media/windows_media.h"
#include "remoteflash/known_hosts.h"
#include "state_dir.h"

#include <iostream>
#include "shared_state.h"
#include "remoteflash/log.h"
#include "remoteflash/adaptive.h"
#include "remoteflash/clock.h"
#include "remoteflash/crypto.h"
#include "remoteflash/packetizer.h"
#include "remoteflash/protocol.h"
#include "remoteflash/relay_protocol.h"
#include "remoteflash/uv_socket.h"

using namespace remoteflash;
using namespace remoteflash::media;

HostSharedState g_shared;

namespace {

BOOL WINAPI onConsoleCtrl(DWORD) {
    g_shared.run = false;
    return TRUE;
}

struct Options {
    uint16_t port = kDefaultPort;
    int fps = 144;
    int bitrateMbps = 30;
    Codec codec = Codec::Hevc;
    ChromaMode chroma = ChromaMode::Yuv420;
    int monitor = 0;
    bool adaptive = true;
    std::string password;
    std::string permanentPassword;
    std::string tempPasswordMode;
    std::string relay;
    std::string relayKey;
    std::string accountCert;
    std::string id;
    std::string stateDir;
    bool forceRelay = false;
    // Developer console mode launches a non-SYSTEM host inside an already
    // restricted state directory; the host must not harden it again or the
    // invoking user loses write access to identity.key.
    bool noHardenState = false;
};

bool parseArgs(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
        if (a == "--port" && v)
            o.port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (a == "--fps" && v)
            o.fps = std::atoi(argv[++i]);
        else if (a == "--bitrate" && v)
            o.bitrateMbps = std::atoi(argv[++i]);
        else if (a == "--monitor" && v)
            o.monitor = std::atoi(argv[++i]);
        else if (a == "--codec" && v) {
            const std::string c = argv[++i];
            if (c == "h264")
                o.codec = Codec::H264;
            else if (c == "hevc")
                o.codec = Codec::Hevc;
            else
                return false;
        } else if (a == "--chroma" && v) {
            if (!parseChromaMode(argv[++i], o.chroma))
                return false;
        } else if (a == "--password" && v)
            o.password = argv[++i];
        else if (a == "--permanent-password" && v)
            o.permanentPassword = argv[++i];
        else if (a == "--temp-password-mode" && v)
            o.tempPasswordMode = argv[++i];
        else if (a == "--relay" && v)
            o.relay = argv[++i];
        else if (a == "--relay-key" && v)
            o.relayKey = argv[++i];
        else if (a == "--account-cert" && v)
            o.accountCert = argv[++i];
        else if (a == "--id" && v)
            o.id = argv[++i];
        else if (a == "--state-dir" && v)
            o.stateDir = argv[++i];
        else if (a == "--no-adaptive")
            o.adaptive = false;
        else if (a == "--force-relay")
            o.forceRelay = true;
        else if (a == "--no-harden-state")
            o.noHardenState = true;
        else
            return false;
    }
    // The portable control center passes the deployment access key through the
    // environment so it never appears in a process command line (WMI, Task
    // Manager). An explicit --relay-key still wins; the service and the tests
    // keep using it.
    if (o.relayKey.empty()) {
        if (const char* env = std::getenv("REMOTEFLASH_HOST_RELAY_KEY"))
            o.relayKey = env;
    }
    if (!o.password.empty()) {
        if (o.password.size() != 6)
            return false;
        for (char c : o.password)
            if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'z'))
                return false;
    }
    if (!o.id.empty()) {
        if (o.id.size() != remoteflash::relay::kIdSize || !remoteflash::relay::validId(o.id.c_str()))
            return false;
    }
    if (!o.tempPasswordMode.empty() && o.tempPasswordMode != "after-use" && o.tempPasswordMode != "daily")
        return false;
    if (o.forceRelay && o.relay.empty())
        return false;
    if ((!o.relayKey.empty() || !o.accountCert.empty()) && o.relay.empty())
        return false;
    return o.fps > 0 && o.fps <= 1000 && o.bitrateMbps > 0 && o.port != 0;
}

struct HostPipeline {
    const Options& opt;
    UvSocket& sock;
    ClientState& state;
    SendStore& store;
    SendStore* storePtr;
    const uint16_t session;
    std::atomic<uint64_t>& videoSeq;
    std::unique_ptr<FrameSource> capture;
    std::unique_ptr<PixelConverter> converter;
    std::unique_ptr<VideoEncoder> encoder;
    FramePtr lastFrame;
    bool pipelineReady = false;
    bool pendingKey = false;
    // Key frame production cooldown. A stalled client re-asks constantly; each
    // key frame is tens of times larger than a delta frame, so answering every
    // request floods the exact link whose congestion caused the stall - a
    // self-sustaining collapse. Requests arriving inside the cooldown are
    // dropped; the client re-asks on its own schedule.
    uint64_t lastKeyProducedUs = 0;
    uint64_t lastEncoderReinitUs = 0;
    bool hadClient = false;
    uint32_t nextFrameId = 0;
    std::optional<uint32_t> lastSentId;
    uint64_t lastSendUs = 0, lastHealUs = 0, lastCaptureUs = 0, nextSendUs = 0;
    const uint64_t maxBitrate;
    AdaptiveController adaptive;
    uint64_t targetBitrate;
    int targetFps;
    uint16_t fecGroupSize = 0;  // 0 = no parity; data fragments per parity group
    uint64_t frameIntervalUs;
    EncoderConfig encoderCfg;
    uint64_t encoderBitrate = 0;
    int encoderFps = 0;
    uint64_t seenFeedbackSeq = 0;
    uint64_t hostBytesSinceFeedback = 0;

    uint64_t statFrames = 0, statBytes = 0, statEncodeUs = 0, statSendFailures = 0, statConvertUs = 0,
             statStartUs = nowUs();

    static AdaptiveConfig makeAdaptiveConfig(const Options& opt, uint64_t maxBitrate) {
        AdaptiveConfig adaptiveCfg;
        adaptiveCfg.maxBitrate = maxBitrate;
        adaptiveCfg.initialBitrate = std::min<uint64_t>(maxBitrate, 8'000'000);
        adaptiveCfg.maxFps = opt.fps;
        adaptiveCfg.minFps = std::min(30, opt.fps);
        return adaptiveCfg;
    }

    HostPipeline(const Options& options, std::unique_ptr<FrameSource> capture_,
                 std::unique_ptr<PixelConverter> converter_, std::unique_ptr<VideoEncoder> encoder_, UvSocket& sock_,
                 ClientState& state_, SendStore& store_, uint16_t session_, std::atomic<uint64_t>& videoSeq_)
        : opt(options),
          sock(sock_),
          state(state_),
          store(store_),
          storePtr(&store_),
          session(session_),
          videoSeq(videoSeq_),
          capture(std::move(capture_)),
          converter(std::move(converter_)),
          encoder(std::move(encoder_)),
          maxBitrate(static_cast<uint64_t>(opt.bitrateMbps) * 1'000'000),
          adaptive(makeAdaptiveConfig(opt, maxBitrate)),
          targetBitrate(opt.adaptive ? adaptive.bitrate() : maxBitrate),
          targetFps(opt.fps),
          frameIntervalUs(1'000'000 / static_cast<uint64_t>(targetFps)) {}

    void run() {
        while (g_shared.run) {
            VideoSink sink;
            CryptoKey clientTxKey{};
            bool clientEncrypted = false;
            Feedback feedback{};
            uint64_t feedbackSeq = 0;
            if (!snapshotSession(sink, clientTxKey, clientEncrypted, feedback, feedbackSeq))
                continue;
            updateTargets(feedback, feedbackSeq);
            if (!adaptEncoder())
                continue;
            if (!ensurePipeline())
                continue;
            captureAndSubmit();
            drainEncoder(sink, clientTxKey);
            printStats();
        }
    }

    bool snapshotSession(VideoSink& sink, CryptoKey& clientTxKey, bool& clientEncrypted, Feedback& feedback,
                         uint64_t& feedbackSeq) {
        {
            std::lock_guard lk(state.m);
            const uint64_t now = nowUs();
            if (!state.active || !state.encrypted || !state.sink.valid()) {
                hadClient = false;
            } else {
                sink = state.sink;
                clientEncrypted = state.encrypted;
                clientTxKey = state.txKey;
                feedback = state.feedback;
                feedbackSeq = state.feedbackSeq;
                hadClient = true;
                pendingKey |= std::exchange(state.keyRequested, false);
                // Heal a lost tail frame: the screen went static, yet a Hello
                // sent after our last frame says the client never got it.
                if (lastSentId && state.lastFrameId != lastSentId && state.lastHelloUs > lastSendUs + 50'000 &&
                    now - lastHealUs > 500'000) {
                    pendingKey = true;
                    lastHealUs = now;
                }
            }
        }
        if (!hadClient || !clientEncrypted) {
            Sleep(20);
            return false;
        }

        return true;
    }

    void updateTargets(const Feedback& feedback, uint64_t feedbackSeq) {
        if (opt.adaptive && feedbackSeq != seenFeedbackSeq) {
            seenFeedbackSeq = feedbackSeq;
            Feedback sample = feedback;
            const uint64_t reportedTotal = static_cast<uint64_t>(sample.packetsReceived) + sample.packetsLost;
            if (reportedTotal < 10 && hostBytesSinceFeedback > 100'000) {
                // A static screen and a blackholed video path both look like
                // "no packets" on the client. The host knows whether it actually
                // emitted video; if it did, treat the silence as severe loss.
                sample.packetsReceived = static_cast<uint32_t>(reportedTotal);
                sample.packetsLost = static_cast<uint32_t>(reportedTotal + 100);
            }
            hostBytesSinceFeedback = 0;
            adaptive.update(sample, nowUs());
            // FEC level follows the downlink loss the client reports. Parity
            // repairs isolated loss without waiting the retransmit RTT, which
            // is what latency-sensitive input on a lossy link needs.
            {
                const uint64_t reported = static_cast<uint64_t>(sample.packetsReceived) + sample.packetsLost;
                const uint32_t permille =
                    reported ? static_cast<uint32_t>(static_cast<uint64_t>(sample.packetsLost) * 1000 / reported) : 0;
                fecGroupSize = permille >= 100 ? 4 : permille >= 40 ? 6 : permille >= 10 ? 10 : 0;
            }
            const uint64_t newBitrate = adaptive.bitrate();
            const int newFps = adaptive.fps();
            if (newBitrate != targetBitrate || newFps != targetFps) {
                const uint64_t total = static_cast<uint64_t>(sample.packetsReceived) + sample.packetsLost;
                const double lossPct = total ? 100.0 * static_cast<double>(sample.packetsLost) / total : 0.0;
                targetBitrate = newBitrate;
                targetFps = newFps;
                frameIntervalUs = 1'000'000 / static_cast<uint64_t>(targetFps);
                remoteflash::log::info(
                    "adapt target: %.1f Mbps @ %d fps (loss %.1f%%, frames lost %u, rtt %.1f ms, latency %.1f ms)\n",
                    static_cast<double>(targetBitrate) / 1e6, targetFps, lossPct, sample.framesLost,
                    sample.rttUs / 1000.0, sample.latencyUs / 1000.0);
            }
        }
        // Client caps clamp whatever the adaptive controller (or the static
        // configuration) demands. The host's own limits were the ceiling when
        // the targets were produced, so the client can only tighten further.
        if (const uint32_t capMbps = g_shared.clientCapBitrateMbps.load()) {
            const uint64_t cap = std::min<uint64_t>(maxBitrate, static_cast<uint64_t>(capMbps) * 1'000'000);
            if (targetBitrate > cap)
                targetBitrate = cap;
        }
        if (const int capFps = g_shared.clientCapFps.load()) {
            const int cap = std::min(opt.fps, capFps);
            if (targetFps > cap) {
                targetFps = cap;
                frameIntervalUs = 1'000'000 / static_cast<uint64_t>(targetFps);
            }
        }
    }

    bool consumeKeyRequest(uint64_t ts) {
        if (!std::exchange(pendingKey, false))
            return false;
        const uint64_t ref = std::max(lastKeyProducedUs, lastEncoderReinitUs);
        if (ref != 0 && ts - ref < 400'000)
            return false;
        lastKeyProducedUs = ts;
        return true;
    }

    bool reinitEncoder() {
        // Reopening only the encoder/converter keeps the active capture stream
        // alive; the first submitted frame is forced to IDR so the decoder
        // resynchronizes.
        lastFrame.reset();
        encoder->close();
        converter->reset();
        EncoderConfig cfg = encoderCfg;
        cfg.bitrate = static_cast<int64_t>(targetBitrate);
        cfg.fps = targetFps;
        if (!converter->initialize(*capture, cfg.width, cfg.height, cfg.fps, cfg.chroma) ||
            !encoder->initialize(*capture, cfg))
            return false;
        encoderCfg = cfg;
        encoderBitrate = targetBitrate;
        encoderFps = targetFps;
        lastEncoderReinitUs = nowUs();
        pendingKey = true;
        remoteflash::log::info("encoder adapted: %.1f Mbps @ %d fps\n", static_cast<double>(targetBitrate) / 1e6,
                               targetFps);
        return true;
    }

    bool adaptEncoder() {
        if (pipelineReady && (targetBitrate != encoderBitrate || targetFps != encoderFps)) {
            const uint64_t now = nowUs();
            if (targetBitrate != encoderBitrate && encoder->setBitrate(static_cast<int64_t>(targetBitrate))) {
                // NVENC reconfigures in place (and emits IDR itself), avoiding
                // the keyframe churn of a full encoder reopen.
                encoderBitrate = targetBitrate;
                lastEncoderReinitUs = now;
                remoteflash::log::info("encoder bitrate adapted: %.1f Mbps\n",
                                       static_cast<double>(targetBitrate) / 1e6);
            }
            const uint64_t diff =
                targetBitrate > encoderBitrate ? targetBitrate - encoderBitrate : encoderBitrate - targetBitrate;
            const bool significant = targetFps != encoderFps || diff > std::max<uint64_t>(250'000, encoderBitrate / 10);
            const bool downward = targetBitrate < encoderBitrate;
            const uint64_t sinceReinit = now - lastEncoderReinitUs;
            // Reopening an AMF encoder forces a large keyframe and drops the
            // in-flight delta chain. Batch target changes instead of following
            // every 500 ms control update, while still reacting within a
            // couple of seconds when the target is going down.
            const bool due = downward ? sinceReinit > 2'000'000 : sinceReinit > 6'000'000;
            if (significant && due && !reinitEncoder()) {
                remoteflash::log::error("encoder adaptation failed, rebuilding the pipeline\n");
                pipelineReady = false;
                return false;
            }
        }

        return true;
    }

    bool ensurePipeline() {
        if (pipelineReady) {
            uint8_t caps = 0;
            {
                std::lock_guard lk(state.m);
                caps = state.codecCaps;
            }
            if (caps != 0) {
                const uint8_t wantCur = encoderCfg.codec == Codec::Hevc ? kCodecCapHevc : kCodecCapH264;
                if (!(caps & wantCur)) {
                    remoteflash::log::error("client cannot decode %s, renegotiating codec\n",
                                            encoderCfg.codec == Codec::Hevc ? "hevc" : "h264");
                    pipelineReady = false;
                    return false;
                }
                // A client that reconnected may not handle the chroma mode the
                // previous one negotiated.
                if (encoderCfg.chroma == ChromaMode::Yuv444 && !(caps & kCodecCapChroma444)) {
                    remoteflash::log::warn("client cannot decode 4:4:4, renegotiating chroma\n");
                    pipelineReady = false;
                    return false;
                }
            }
        }

        if (!pipelineReady) {
            lastFrame.reset();
            encoder->close();
            converter->reset();
            // A desktop switch (lock screen, UAC) invalidates the duplication
            // object; the thread must be attached to the new input desktop
            // before it can duplicate it. Failures keep the old desktop for a
            // per-user host, which is the pre-service behaviour.
            followInputDesktopNow();
            if (!capture->restart()) {
                Sleep(200);
                return false;
            }
            // Codec negotiation: prefer the configured codec when the client
            // advertises support for it; otherwise pick the best mutual one.
            // Unknown caps (older clients, or no client yet) keep the
            // configured choice.
            Codec negotiated = opt.codec;
            ChromaMode chroma = opt.chroma;
            {
                uint8_t caps = 0;
                {
                    std::lock_guard lk(state.m);
                    caps = state.codecCaps;
                }
                if (caps != 0) {
                    const uint8_t want = opt.codec == Codec::Hevc ? kCodecCapHevc : kCodecCapH264;
                    if (!(caps & want)) {
                        if (caps & kCodecCapHevc)
                            negotiated = Codec::Hevc;
                        else if (caps & kCodecCapH264)
                            negotiated = Codec::H264;
                    }
                    // 4:4:4 costs the client a software decode, so only send it
                    // to clients that say they can handle it.
                    if (chroma == ChromaMode::Yuv444 && !(caps & kCodecCapChroma444)) {
                        remoteflash::log::warn("client cannot decode 4:4:4, falling back to 4:2:0\n");
                        chroma = ChromaMode::Yuv420;
                    }
                }
            }
            EncoderConfig cfg;
            const CaptureFormat& captureFormat = capture->format();
            cfg.width = captureFormat.width & ~1;
            cfg.height = captureFormat.height & ~1;
            cfg.fps = targetFps;
            cfg.bitrate = static_cast<int64_t>(targetBitrate);
            cfg.codec = negotiated;
            cfg.chroma = chroma;
            cfg.vendorId = captureFormat.vendorId;
            bool ok = converter->initialize(*capture, cfg.width, cfg.height, cfg.fps, cfg.chroma) &&
                      encoder->initialize(*capture, cfg);
            if (!ok && cfg.chroma == ChromaMode::Yuv444) {
                // Either the GPU cannot produce AYUV or the installed encoder
                // has no 4:4:4 profile. Keep sharing instead of failing.
                remoteflash::log::warn("4:4:4 is not available on this GPU, falling back to 4:2:0\n");
                cfg.chroma = ChromaMode::Yuv420;
                ok = converter->initialize(*capture, cfg.width, cfg.height, cfg.fps, cfg.chroma) &&
                     encoder->initialize(*capture, cfg);
            }
            if (!ok) {
                remoteflash::log::error("failed to set up the encode pipeline, retrying\n");
                Sleep(1000);
                return false;
            }
            encoderCfg = cfg;
            encoderBitrate = targetBitrate;
            encoderFps = targetFps;
            lastEncoderReinitUs = nowUs();
            remoteflash::log::event("state", "streaming");
            remoteflash::log::info("streaming %dx%d @ %d fps, %.1f Mbps (cap %d Mbps), %s %s\n", cfg.width, cfg.height,
                                   cfg.fps, static_cast<double>(targetBitrate) / 1e6, opt.bitrateMbps,
                                   encoder->name().c_str(), chromaModeName(cfg.chroma));
            pipelineReady = true;
            pendingKey = true;
        }

        return true;
    }

    void sendPacket(std::span<const uint8_t> data, bool key, uint64_t captureTsUs, const VideoSink& sink,
                    const CryptoKey& clientTxKey) {
        const uint32_t id = nextFrameId++;
        const FrameInfo info{id, key ? FrameType::Key : FrameType::Delta, encoderCfg.codec, captureTsUs};
        store.push(info, data);
        // Pace the fragments over the frame interval instead of bursting
        // the whole frame into the socket at once: bursts overflow the
        // queues of anything slower than a LAN switch.
        const uint64_t paceRate = std::max(targetBitrate, encoderBitrate) * 5 / 4;  // 25% headroom
        packetizeFrame(
            info, data, session, videoSeq,
            [&](std::span<const uint8_t> d) {
                uint8_t encrypted[kMaxDatagram];
                const size_t encryptedLen = encryptDatagram(encrypted, d, clientTxKey);
                if (!encryptedLen) {
                    ++statSendFailures;
                    return;
                }
                const uint64_t intervalUs = static_cast<uint64_t>(encryptedLen) * 8 * 1'000'000 / paceRate;
                uint64_t now = nowUs();
                if (nextSendUs > now) {
                    if (nextSendUs - now > 2000)
                        Sleep(static_cast<DWORD>((nextSendUs - now - 1000) / 1000));
                    while ((now = nowUs()) < nextSendUs)
                        YieldProcessor();
                }
                if (!sendVideoDatagram(sink, sock, {encrypted, encryptedLen})) {
                    ++statSendFailures;
                // A backpressured TCP queue means this frame cannot complete;
                // resync from a key frame once the queue drains.
                    std::lock_guard lk(state.m);
                    state.keyRequested = true;
                }
                nextSendUs = std::max<uint64_t>(now, nextSendUs) + intervalUs;
            },
            fecGroupSize);
        lastSentId = id;
        lastSendUs = nowUs();
        ++statFrames;
        statBytes += data.size();
        hostBytesSinceFeedback += data.size();
        statEncodeUs += lastSendUs - captureTsUs;
    }

    void captureAndSubmit() {
        // Never wait for the encoder: submit frames as they are captured and
        // collect finished packets in between, at most 1 ms after they are ready.
        const bool busy = encoder->inFlight() > 0;
        if (nowUs() - lastCaptureUs + 1000 < frameIntervalUs) {
            // Frame rate cap; only hit when the display refreshes faster than the target.
            Sleep(1);
        } else {
            FramePtr desktop;
            // Capture coalesces updates: however long we were busy, the next
            // acquire returns only the newest desktop image.
            switch (capture->acquire(busy ? 1 : 50, desktop)) {
            case CaptureStatus::Captured: {
                const uint64_t ts = nowUs();
                lastCaptureUs = ts;
                FramePtr frame = encoder->acquireFrame();
                const bool ok = frame && converter->convert(*desktop, *frame);
                desktop.reset();
                capture->release();
                statConvertUs += nowUs() - ts;
                if (!ok || !encoder->submit(*frame, consumeKeyRequest(ts), ts)) {
                    remoteflash::log::error("convert/encode failed, rebuilding the pipeline\n");
                    pipelineReady = false;
                    break;
                }
                lastFrame = std::move(frame);
                break;
            }
            case CaptureStatus::Timeout:
                // Static screen: a key frame request is served from the last image.
                if (pendingKey && lastFrame && !busy) {
                    // Throttled requests produce nothing here: resubmitting the
                    // same image as a delta frame would be a pointless encode.
                    if (consumeKeyRequest(nowUs()) && !encoder->submit(*lastFrame, true, nowUs()))
                        pipelineReady = false;
                }
                break;
            case CaptureStatus::DeviceLost:
            case CaptureStatus::Error: pipelineReady = false; break;
            }
        }
    }

    void drainEncoder(const VideoSink& sink, const CryptoKey& clientTxKey) {
        const auto onPacket = [&](std::span<const uint8_t> data, bool key, uint64_t captureTsUs) {
            sendPacket(data, key, captureTsUs, sink, clientTxKey);
        };
        if (pipelineReady && !encoder->poll(onPacket))
            pipelineReady = false;
    }

    void printStats() {
        if (const uint64_t now = nowUs(); now - statStartUs >= 1'000'000) {
            if (statFrames) {
                const double secs = static_cast<double>(now - statStartUs) / 1e6;
                remoteflash::log::info(
                    "fps %.1f  %.1f Mbps  adapt %.1f Mbps @ %d fps  convert %.2f ms  capture->sent %.2f ms  send "
                    "failures %llu  rtx %llu unk %llu  inp mov/btn/key %llu/%llu/%llu\n",
                    static_cast<double>(statFrames) / secs, static_cast<double>(statBytes) * 8 / 1e6 / secs,
                    static_cast<double>(targetBitrate) / 1e6, targetFps,
                    static_cast<double>(statConvertUs) / 1000.0 / static_cast<double>(statFrames),
                    static_cast<double>(statEncodeUs) / 1000.0 / static_cast<double>(statFrames),
                    static_cast<unsigned long long>(statSendFailures),
                    static_cast<unsigned long long>(storePtr->retransmits.exchange(0)),
                    static_cast<unsigned long long>(storePtr->nacksUnknownFrame.exchange(0)),
                    static_cast<unsigned long long>(g_inpMoves.exchange(0)),
                    static_cast<unsigned long long>(g_inpButtons.exchange(0)),
                    static_cast<unsigned long long>(g_inpKeys.exchange(0)));
            }
            statFrames = statBytes = statEncodeUs = statConvertUs = 0;
            statStartUs = now;
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!parseArgs(argc, argv, opt)) {
        remoteflash::log::error(
            "usage: remoteflash_host [--port N] [--fps N] [--bitrate Mbps] [--codec hevc|h264] [--monitor N] "
            "[--password xxxxxx] [--permanent-password pw] [--temp-password-mode after-use|daily] [--id 9digits] "
            "[--relay host[:port]] [--relay-key key] [--account-cert file] [--state-dir dir] [--force-relay] "
            "[--no-adaptive] [--no-harden-state]\n");
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::filesystem::path logDir;
    if (!opt.stateDir.empty()) {
        // Service mode: persistent state lives in a machine-wide directory the
        // service has already restricted to SYSTEM + Administrators. The host
        // runs as SYSTEM, so it must not rely on a per-user %APPDATA%.
        remoteflash::state::setDir(opt.stateDir);
        if (!opt.noHardenState)
            remoteflash::state::hardenAcl(remoteflash::state::dir());
        logDir = std::filesystem::path(opt.stateDir) / "logs";
    }
    remoteflash::log::init("host", logDir);
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        SetProcessDPIAware();
    SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
    timeBeginPeriod(1);

    if (!cryptoInit()) {
        remoteflash::log::error("libsodium initialization failed\n");
        return 1;
    }
    Passwords passwords;
    passwords.init(opt.password);
    if (opt.tempPasswordMode == "after-use")
        passwords.setTempPasswordMode(Passwords::TempPasswordMode::AfterUse);
    else if (opt.tempPasswordMode == "daily")
        passwords.setTempPasswordMode(Passwords::TempPasswordMode::Daily);
    passwords.setPermanent(opt.permanentPassword);
    const auto initialPasswords = passwords.validPasswords();
    for (const auto& p : initialPasswords) {
        if (p.isTemp) {
            remoteflash::log::consoleOnly("access password: %s", p.value.c_str());
            remoteflash::log::event("password", p.value.c_str());
        }
    }
    // The control center talks to us over stdin: "rotate" hands out a fresh
    // temporary password, "permanent <password>" sets or clears the permanent
    // one live, and "tempmode after-use|daily" switches the expiration policy.
    std::jthread stdinThread([&passwords](std::stop_token stop) {
        const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        if (GetFileType(input) != FILE_TYPE_PIPE)
            return;
        auto handleLine = [&passwords](std::string line) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line == "quit") {
                g_shared.run = false;
            } else if (line == "rotate") {
                if (const std::string rotated = passwords.rotateTemp(); !rotated.empty()) {
                    remoteflash::log::consoleOnly("access password: %s", rotated.c_str());
                    remoteflash::log::event("password", rotated.c_str());
                }
            } else if (line.rfind("permanent ", 0) == 0) {
                passwords.setPermanent(line.substr(10));
            } else if (line == "permanent") {
                passwords.setPermanent("");
            } else if (line == "tempmode after-use" || line == "tempmode daily") {
                const auto mode = line == "tempmode daily" ? Passwords::TempPasswordMode::Daily
                                                           : Passwords::TempPasswordMode::AfterUse;
                passwords.setTempPasswordMode(mode);
                remoteflash::log::info("temporary password mode: %s\n",
                                       mode == Passwords::TempPasswordMode::Daily ? "daily" : "after-use");
            }
        };
        std::string pending;
        while (!stop.stop_requested() && g_shared.run) {
            DWORD available = 0;
            if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr))
                break;
            if (available == 0) {
                Sleep(10);
                continue;
            }
            char buffer[512];
            DWORD count = 0;
            if (!ReadFile(input, buffer, sizeof(buffer), &count, nullptr) || count == 0)
                break;
            pending.append(buffer, count);
            for (;;) {
                const size_t end = pending.find('\n');
                if (end == std::string::npos)
                    break;
                handleLine(pending.substr(0, end));
                pending.erase(0, end + 1);
            }
        }
        g_shared.run = false;  // parent-owned stdin closed: the owner died
    });

    std::string deviceId = opt.id;
    if (deviceId.empty()) {
        // An account-enrolled device carries the control-plane assigned id in
        // account.id; it must win over a locally generated id.
        std::ifstream idFile(remoteflash::state::file("account.id"));
        std::string accountId;
        if (idFile && std::getline(idFile, accountId)) {
            while (!accountId.empty() && (accountId.back() == '\r' || accountId.back() == '\n'))
                accountId.pop_back();
            if (accountId.size() == remoteflash::relay::kIdSize && remoteflash::relay::validId(accountId.c_str()))
                deviceId = accountId;
        }
    }
    if (deviceId.empty())
        deviceId = loadOrCreateDeviceId();
    remoteflash::log::info("device id: %s\n", deviceId.c_str());
    remoteflash::log::event("device-id", deviceId.c_str());

    HostIdentity identity;
    identity.valid = loadOrCreateIdentityKey(identity.pk, identity.sk);
    if (!identity.valid) {
        // Both modes authenticate the host to the client now: relay mode through
        // the master, direct mode through the fingerprint the client pins on
        // first contact. Without a key neither can complete.
        remoteflash::log::error("a persistent host identity key is required for handshake authentication\n");
        return 1;
    }
    // The control center shows this so a direct-mode client can compare the
    // fingerprint it is about to pin.
    remoteflash::log::event("host-fingerprint",
                            remoteflash::hexKey(identity.pk, remoteflash::kIdentityPublicKeySize).c_str());

    std::vector<uint8_t> accountCert;
    std::string certPath = opt.accountCert.empty() ? remoteflash::state::file("account.cert") : opt.accountCert;
    if (!certPath.empty()) {
        std::ifstream in(certPath, std::ios::binary);
        accountCert.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (accountCert.empty() && !std::filesystem::exists(certPath)) {
            accountCert.clear();  // no enrollment yet
        } else {
            remoteflash::relay::DeviceCertFields cert;
            if (accountCert.size() != remoteflash::relay::kDeviceCertSize ||
                !remoteflash::relay::decodeDeviceCert(accountCert.data(), accountCert.size(), cert)) {
                remoteflash::log::error("account certificate %s is malformed\n", certPath.c_str());
                return 1;
            }
            if (std::memcmp(cert.deviceId, deviceId.data(), remoteflash::relay::kIdSize) != 0) {
                remoteflash::log::error("account certificate is for device %.*s, not %s\n",
                                        static_cast<int>(remoteflash::relay::kIdSize), cert.deviceId, deviceId.c_str());
                return 1;
            }
            if (!identity.valid || std::memcmp(cert.hostKey, identity.pk, sizeof(cert.hostKey)) != 0) {
                remoteflash::log::error("account certificate is bound to a different host identity\n");
                return 1;
            }
        }
    }

    auto media = windows::createMediaBackend();
    if (!media.capture->initialize({opt.monitor}))
        return 1;
    remoteflash::log::info("capturing %s\n", media.capture->format().description.c_str());
    remoteflash::log::event("state", "capturing");

    UvSocket sock;

    std::optional<Endpoint> relayEp;
    if (!opt.relay.empty()) {
        std::string relayHost = opt.relay;
        uint16_t relayPort = remoteflash::relay::kDefaultPort;
        if (const auto colon = relayHost.rfind(':'); colon != std::string::npos) {
            relayPort = static_cast<uint16_t>(std::atoi(relayHost.c_str() + colon + 1));
            relayHost.resize(colon);
        }
        relayEp = Endpoint::resolve(relayHost, relayPort);
        if (!relayEp) {
            remoteflash::log::error("cannot resolve master %s\n", opt.relay.c_str());
            return 1;
        }
        remoteflash::log::info("registering with master %s every 10s\n", relayEp->toString().c_str());
        remoteflash::log::event("relay", "registering");
    }

    ClientState state;
    SendStore store;
    ClipboardState clipState;
    std::thread clipThread(clipboardThread, std::ref(clipState));
    // A fresh session id per run tells the client that frame ids restarted.
    const uint16_t session = static_cast<uint16_t>(nowUs() | 1);
    std::atomic<uint64_t> videoSeq{0};
    const DisplayBounds bounds = media.capture->format().bounds;
    const RECT monitorRect{bounds.left, bounds.top, bounds.right, bounds.bottom};
    std::thread net(networkThread, std::ref(sock), opt.port, std::ref(state), std::ref(store), session,
                    std::ref(videoSeq), monitorRect, std::ref(passwords), relayEp, deviceId, opt.forceRelay,
                    std::ref(clipState), std::cref(identity), opt.relayKey, std::move(accountCert));

    HostPipeline pipeline(opt, std::move(media.capture), std::move(media.converter), std::move(media.encoder), sock,
                          state, store, session, videoSeq);
    pipeline.run();

    pipeline.lastFrame.reset();
    g_shared.run = false;
    net.join();
    clipThread.join();
    timeEndPeriod(1);
    return 0;
}
