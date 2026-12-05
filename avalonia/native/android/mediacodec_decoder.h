#pragma once

#include <cstdint>
#include <functional>

#include <media/NdkMediaCodec.h>

#include "remoteflash/reassembler.h"
#include "sps_dimensions.h"

struct ANativeWindow;

namespace remoteflash {

// Hardware video decoder backed by Android MediaCodec. Output is configured
// straight onto the ANativeWindow of the Flutter external texture's Surface, so decoded
// pictures never touch the CPU: the codec renders them into the surface and
// the compositor picks them up there - zero copies end to end.
//
// The wire format is the encoder's annex b byte stream verbatim, carrying
// in-band parameter sets at key frames (the desktop FFmpeg decoder relies on
// the same property), so the codec needs no out-of-band CSD configuration.
class MediaCodecDecoder {
public:
    MediaCodecDecoder() = default;
    ~MediaCodecDecoder() { close(); }
    MediaCodecDecoder(const MediaCodecDecoder&) = delete;
    MediaCodecDecoder& operator=(const MediaCodecDecoder&) = delete;

    // (Re)configures the codec for output onto `window`. Must be restarted
    // from a key frame afterwards, like any decoder.
    bool init(Codec codec, sps::Dimensions size, ANativeWindow* window);
    sps::Dimensions configuredSize() const { return configuredSize_; }
    void close();
    bool ready() const { return codec_ != nullptr; }
    Codec codec() const { return codecType_; }

    int width() const { return width_; }
    int height() const { return height_; }

    enum class FeedResult {
        Fed,     // frame accepted; decode chain intact
        Behind,  // codec input backed up; frame dropped. The inter reference
                 // chain is now broken - caller must skip to the next key
                 // frame (and request one). The codec itself is healthy and
                 // must NOT be reset: frames already inside still decode fine.
        Fatal,   // codec error; must be reinitialized from a key frame
    };

    // Feeds one compressed frame, then drains whatever output is ready. For
    // every output buffer released to the surface, onOutput fires with the
    // capture timestamp that was fed alongside the input (MediaCodec passes
    // presentation timestamps through verbatim, which enables exact per-frame
    // latency accounting).
    FeedResult decode(const CompleteFrame& in, const std::function<void(uint64_t captureTsUs)>& onOutput);

    // Drains whatever output is ready without feeding; for every output
    // buffer released to the surface, onOutput fires as in decode().
    bool drain(const std::function<void(uint64_t captureTsUs)>& onOutput);

    // Input frames queued whose output has not been released yet.
    int pending() const { return pending_; }

private:
    AMediaCodec* codec_ = nullptr;
    Codec codecType_ = Codec::Hevc;
    sps::Dimensions configuredSize_{};
    int width_ = 0;
    int height_ = 0;
    int pending_ = 0;
};

}  // namespace remoteflash
