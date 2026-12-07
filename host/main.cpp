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
#include <unordered_map>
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
    int fps = 0;              // 0 = follow the display refresh rate
    int bitrateMbps = 0;      // 0 = no fixed host ceiling; clients set their own
    Codec codec = Codec::Hevc;
    bool codecAuto = true;    // --codec not given: pick from client + encoder caps
    ChromaMode chroma = ChromaMode::Yuv420;
    bool chromaAuto = true;   // --chroma not given: pick from client + encoder caps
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
            if (c == "auto") {
                o.codecAuto = true;
            } else if (c == "h264") {
                o.codec = Codec::H264;
                o.codecAuto = false;
            } else if (c == "hevc") {
                o.codec = Codec::Hevc;
                o.codecAuto = false;
            } else {
                return false;
            }
        } else if (a == "--chroma" && v) {
            const std::string c = argv[++i];
            if (c == "auto") {
                o.chromaAuto = true;
            } else if (!parseChromaMode(c, o.chroma)) {
                return false;
            } else {
                o.chromaAuto = false;
            }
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
    return o.fps >= 0 && o.fps <= 1000 && o.bitrateMbps >= 0 && o.bitrateMbps <= 1000 && o.port != 0;
}

// No --bitrate given: the host advertises no fixed ceiling to the client, but
// the adaptive controller still needs a finite bound so a LAN path cannot ramp
// without limit.
constexpr uint64_t kAutoBitrateCeiling = 100'000'000;

// Resolves the client's codec/chroma requirement against the encoder probe and
// the codec capability bits the client advertised in Hello (0 = unknown).
Codec resolveCodec(const Options& opt, const EncoderCaps& caps, uint8_t clientCaps, uint8_t pref) {
    const auto hostOk = [&](Codec c) {
        return (caps.codecs & (c == Codec::Hevc ? kCodecCapHevc : kCodecCapH264)) != 0;
    };
    const auto clientOk = [&](Codec c) {
        return clientCaps == 0 || (clientCaps & (c == Codec::Hevc ? kCodecCapHevc : kCodecCapH264)) != 0;
    };
    if (!opt.codecAuto && clientOk(opt.codec))
        return opt.codec;
    if (pref != kMediaCodecAuto) {
        const Codec want = static_cast<Codec>(pref);
        if (hostOk(want) && clientOk(want))
            return want;
    }
    if (hostOk(Codec::Hevc) && clientOk(Codec::Hevc))
        return Codec::Hevc;
    if (hostOk(Codec::H264) && clientOk(Codec::H264))
        return Codec::H264;
    return opt.codec;  // probe failed; encoder init has the final word
}

ChromaMode resolveChroma(const Options& opt, const EncoderCaps& caps, uint8_t clientCaps, uint8_t pref, bool allow444) {
    if (!opt.chromaAuto)
        return opt.chroma == ChromaMode::Yuv444 && !allow444 ? ChromaMode::Yuv420 : opt.chroma;
    switch (pref) {
    case kMediaChromaGray: return ChromaMode::Gray;
    case kMediaChromaYuv444:
        // 4:4:4 costs the client a software decode; only send it to clients
        // that say they can handle it and to encoders that can produce it.
        return allow444 && caps.chroma444 && (clientCaps == 0 || (clientCaps & kCodecCapChroma444))
                   ? ChromaMode::Yuv444
                   : ChromaMode::Yuv420;
    default: return ChromaMode::Yuv420;
    }
}

// Waits until `deadlineUs` without a spin loop. Waits under a millisecond are
// not worth sleeping for: the send pacer keeps a deadline accumulator, so
// skipping one still preserves the average rate and at most releases a
// millisecond worth of datagrams back to back. Longer waits use a high
// resolution waitable timer, falling back to Sleep() (the process already
// raised the timer resolution for the capture path).
void waitUntilUs(uint64_t deadlineUs) {
    const uint64_t now = nowUs();
    if (deadlineUs <= now || deadlineUs - now < 1000)
        return;
    const uint64_t waitUs = deadlineUs - now;
    static const HANDLE timer =
        CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(waitUs) * 10;  // relative, 100 ns units
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer, INFINITE);
            return;
        }
    }
    Sleep(static_cast<DWORD>((waitUs + 999) / 1000));
}

