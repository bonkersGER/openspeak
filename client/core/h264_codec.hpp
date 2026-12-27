#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "core/gpu_frame.hpp"
#include "core/video_codec.hpp"
#include "core/video_frame.hpp"

namespace openspeak {

/// Settings of the encoder, to find out which ones look best on which graphics card. What is not
/// given stays as OpenSpeak sets it (constant bitrate) or as the driver has it.
struct H264Tuning {
    /// As eAVEncCommonRateControlMode: 0 constant bitrate, 1 variable up to the target, 3 quality,
    /// 4 variable with low delay. Variable ones aim at 4/5 of the target, which they never exceed.
    std::optional<int> rateControl;
    std::optional<int> qualityVsSpeed;  ///< 0 fastest to 100 sharpest.
    /// How far the size of single pictures may differ from the average, in milliseconds of the
    /// bitrate. More gives sharper pictures that take longer to arrive.
    std::optional<int> bufferMs;
    /// A key frame once a picture that changed stayed the same this many times, as the screen
    /// engine repeats it five times a second. Key frames are sharp at once, and large.
    std::optional<int> refresh;  ///< Only on Windows so far.

    /// From text like "rc=1,quality=80,buffer=250,refresh=2"; whatever it does not understand stays unset.
    static H264Tuning parse(std::string_view text);
    std::string describe() const;
};

/// H.264 from the graphics card, through Windows' Media Foundation. On Linux through FFmpeg, with NVENC (NVIDIA)
/// or VA-API (AMD, Intel).
/// Like VideoEncoder, but only to be used on the thread that created it.
class H264Encoder {
public:
    /// The graphics card's encoder, or nothing if there is none. `software` also allows Windows' own encoder on
    /// the processor, or one that FFmpeg has, which is for tests: VP9 does better there.
    static std::unique_ptr<H264Encoder> create(bool software = false);
    ~H264Encoder();
    H264Encoder(const H264Encoder&) = delete;
    H264Encoder& operator=(const H264Encoder&) = delete;

    void setTarget(int kbps, int fps);
    /// Comes into effect with a new stream, which begins with the next picture.
    void setTuning(const H264Tuning& tuning);
    /// Frames may have any size. Begins key frames with the parameter sets, each alone.
    /// Encoders of graphics cards may finish a picture only after the next one came: then this
    /// gives the oldest finished one, with its own time, and `more` the others, in order.
    std::optional<EncodedFrame> encode(const VideoFrame& frame, std::int64_t ms, bool key);
    /// The same with a picture that is on the graphics card already and stays there. Throws if the
    /// encoder cannot use it, as it may belong to another card: ordinary frames may work then.
    std::optional<EncodedFrame> encode(const std::shared_ptr<const GpuFrame>& frame, std::int64_t ms, bool key);
    /// Another finished picture that came out together with the last one, if any.
    std::optional<EncodedFrame> more();
    /// As the driver calls it on Windows, "NVIDIA H.264 Encoder MFT" for example.
    const std::string& name() const;

private:
    struct Impl;
    explicit H264Encoder(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

class H264Decoder {
public:
    /// Nothing where Windows cannot decode H.264, as in its "N" editions. Linux does it with the
    /// processor, through FFmpeg. With `onCard`, it
    /// decodes with the graphics card and leaves the pictures there; nothing if it cannot.
    static std::unique_ptr<H264Decoder> create(bool onCard = false);
    /// Whether `create` works here. Checked once.
    static bool available();
    ~H264Decoder();
    H264Decoder(const H264Decoder&) = delete;
    H264Decoder& operator=(const H264Decoder&) = delete;

    struct Result {
        bool ok = false;  ///< False for broken data, after which only a key frame helps.
        std::optional<VideoFrame> frame;
        /// Instead of `frame` when decoding on the card, see gpu_frame_windows.hpp: a SharedFrame.
        std::shared_ptr<const GpuFrame> card;
    };
    /// One frame in Annex B, with start codes.
    Result decode(std::span<const std::uint8_t> data);

private:
    struct Impl;
    explicit H264Decoder(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak
