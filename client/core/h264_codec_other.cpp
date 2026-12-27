#include "core/h264_codec.hpp"

namespace openspeak {

// Without FFmpeg, only Windows brings what is needed. Screens are VP9 then.

struct H264Encoder::Impl {};
H264Encoder::H264Encoder(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
H264Encoder::~H264Encoder() = default;
std::unique_ptr<H264Encoder> H264Encoder::create(bool) { return nullptr; }
void H264Encoder::setTarget(int, int) {}
void H264Encoder::setTuning(const H264Tuning&) {}
std::optional<EncodedFrame> H264Encoder::encode(const VideoFrame&, std::int64_t, bool) { return std::nullopt; }
std::optional<EncodedFrame> H264Encoder::encode(const std::shared_ptr<const GpuFrame>&, std::int64_t, bool) {
    return std::nullopt;
}
std::optional<EncodedFrame> H264Encoder::more() { return std::nullopt; }
const std::string& H264Encoder::name() const {
    static const std::string none;
    return none;
}

struct H264Decoder::Impl {};
H264Decoder::H264Decoder(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
H264Decoder::~H264Decoder() = default;
std::unique_ptr<H264Decoder> H264Decoder::create(bool) { return nullptr; }
bool H264Decoder::available() { return false; }
H264Decoder::Result H264Decoder::decode(std::span<const std::uint8_t>) { return {}; }

}  // namespace openspeak