struct HostPipeline {
    struct SessionAdapt {
        AdaptiveController adaptive;
        uint64_t seenFeedbackSeq = 0;
        uint64_t hostBytesSinceFeedback = 0;
        uint16_t fecGroupSize = 0;
        explicit SessionAdapt(const AdaptiveConfig& cfg) : adaptive(cfg) {}
    };

    const Options& opt;
    UvSocket& sock;
    ClientState& state;
    SendStore& store;
    SendStore* storePtr;
    const uint16_t session;
    std::unique_ptr<FrameSource> capture;
    std::unique_ptr<PixelConverter> converter;
    std::unique_ptr<VideoEncoder> encoder;
    FramePtr lastFrame;
    bool pipelineReady = false;
    bool pendingKey = false;
    // Set when a 4:4:4 pipeline failed to open at runtime, so the requirement
    // resolver stops asking for it instead of rebuilding forever.
    bool chroma444Unavailable = false;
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
    const EncoderCaps encoderCaps;
    const int hostMaxFps;
    const uint64_t maxBitrate;
    const AdaptiveConfig adaptiveCfg;
    std::unordered_map<uint64_t, SessionAdapt> sessionAdapt;
    ClientMediaNeed aggregatedMedia;
    uint64_t targetBitrate;
    int targetFps;
    uint16_t fecGroupSize = 0;  // 0 = no parity; data fragments per parity group
    uint64_t frameIntervalUs;
    EncoderConfig encoderCfg;
    uint64_t encoderBitrate = 0;
    int encoderFps = 0;

    uint64_t statFrames = 0, statBytes = 0, statEncodeUs = 0, statSendFailures = 0, statConvertUs = 0, statDrops = 0,
             statStartUs = nowUs();

    static AdaptiveConfig makeAdaptiveConfig(uint64_t maxBitrate, int maxFps) {
        AdaptiveConfig adaptiveCfg;
        adaptiveCfg.maxBitrate = maxBitrate;
        adaptiveCfg.initialBitrate = std::min<uint64_t>(maxBitrate, 8'000'000);
        adaptiveCfg.maxFps = maxFps;
        adaptiveCfg.minFps = std::min(30, maxFps);
        return adaptiveCfg;
    }

    HostPipeline(const Options& options, std::unique_ptr<FrameSource> capture_,
                 std::unique_ptr<PixelConverter> converter_, std::unique_ptr<VideoEncoder> encoder_, UvSocket& sock_,
                 ClientState& state_, SendStore& store_, uint16_t session_, EncoderCaps caps, int maxFps)
        : opt(options),
          sock(sock_),
          state(state_),
          store(store_),
          storePtr(&store_),
          session(session_),
          capture(std::move(capture_)),
          converter(std::move(converter_)),
          encoder(std::move(encoder_)),
          encoderCaps(caps),
          hostMaxFps(maxFps),
          maxBitrate(opt.bitrateMbps > 0 ? static_cast<uint64_t>(opt.bitrateMbps) * 1'000'000 : kAutoBitrateCeiling),
          adaptiveCfg(makeAdaptiveConfig(maxBitrate, maxFps)),
          targetBitrate(opt.adaptive ? adaptiveCfg.initialBitrate : maxBitrate),
          targetFps(hostMaxFps),
          frameIntervalUs(1'000'000 / static_cast<uint64_t>(targetFps)) {}

    void run() {
        std::vector<VideoTarget> targets;
        while (g_shared.run) {
            if (!snapshotSessions(targets))
                continue;
            updateTargets(targets);
            if (!adaptEncoder())
                continue;
            if (!ensurePipeline())
                continue;
            captureAndSubmit();
            drainEncoder(targets);
            printStats();
        }
    }

