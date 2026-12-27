// H.264 through FFmpeg, which Qt brings along on Linux.

#include "core/h264_codec.hpp"

#include <algorithm>
#include <cstring>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/pixdesc.h>
}

#include "core/log.hpp"

namespace openspeak {
namespace {

constexpr int kMaxSide = 8192;

struct Free {
    void operator()(AVCodecContext* context) const { avcodec_free_context(&context); }
    void operator()(AVFrame* frame) const { av_frame_free(&frame); }
    void operator()(AVPacket* packet) const { av_packet_free(&packet); }
};
using ContextPtr = std::unique_ptr<AVCodecContext, Free>;
using FramePtr = std::unique_ptr<AVFrame, Free>;
using PacketPtr = std::unique_ptr<AVPacket, Free>;

/// Whether the library is the one that this was built for.
bool fits() {
    static const bool result = [] {
        const bool same = avcodec_version() >> 16 == LIBAVCODEC_VERSION_MAJOR;
        if (!same)
            log::warning("H.264: this is another version of FFmpeg than expected");
        return same;
    }();
    return result;
}

void copyPlane(const std::uint8_t* from, int stride, std::vector<std::uint8_t>& to, int width, int height) {
    for (int row = 0; row < height; ++row)
        std::memcpy(to.data() + static_cast<std::size_t>(row) * width, from + static_cast<std::ptrdiff_t>(row) * stride,
                    static_cast<std::size_t>(width));
}

/// Nothing for kinds of pictures that OpenSpeak never sends.
std::optional<VideoFrame> toVideoFrame(const AVFrame& from) {
    const int width = from.width & ~1, height = from.height & ~1;
    if (width < 2 || height < 2 || width > kMaxSide || height > kMaxSide)
        return std::nullopt;
    if (from.format != AV_PIX_FMT_YUV420P && from.format != AV_PIX_FMT_YUVJ420P)
        return std::nullopt;
    VideoFrame frame{width, height};
    copyPlane(from.data[0], from.linesize[0], frame.y, width, height);
    copyPlane(from.data[1], from.linesize[1], frame.u, width / 2, height / 2);
    copyPlane(from.data[2], from.linesize[2], frame.v, width / 2, height / 2);
    return frame;
}

}  // namespace

// --- Encoder ---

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

// --- Decoder ---

struct H264Decoder::Impl {
    bool start() {
        const auto* codec = fits() ? avcodec_find_decoder_by_name("h264") : nullptr;
        if (!codec)
            return false;
        // What others send may be broken; that is for the engine to deal with, not for the console.
        if (av_log_get_level() > AV_LOG_FATAL)
            av_log_set_level(AV_LOG_FATAL);
        context.reset(avcodec_alloc_context3(codec));
        packet.reset(av_packet_alloc());
        frame.reset(av_frame_alloc());
        if (!context || !packet || !frame)
            return false;
        // Never holds pictures back. Several threads only share the parts of one picture, as working on
        // several pictures at once would delay each.
        context->flags |= AV_CODEC_FLAG_LOW_DELAY;
        context->thread_type = FF_THREAD_SLICE;
        context->thread_count = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 4);
        context->max_pixels = static_cast<std::int64_t>(kMaxSide) * kMaxSide;
        return avcodec_open2(context.get(), codec, nullptr) == 0;
    }

    ContextPtr context;
    PacketPtr packet;
    FramePtr frame;
    std::vector<std::uint8_t> buffer;
};

H264Decoder::H264Decoder(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
H264Decoder::~H264Decoder() = default;

std::unique_ptr<H264Decoder> H264Decoder::create(bool onCard) {
    if (onCard)
        return nullptr;
    auto impl = std::make_unique<Impl>();
    if (!impl->start())
        return nullptr;
    return std::unique_ptr<H264Decoder>{new H264Decoder{std::move(impl)}};
}

bool H264Decoder::available() {
    static const bool result = create() != nullptr;
    return result;
}

H264Decoder::Result H264Decoder::decode(std::span<const std::uint8_t> data) {
    auto& s = *impl_;
    // An empty packet would mean the end of the stream.
    if (data.empty() || data.size() > 64 * 1024 * 1024)
        return {};
    // It reads a little beyond the end.
    s.buffer.assign(data.begin(), data.end());
    s.buffer.resize(data.size() + AV_INPUT_BUFFER_PADDING_SIZE, 0);
    s.packet->data = s.buffer.data();
    s.packet->size = static_cast<int>(data.size());
    const int sent = avcodec_send_packet(s.context.get(), s.packet.get());
    s.packet->data = nullptr;
    s.packet->size = 0;
    if (sent < 0)
        return {};
    Result result;
    for (;;) {
        const int got = avcodec_receive_frame(s.context.get(), s.frame.get());
        if (got == AVERROR(EAGAIN))
            break;
        // It hides damage as well as it can. Better to wait for a whole picture.
        if (got < 0 || (s.frame->flags & AV_FRAME_FLAG_CORRUPT) || s.frame->decode_error_flags != 0)
            return {};
        result.frame = toVideoFrame(*s.frame);
        if (!result.frame)
            return {};
    }
    result.ok = true;
    return result;
}

}  // namespace openspeak
