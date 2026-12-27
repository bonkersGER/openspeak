// H.264 through FFmpeg, which Qt brings along on Linux.

#include "core/h264_codec.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/log.h>
}

#include "core/h264_stream.hpp"
#include "core/log.hpp"

namespace openspeak {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr int kMaxSide = 8192;

struct Free {
    void operator()(AVCodecContext* context) const { avcodec_free_context(&context); }
    void operator()(AVFrame* frame) const { av_frame_free(&frame); }
    void operator()(AVPacket* packet) const { av_packet_free(&packet); }
    void operator()(AVBufferRef* buffer) const { av_buffer_unref(&buffer); }
};
using BufferPtr = std::unique_ptr<AVBufferRef, Free>;
using ContextPtr = std::unique_ptr<AVCodecContext, Free>;
using FramePtr = std::unique_ptr<AVFrame, Free>;
using PacketPtr = std::unique_ptr<AVPacket, Free>;

/// Whether the library is the one that this was built for.
bool fits() {
    static const bool result = [] {
        const bool same = avcodec_version() >> 16 == LIBAVCODEC_VERSION_MAJOR;
        if (!same)
            log::warning("H.264: this is another version of FFmpeg than expected");
        // What others send may be broken, and graphics cards may lack an encoder. We deal with both ourselves;
        // the console need not know.
        if (av_log_get_level() > AV_LOG_FATAL)
            av_log_set_level(AV_LOG_FATAL);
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

/// With the reason that FFmpeg gives, for the log.
int check(int result, const char* what) {
    if (result >= 0)
        return result;
    std::array<char, AV_ERROR_MAX_STRING_SIZE> reason{};
    av_strerror(result, reason.data(), reason.size());
    throw std::runtime_error(std::string{what} + " (" + reason.data() + ")");
}

/// One of the ways to an encoder, which may or may not work here.
struct Way {
    std::string encoder;  ///< As FFmpeg calls it.
    std::string name;     ///< For people.
    std::string card;     ///< With VA-API, the file of the graphics card.
    bool lowPower = false;  ///< Some Intel cards only have this one of their two encoders.
};

/// Whoever makes a graphics card, from what the kernel says about "renderD128" for example.
std::string makerOf(const std::string& card) {
    std::ifstream file{"/sys/class/drm/" + card + "/device/vendor"};
    std::string id;
    file >> id;
    return id == "0x1002" ? "AMD " : id == "0x8086" ? "Intel " : id == "0x10de" ? "NVIDIA " : "";
}

std::vector<Way> waysToEncode(bool software) {
    std::vector<Way> ways;
    std::error_code none;
    // Only with the driver of NVIDIA itself.
    if (std::filesystem::exists("/proc/driver/nvidia/version", none))
        ways.push_back({"h264_nvenc", "NVIDIA H.264 (NVENC)", {}, false});
    std::vector<std::string> cards;
    for (const auto& entry : std::filesystem::directory_iterator{"/dev/dri", none})
        if (const auto name = entry.path().filename().string(); name.starts_with("renderD"))
            cards.push_back(name);
    std::ranges::sort(cards);
    for (const auto& card : cards)
        for (const bool lowPower : {false, true})
            ways.push_back({"h264_vaapi", makerOf(card) + "H.264 (VA-API)", "/dev/dri/" + card, lowPower});
    if (software)
        for (const char* encoder : {"libx264", "libopenh264"})
            ways.push_back({encoder, encoder, {}, false});
    return ways;
}

}  // namespace

// --- Encoder ---

struct H264Encoder::Impl {
    explicit Impl(Way w) : way{std::move(w)} {}

    void open(int width, int height) {
        close();
        const auto* codec = avcodec_find_encoder_by_name(way.encoder.c_str());
        if (!codec)
            throw std::runtime_error("FFmpeg comes without this encoder");
        ContextPtr fresh{avcodec_alloc_context3(codec)};
        packet.reset(av_packet_alloc());
        picture.reset(av_frame_alloc());
        if (!fresh || !packet || !picture)
            throw std::runtime_error("out of memory");
        fresh->width = width;
        fresh->height = height;
        fresh->time_base = {1, 1000};
        fresh->framerate = {fps, 1};
        fresh->sample_aspect_ratio = {1, 1};
        fresh->pix_fmt = AV_PIX_FMT_NV12;
        // Each picture out at once, as receivers are waiting for it, and key frames when they ask for one.
        fresh->flags |= AV_CODEC_FLAG_LOW_DELAY;
        fresh->max_b_frames = 0;
        fresh->gop_size = fps * 600;
        // As fromBgra() makes them. Written into the stream, so that players other than ours, such as browsers,
        // show the same colors.
        fresh->color_range = AVCOL_RANGE_MPEG;
        fresh->colorspace = AVCOL_SPC_BT709;
        fresh->color_primaries = AVCOL_PRI_BT709;
        fresh->color_trc = AVCOL_TRC_BT709;
        setRate(*fresh);

        AVDictionary* options = nullptr;
        const auto set = [&](const char* key, const std::string& value) { av_dict_set(&options, key, value.c_str(), 0); };
        if (way.encoder == "h264_nvenc") {
            // Of p1 (fastest) to p7 (sharpest).
            set("preset", "p" + std::to_string(1 + std::clamp(tuning.qualityVsSpeed.value_or(50), 0, 100) * 6 / 100));
            set("tune", "ll");
            set("rc", variable() ? "vbr" : "cbr");
            set("delay", "0");
            set("zerolatency", "1");
            set("forced-idr", "1");
        } else if (way.encoder == "h264_vaapi") {
            set("async_depth", "1");
            set("low_power", way.lowPower ? "1" : "0");
        } else {
            set("preset", "veryfast");
            set("tune", "zerolatency");
            set("forced-idr", "1");
        }
        const std::unique_ptr<AVDictionary*, decltype([](AVDictionary** d) { av_dict_free(d); })> freed{&options};

        if (!way.card.empty()) {
            if (!device) {
                AVBufferRef* made = nullptr;
                check(av_hwdevice_ctx_create(&made, AV_HWDEVICE_TYPE_VAAPI, way.card.c_str(), nullptr, 0),
                      "VA-API does not start");
                device.reset(made);
            }
            const BufferPtr frames{av_hwframe_ctx_alloc(device.get())};
            if (!frames)
                throw std::runtime_error("out of memory");
            auto& about = *reinterpret_cast<AVHWFramesContext*>(frames->data);
            about.format = fresh->pix_fmt = AV_PIX_FMT_VAAPI;
            about.sw_format = AV_PIX_FMT_NV12;
            about.width = width;
            about.height = height;
            check(av_hwframe_ctx_init(frames.get()), "the graphics card has no room for pictures of this size");
            fresh->hw_frames_ctx = av_buffer_ref(frames.get());
            onCard.reset(av_frame_alloc());
            if (!fresh->hw_frames_ctx || !onCard)
                throw std::runtime_error("out of memory");
        }
        check(avcodec_open2(fresh.get(), codec, &options), "the encoder does not start");

        picture->format = AV_PIX_FMT_NV12;
        picture->width = width;
        picture->height = height;
        picture->color_range = AVCOL_RANGE_MPEG;
        picture->colorspace = AVCOL_SPC_BT709;
        check(av_frame_get_buffer(picture.get(), 0), "out of memory");
        context = std::move(fresh);
    }

    void close() {
        context.reset();
        ready.clear();
    }

    /// Whether the bitrate may stay below its target.
    bool variable() const { return tuning.rateControl.value_or(0) != 0; }

    void setRate(AVCodecContext& of) {
        const std::int64_t most = std::int64_t{kbps} * 1000;
        of.bit_rate = variable() ? most / 5 * 4 : most;
        of.rc_max_rate = most;
        // A second, as VP9 has it. Without any, not all encoders keep to a bitrate that changes.
        const auto buffer = most * std::clamp(tuning.bufferMs.value_or(1000), 1, 5000) / 1000;
        of.rc_buffer_size = static_cast<int>(std::min<std::int64_t>(buffer, std::numeric_limits<int>::max()));
        runningKbps = kbps;
        rateSet = Clock::now();
    }

    /// Another bitrate costs a key frame with some encoders, which are large. So small changes wait, and those
    /// that follow each other closely come together. Less is more urgent, as the line is full then.
    bool rateIsDue(bool key) const {
        if (kbps == runningKbps)
            return false;
        const auto since = Clock::now() - rateSet;
        return key || kbps * 2 <= runningKbps || kbps >= runningKbps * 2 || since > (kbps < runningKbps ? 3s : 10s);
    }

    void encode(const VideoFrame& frame, std::int64_t ms, bool key) {
        const bool due = rateIsDue(key);
        // That of VA-API keeps the bitrate it has begun with.
        if (!context || context->width != frame.width || context->height != frame.height || (due && !way.card.empty()))
            open(frame.width, frame.height);  // Begins with a key frame anyway.
        else if (due)
            setRate(*context);

        // The encoder may still be looking at the one before.
        check(av_frame_make_writable(picture.get()), "out of memory");
        fill(frame);
        AVFrame* input = picture.get();
        if (onCard) {
            av_frame_unref(onCard.get());
            check(av_hwframe_get_buffer(context->hw_frames_ctx, onCard.get(), 0), "the graphics card has no room");
            check(av_hwframe_transfer_data(onCard.get(), picture.get(), 0), "the graphics card takes no pictures");
            check(av_frame_copy_props(onCard.get(), picture.get()), "out of memory");
            input = onCard.get();
        }
        input->pts = ms;
        input->pict_type = key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
        check(avcodec_send_frame(context.get(), input), "the encoder refused the picture");
        for (;;) {
            const int got = avcodec_receive_packet(context.get(), packet.get());
            if (got == AVERROR(EAGAIN))
                break;
            check(got, "the encoder gave no picture");
            const std::span data{packet->data, static_cast<std::size_t>(packet->size)};
            const std::span sets{context->extradata, static_cast<std::size_t>(std::max(context->extradata_size, 0))};
            const bool begins = (packet->flags & AV_PKT_FLAG_KEY) || isH264Key(data);
            ready.push_back({tidyH264(data, sets, begins), begins, static_cast<std::uint32_t>(packet->pts * 90),
                             VideoCodec::H264});
            av_packet_unref(packet.get());
        }
    }

    /// Brightness as it is, and both colors next to each other, as all these encoders take them.
    void fill(const VideoFrame& frame) {
        for (int row = 0; row < frame.height; ++row)
            std::memcpy(picture->data[0] + static_cast<std::ptrdiff_t>(row) * picture->linesize[0],
                        frame.y.data() + static_cast<std::size_t>(row) * frame.width, static_cast<std::size_t>(frame.width));
        const int width = frame.width / 2;
        for (int row = 0; row < frame.height / 2; ++row) {
            auto* to = picture->data[1] + static_cast<std::ptrdiff_t>(row) * picture->linesize[1];
            const auto* u = frame.u.data() + static_cast<std::size_t>(row) * width;
            const auto* v = frame.v.data() + static_cast<std::size_t>(row) * width;
            for (int x = 0; x < width; ++x) {
                to[2 * x] = u[x];
                to[2 * x + 1] = v[x];
            }
        }
    }

    std::optional<EncodedFrame> next() {
        if (ready.empty())
            return std::nullopt;
        auto out = std::move(ready.front());
        ready.pop_front();
        return out;
    }

    Way way;
    H264Tuning tuning;
    int kbps = 2000, fps = 15;
    int runningKbps = 0;
    Clock::time_point rateSet;
    BufferPtr device;    ///< With VA-API, the graphics card.
    ContextPtr context;  ///< Nothing until the first picture, and after an error.
    PacketPtr packet;
    FramePtr picture;
    FramePtr onCard;  ///< With VA-API, the same in its memory.
    std::deque<EncodedFrame> ready;
};

H264Encoder::H264Encoder(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
H264Encoder::~H264Encoder() = default;

std::unique_ptr<H264Encoder> H264Encoder::create(bool software) {
    if (!fits())
        return nullptr;
    for (const auto& way : waysToEncode(software)) {
        auto impl = std::make_unique<Impl>(way);
        try {
            // Only this tells: the library knows all of them, but not what the graphics card can do.
            impl->open(1280, 720);
            impl->close();
            return std::unique_ptr<H264Encoder>{new H264Encoder{std::move(impl)}};
        } catch (const std::exception& e) {
            // For whoever wonders why it is VP9.
            log::info("H.264: no " + way.name + (way.card.empty() ? "" : " on " + way.card) +
                      (way.lowPower ? " with little power" : "") + ": " + e.what());
        }
    }
    return nullptr;
}

void H264Encoder::setTarget(int kbps, int fps) {
    if (std::max(fps, 1) != impl_->fps)
        impl_->close();  // Set when starting.
    impl_->fps = std::max(fps, 1);
    impl_->kbps = kbps;
}

void H264Encoder::setTuning(const H264Tuning& tuning) {
    impl_->tuning = tuning;
    impl_->close();
}

std::optional<EncodedFrame> H264Encoder::encode(const VideoFrame& frame, std::int64_t ms, bool key) {
    if (frame.empty())
        return std::nullopt;
    try {
        impl_->encode(frame, ms, key);
    } catch (...) {
        impl_->close();
        throw;
    }
    return impl_->next();
}

/// Screens come through ordinary memory on Linux, so there are none of these so far.
std::optional<EncodedFrame> H264Encoder::encode(const std::shared_ptr<const GpuFrame>& frame, std::int64_t ms,
                                                bool key) {
    return frame ? encode(frame->read(), ms, key) : std::nullopt;
}

std::optional<EncodedFrame> H264Encoder::more() { return impl_->next(); }

const std::string& H264Encoder::name() const { return impl_->way.name; }

// --- Decoder ---

struct H264Decoder::Impl {
    bool start() {
        const auto* codec = fits() ? avcodec_find_decoder_by_name("h264") : nullptr;
        if (!codec)
            return false;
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