    bool snapshotSessions(std::vector<VideoTarget>& targets) {
        targets.clear();
        {
            std::lock_guard lk(state.m);
            const uint64_t now = nowUs();
            for (const auto& t : state.targets) {
                if (t.encrypted && t.sink.valid() && t.videoSeq)
                    targets.push_back(t);
            }
            if (targets.empty()) {
                hadClient = false;
            } else {
                hadClient = true;
                pendingKey |= std::exchange(state.keyRequested, false);
                // Heal a lost tail frame: the screen went static, yet a Hello
                // sent after our last frame says some client never got it.
                if (lastSentId && now - lastHealUs > 500'000) {
                    for (const auto& t : targets) {
                        if (t.lastFrameId != lastSentId && t.lastHelloUs > lastSendUs + 50'000) {
                            pendingKey = true;
                            lastHealUs = now;
                            break;
                        }
                    }
                }
            }
        }
        if (!hadClient || targets.empty()) {
            sessionAdapt.clear();
            Sleep(20);
            return false;
        }
        std::vector<ClientMediaNeed> needs;
        needs.reserve(targets.size());
        for (const auto& t : targets)
            needs.push_back(t.media);
        aggregatedMedia = aggregateMediaNeeds(needs);
        return true;
    }

    void updateTargets(const std::vector<VideoTarget>& targets) {
        // Drop adaptive state for sessions that have disconnected.
        for (auto it = sessionAdapt.begin(); it != sessionAdapt.end();) {
            const uint64_t sid = it->first;
            const bool alive =
                std::any_of(targets.begin(), targets.end(), [sid](const VideoTarget& t) { return t.sessionId == sid; });
            if (!alive)
                it = sessionAdapt.erase(it);
            else
                ++it;
        }

        uint64_t wantBitrate = maxBitrate;
        int wantFps = hostMaxFps;
        uint16_t strongestFec = 0;

        const uint8_t codecBit = encoderCfg.codec == Codec::Hevc ? kCodecCapHevc : kCodecCapH264;
        for (const auto& t : targets) {
            if (pipelineReady && t.media.codecCaps != 0 && !(t.media.codecCaps & codecBit))
                continue;
            auto [it, inserted] = sessionAdapt.try_emplace(t.sessionId, adaptiveCfg);
            SessionAdapt& sa = it->second;
            if (opt.adaptive && t.feedbackSeq != sa.seenFeedbackSeq) {
                sa.seenFeedbackSeq = t.feedbackSeq;
                Feedback sample = t.feedback;
                const uint64_t reportedTotal = static_cast<uint64_t>(sample.packetsReceived) + sample.packetsLost;
                if (reportedTotal < 10 && sa.hostBytesSinceFeedback > 100'000) {
                    // A static screen and a blackholed video path both look like
                    // "no packets" on the client. The host knows whether it actually
                    // emitted video; if it did, treat the silence as severe loss.
                    sample.packetsReceived = static_cast<uint32_t>(reportedTotal);
                    sample.packetsLost = static_cast<uint32_t>(reportedTotal + 100);
                }
                sa.hostBytesSinceFeedback = 0;
                sa.adaptive.update(sample, nowUs());
                // FEC level follows the downlink loss the client reports. Parity
                // repairs isolated loss without waiting the retransmit RTT, which
                // is what latency-sensitive input on a lossy link needs.
                const uint64_t reported = static_cast<uint64_t>(sample.packetsReceived) + sample.packetsLost;
                const uint32_t permille =
                    reported ? static_cast<uint32_t>(static_cast<uint64_t>(sample.packetsLost) * 1000 / reported) : 0;
                sa.fecGroupSize = permille >= 100 ? 4 : permille >= 40 ? 6 : permille >= 10 ? 10 : 0;
            }
            if (opt.adaptive) {
                wantBitrate = std::min(wantBitrate, sa.adaptive.bitrate());
                wantFps = std::min(wantFps, sa.adaptive.fps());
                if (sa.fecGroupSize != 0 && (strongestFec == 0 || sa.fecGroupSize < strongestFec))
                    strongestFec = sa.fecGroupSize;
            }
        }
        fecGroupSize = strongestFec;

        // Client requirements are ceilings, never floors: take the tightest
        // ceiling across all active clients so no client is overwhelmed.
        const uint32_t capMbps = aggregatedMedia.capBitrateMbps;
        const uint64_t bitrateCeiling =
            capMbps ? std::min<uint64_t>(maxBitrate, static_cast<uint64_t>(capMbps) * 1'000'000) : maxBitrate;
        const int capFps = aggregatedMedia.capFps;
        const int fpsCeiling = capFps > 0 ? std::min(hostMaxFps, capFps) : hostMaxFps;
        const uint64_t newBitrate = std::min(wantBitrate, bitrateCeiling);
        const int newFps = std::min(wantFps, fpsCeiling);
        if (newBitrate != targetBitrate || newFps != targetFps) {
            targetBitrate = newBitrate;
            targetFps = newFps;
            frameIntervalUs = 1'000'000 / static_cast<uint64_t>(targetFps);
            remoteflash::log::info("media target: %.1f Mbps @ %d fps (client ceiling %u Mbps / %d fps, %zu clients)\n",
                                   static_cast<double>(targetBitrate) / 1e6, targetFps, capMbps, capFps,
                                   targets.size());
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
        // resynchronizes. Codec/chroma follow the client requirement, so a
        // requirement change is repaired through the same path.
        Codec codec;
        ChromaMode chroma;
        mediaRequirement(codec, chroma);
        lastFrame.reset();
        encoder->close();
        converter->reset();
        EncoderConfig cfg = encoderCfg;
        cfg.bitrate = static_cast<int64_t>(targetBitrate);
        cfg.fps = targetFps;
        cfg.codec = codec;
        cfg.chroma = chroma;
        bool ok = converter->initialize(*capture, cfg.width, cfg.height, cfg.fps, cfg.chroma) &&
                  encoder->initialize(*capture, cfg);
        if (!ok && cfg.chroma == ChromaMode::Yuv444) {
            // Either the GPU cannot produce AYUV or the installed encoder has
            // no 4:4:4 profile. Keep sharing instead of failing.
            remoteflash::log::warn("4:4:4 is not available on this GPU, falling back to 4:2:0\n");
            chroma444Unavailable = true;
            cfg.chroma = ChromaMode::Yuv420;
            ok = converter->initialize(*capture, cfg.width, cfg.height, cfg.fps, cfg.chroma) &&
                 encoder->initialize(*capture, cfg);
        }
        if (!ok)
            return false;
        encoderCfg = cfg;
        encoderBitrate = targetBitrate;
        encoderFps = targetFps;
        lastEncoderReinitUs = nowUs();
        pendingKey = true;
        remoteflash::log::info("encoder updated: %.1f Mbps @ %d fps, %s %s\n", static_cast<double>(targetBitrate) / 1e6,
                               targetFps, encoder->name().c_str(), chromaModeName(cfg.chroma));
        return true;
    }

    void mediaRequirement(Codec& codec, ChromaMode& chroma) {
        codec = resolveCodec(opt, encoderCaps, aggregatedMedia.codecCaps, aggregatedMedia.codecPref);
        chroma = resolveChroma(opt, encoderCaps, aggregatedMedia.codecCaps, aggregatedMedia.chromaPref,
                               !chroma444Unavailable);
    }

    bool adaptEncoder() {
        if (pipelineReady) {
            Codec wantCodec;
            ChromaMode wantChroma;
            mediaRequirement(wantCodec, wantChroma);
            if (wantCodec != encoderCfg.codec || wantChroma != encoderCfg.chroma) {
                remoteflash::log::info("client media requirement changed, reopening the encoder\n");
                if (!reinitEncoder()) {
                    remoteflash::log::error("encoder requirement change failed, rebuilding the pipeline\n");
                    pipelineReady = false;
                    return false;
                }
                return true;
            }
        }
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
            // The client requirement was installed by SessionConfig; resolve
            // it against what this encoder can produce. No client preference
            // means the host picks its own best option (HEVC, 4:2:0).
            Codec negotiated;
            ChromaMode chroma;
            mediaRequirement(negotiated, chroma);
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
                chroma444Unavailable = true;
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
            remoteflash::log::info("streaming %dx%d @ %d fps, %.1f Mbps (host ceiling %.1f Mbps), %s %s\n", cfg.width,
                                   cfg.height, cfg.fps, static_cast<double>(targetBitrate) / 1e6,
                                   static_cast<double>(maxBitrate) / 1e6, encoder->name().c_str(),
                                   chromaModeName(cfg.chroma));
            pipelineReady = true;
            pendingKey = true;
        }

        return true;
    }

    void sendPacket(std::span<const uint8_t> data, bool key, uint64_t captureTsUs,
                    const std::vector<VideoTarget>& targets) {
        const uint32_t id = nextFrameId++;
        const FrameInfo info{id, key ? FrameType::Key : FrameType::Delta, encoderCfg.codec, captureTsUs};
        store.push(info, data);
        // Pace the fragments over the frame interval instead of bursting
        // the whole frame into the socket at once: bursts overflow the
        // queues of anything slower than a LAN switch.
        const uint64_t paceRate = std::max(targetBitrate, encoderBitrate) * 5 / 4;  // 25% headroom
        std::atomic<uint64_t> templateSeq{0};
        packetizeFrame(
            info, data, session, templateSeq,
            [&](std::span<const uint8_t> d) {
                uint8_t plainBuf[kMaxDatagram];
                if (d.size() > sizeof(plainBuf))
                    return;
                std::memcpy(plainBuf, d.data(), d.size());
                const uint64_t intervalUs = static_cast<uint64_t>(d.size() + kAeadTagSize) * 8 * 1'000'000 / paceRate;
                const uint8_t codecBit = encoderCfg.codec == Codec::Hevc ? kCodecCapHevc : kCodecCapH264;
                waitUntilUs(nextSendUs);
                for (const auto& t : targets) {
                    if (t.media.codecCaps != 0 && !(t.media.codecCaps & codecBit))
                        continue;
                    const uint64_t seq = t.videoSeq->fetch_add(1, std::memory_order_relaxed);
                    rewritePacketSeq({plainBuf, d.size()}, seq);
                    uint8_t encrypted[kMaxDatagram];
                    const size_t encryptedLen = encryptDatagram(encrypted, {plainBuf, d.size()}, t.txKey);
                    if (!encryptedLen) {
                        ++statSendFailures;
                        continue;
                    }
                    if (!sendVideoDatagram(t.sink, sock, {encrypted, encryptedLen})) {
                        ++statSendFailures;
                        // A backpressured TCP queue means this frame cannot complete;
                        // resync from a key frame once the queue drains.
                        std::lock_guard lk(state.m);
                        state.keyRequested = true;
                    }
                }
                nextSendUs = std::max<uint64_t>(nowUs(), nextSendUs) + intervalUs;
            },
            fecGroupSize);
        lastSentId = id;
        lastSendUs = nowUs();
        ++statFrames;
        statBytes += data.size();
        const uint8_t sentCodecBit = encoderCfg.codec == Codec::Hevc ? kCodecCapHevc : kCodecCapH264;
        for (const auto& t : targets) {
            if (t.media.codecCaps != 0 && !(t.media.codecCaps & sentCodecBit))
                continue;
            if (auto it = sessionAdapt.find(t.sessionId); it != sessionAdapt.end())
                it->second.hostBytesSinceFeedback += data.size();
        }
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
                if (!frame) {
                    // The encoder still holds every texture in its pool. One
                    // dropped desktop image costs a frame; rebuilding would
                    // cost a key frame and a capture restart.
                    desktop.reset();
                    capture->release();
                    ++statDrops;
                    break;
                }
                const bool ok = converter->convert(*desktop, *frame);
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

    void drainEncoder(const std::vector<VideoTarget>& targets) {
        const auto onPacket = [&](std::span<const uint8_t> data, bool key, uint64_t captureTsUs) {
            sendPacket(data, key, captureTsUs, targets);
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
                    "failures %llu  drop %llu  rtx %llu unk %llu  inp mov/btn/key %llu/%llu/%llu\n",
                    static_cast<double>(statFrames) / secs, static_cast<double>(statBytes) * 8 / 1e6 / secs,
                    static_cast<double>(targetBitrate) / 1e6, targetFps,
                    static_cast<double>(statConvertUs) / 1000.0 / static_cast<double>(statFrames),
                    static_cast<double>(statEncodeUs) / 1000.0 / static_cast<double>(statFrames),
                    static_cast<unsigned long long>(statSendFailures), static_cast<unsigned long long>(statDrops),
                    static_cast<unsigned long long>(storePtr->retransmits.exchange(0)),
                    static_cast<unsigned long long>(storePtr->nacksUnknownFrame.exchange(0)),
                    static_cast<unsigned long long>(g_inpMoves.exchange(0)),
                    static_cast<unsigned long long>(g_inpButtons.exchange(0)),
                    static_cast<unsigned long long>(g_inpKeys.exchange(0)));
            }
            statFrames = statBytes = statEncodeUs = statConvertUs = statDrops = 0;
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
    const CaptureFormat format = media.capture->format();
    const int hostMaxFps = opt.fps > 0 ? opt.fps : (format.refreshHz > 0 ? format.refreshHz : 60);
    const EncoderCaps encoderCaps = windows::probeEncoderCaps(format.vendorId);
    MediaInfoMsg mediaInfo;
    mediaInfo.codecCaps = encoderCaps.codecs;
    mediaInfo.chromaCaps = kChromaCapYuv420 | (encoderCaps.chroma444 ? kChromaCapYuv444 : 0) |
                           (encoderCaps.chromaGray ? kChromaCapGray : 0);
    mediaInfo.maxFps = static_cast<uint16_t>(std::min(hostMaxFps, 1000));
    mediaInfo.maxBitrateMbps = static_cast<uint16_t>(std::min(opt.bitrateMbps, 65535));
    remoteflash::log::info("capturing %s (%dx%d @ %d Hz)\n", format.description.c_str(), format.width, format.height,
                           format.refreshHz);
    remoteflash::log::info("encoder caps: %s%s, 444 %s, gray %s\n", (encoderCaps.codecs & kCodecCapH264) ? "h264 " : "",
                           (encoderCaps.codecs & kCodecCapHevc) ? "hevc" : "", encoderCaps.chroma444 ? "yes" : "no",
                           encoderCaps.chromaGray ? "yes" : "no");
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
    const DisplayBounds bounds = media.capture->format().bounds;
    const RECT monitorRect{bounds.left, bounds.top, bounds.right, bounds.bottom};
    std::thread net(networkThread, std::ref(sock), opt.port, std::ref(state), std::ref(store), session, monitorRect,
                    std::ref(passwords), relayEp, deviceId, opt.forceRelay, std::ref(clipState), std::cref(identity),
                    opt.relayKey, std::move(accountCert), mediaInfo);

    HostPipeline pipeline(opt, std::move(media.capture), std::move(media.converter), std::move(media.encoder), sock,
                          state, store, session, encoderCaps, hostMaxFps);
    pipeline.run();

    pipeline.lastFrame.reset();
    g_shared.run = false;
    net.join();
    clipThread.join();
    timeEndPeriod(1);
    return 0;
}
