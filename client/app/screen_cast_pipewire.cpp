// Pictures from PipeWire, which every desktop with Wayland uses for them. Always through ordinary memory:
// that works with each of them, and the encoder needs it there anyway.

#include "app/screen_cast_linux.hpp"

#include <dlfcn.h>
#include <unistd.h>

#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "app/screen_capture.hpp"
#include "core/log.hpp"

namespace openspeak::app {
namespace {

// clang-format off
#define FUNCTIONS(X) \
    X(pw_init) X(pw_thread_loop_new) X(pw_thread_loop_destroy) X(pw_thread_loop_start) X(pw_thread_loop_stop) \
    X(pw_thread_loop_lock) X(pw_thread_loop_unlock) X(pw_thread_loop_get_loop) \
    X(pw_context_new) X(pw_context_destroy) X(pw_context_connect_fd) X(pw_core_disconnect) \
    X(pw_properties_new) X(pw_stream_new) X(pw_stream_destroy) X(pw_stream_add_listener) X(pw_stream_connect) \
    X(pw_stream_update_params) X(pw_stream_set_active) X(pw_stream_dequeue_buffer) X(pw_stream_queue_buffer)
// clang-format on

/// The library, looked for when it is needed first, so that OpenSpeak also starts without it.
struct Library {
#define X(name) decltype(&::name) name = nullptr;
    FUNCTIONS(X)
#undef X

    static const Library* get() {
        static const Library library;
        return library.complete_ ? &library : nullptr;
    }

private:
    Library() {
        void* file = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!file)
            return;
        complete_ = true;
#define X(name) \
    name = reinterpret_cast<decltype(name)>(dlsym(file, #name)); \
    complete_ = complete_ && name;
        FUNCTIONS(X)
#undef X
        if (complete_)
            pw_init(nullptr, nullptr);
    }

    bool complete_ = false;
};

constexpr std::uint32_t kLargest = 16384;

class PipeWireGrabber : public ScreenGrabber {
public:
    PipeWireGrabber(const Library& library, int connection, std::uint32_t node, int fps) : pw_{library} {
        try {
            start(connection, node, fps);
        } catch (...) {
            end();
            throw;
        }
    }
    ~PipeWireGrabber() override { end(); }
    PipeWireGrabber(const PipeWireGrabber&) = delete;
    PipeWireGrabber& operator=(const PipeWireGrabber&) = delete;

    bool update() override {
        setActive(true);
        const std::lock_guard lock{mutex_};
        check();
        if (!std::exchange(fresh_, false))
            return false;
        std::swap(shown_, latest_);
        return true;
    }

    Picture picture() const override {
        if (shown_.pixels.empty())
            return {};
        return {shown_.pixels.data(), static_cast<std::size_t>(shown_.width) * 4, shown_.width, shown_.height};
    }

    /// The desktop need not make pictures meanwhile.
    void idle() override {
        setActive(false);
        const std::lock_guard lock{mutex_};
        check();
    }

private:
    struct Image {
        std::vector<std::uint8_t> pixels;
        int width = 0;
        int height = 0;
    };

    /// Whatever is used by both threads may only be touched like this.
    class Lock {
    public:
        explicit Lock(const PipeWireGrabber& g) : grabber_{g} { grabber_.pw_.pw_thread_loop_lock(grabber_.loop_); }
        ~Lock() { grabber_.pw_.pw_thread_loop_unlock(grabber_.loop_); }
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;

    private:
        const PipeWireGrabber& grabber_;
    };

    void start(int connection, std::uint32_t node, int fps) {
        loop_ = pw_.pw_thread_loop_new("openspeak-screen", nullptr);
        context_ = loop_ ? pw_.pw_context_new(pw_.pw_thread_loop_get_loop(loop_), nullptr, 0) : nullptr;
        if (!context_ || pw_.pw_thread_loop_start(loop_) < 0) {
            close(connection);
            throw std::runtime_error{"PipeWire does not start"};
        }
        const Lock lock{*this};
        // Closes the connection when it is not needed any more, or does not work.
        core_ = pw_.pw_context_connect_fd(context_, connection, nullptr, 0);
        if (!core_)
            throw std::runtime_error{"PipeWire does not answer"};
        stream_ = pw_.pw_stream_new(core_, "OpenSpeak screen",
                                    pw_.pw_properties_new(PW_KEY_NODE_NAME, "OpenSpeak", PW_KEY_MEDIA_TYPE, "Video",
                                                          PW_KEY_MEDIA_CATEGORY, "Capture",
                                                          PW_KEY_MEDIA_ROLE, "Screen", nullptr));
        if (!stream_)
            throw std::runtime_error{"PipeWire has no room for us"};
        static constexpr pw_stream_events events = [] {
            pw_stream_events e{};
            e.version = PW_VERSION_STREAM_EVENTS;
            e.state_changed = [](void* self, pw_stream_state old, pw_stream_state state, const char* error) {
                static_cast<PipeWireGrabber*>(self)->stateChanged(old, state, error);
            };
            e.param_changed = [](void* self, std::uint32_t id, const spa_pod* param) {
                if (id == SPA_PARAM_Format && param)
                    static_cast<PipeWireGrabber*>(self)->formatChanged(*param);
            };
            e.process = [](void* self) { static_cast<PipeWireGrabber*>(self)->takeAll(); };
            return e;
        }();
        pw_.pw_stream_add_listener(stream_, &listener_, &events, this);

        std::array<std::uint8_t, 1024> room{};
        spa_pod_builder builder{};
        builder.data = room.data();
        builder.size = room.size();
        const auto rate = static_cast<std::uint32_t>(fps);
        const spa_rectangle usual{1920, 1080}, smallest{1, 1}, largest{kLargest, kLargest};
        const spa_fraction whenever{0, 1}, slowest{1, 1}, wanted{rate, 1}, fastest{1000, 1};
        std::array<const spa_pod*, 1> formats{static_cast<const spa_pod*>(spa_pod_builder_add_object(
            &builder, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
                                                            SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&usual, &smallest, &largest),
            // Desktops send a picture whenever something changes, and no more often than the second one says.
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&whenever, &whenever, &fastest),
            SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&wanted, &slowest, &wanted)))};
        if (pw_.pw_stream_connect(stream_, PW_DIRECTION_INPUT, node,
                                  static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
                                  formats.data(), formats.size()) < 0)
            throw std::runtime_error{"PipeWire does not deliver"};
    }

    void end() {
        if (loop_)
            pw_.pw_thread_loop_stop(loop_);
        if (stream_)
            pw_.pw_stream_destroy(stream_);
        if (core_)
            pw_.pw_core_disconnect(core_);
        if (context_)
            pw_.pw_context_destroy(context_);
        if (loop_)
            pw_.pw_thread_loop_destroy(loop_);
    }

    void setActive(bool active) {
        if (std::exchange(active_, active) == active)
            return;
        const Lock lock{*this};
        pw_.pw_stream_set_active(stream_, active);
    }

    /// Needs `mutex_`.
    void check() const {
        if (!error_.empty())
            throw std::runtime_error{error_};
        if (gone_)
            throw SourceGone{};
    }

    // From here on, on the thread of PipeWire.

    void stateChanged(pw_stream_state old, pw_stream_state state, const char* error) {
        const std::lock_guard lock{mutex_};
        if (state == PW_STREAM_STATE_ERROR)
            error_ = error && *error ? error : "PipeWire has a problem";
        else if (state == PW_STREAM_STATE_UNCONNECTED && old != PW_STREAM_STATE_UNCONNECTED)
            gone_ = true;
    }

    void formatChanged(const spa_pod& param) {
        spa_video_info_raw format{};
        std::uint32_t type = 0, subtype = 0;
        if (spa_format_parse(&param, &type, &subtype) < 0 || type != SPA_MEDIA_TYPE_video ||
            subtype != SPA_MEDIA_SUBTYPE_raw || spa_format_video_raw_parse(&param, &format) < 0)
            return;
        format_ = format;
        std::array<std::uint8_t, 1024> room{};
        spa_pod_builder builder{};
        builder.data = room.data();
        builder.size = room.size();
        std::array<const spa_pod*, 3> wishes{
            // Memory that can be read, and not some of the graphics card.
            static_cast<const spa_pod*>(spa_pod_builder_add_object(
                &builder, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_dataType,
                SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_MemFd | 1 << SPA_DATA_MemPtr))),
            static_cast<const spa_pod*>(spa_pod_builder_add_object(
                &builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
                SPA_PARAM_META_size, SPA_POD_Int(static_cast<int>(sizeof(spa_meta_header))))),
            static_cast<const spa_pod*>(spa_pod_builder_add_object(
                &builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoCrop),
                SPA_PARAM_META_size, SPA_POD_Int(static_cast<int>(sizeof(spa_meta_region)))))};
        pw_.pw_stream_update_params(stream_, wishes.data(), wishes.size());
    }

    void takeAll() {
        // Each, as one that only tells about the pointer has no picture.
        while (auto* buffer = pw_.pw_stream_dequeue_buffer(stream_)) {
            take(*buffer->buffer);
            pw_.pw_stream_queue_buffer(stream_, buffer);
        }
    }

    void take(spa_buffer& buffer) {
        const auto* header = static_cast<const spa_meta_header*>(
            spa_buffer_find_meta_data(&buffer, SPA_META_Header, sizeof(spa_meta_header)));
        if (header && (header->flags & SPA_META_HEADER_FLAG_CORRUPTED))
            return;
        if (buffer.n_datas < 1 || !buffer.datas[0].data || !buffer.datas[0].chunk)
            return;
        const auto& data = buffer.datas[0];
        const auto& chunk = *data.chunk;
        if (chunk.size == 0 || (chunk.flags & SPA_CHUNK_FLAG_CORRUPTED) || data.maxsize == 0)
            return;
        // Of a window, this may be a part of something larger.
        const auto width = format_.size.width, height = format_.size.height;
        std::uint32_t x = 0, y = 0, right = width, bottom = height;
        const auto* crop = static_cast<const spa_meta_region*>(
            spa_buffer_find_meta_data(&buffer, SPA_META_VideoCrop, sizeof(spa_meta_region)));
        if (crop && spa_meta_region_is_valid(crop)) {
            const auto& region = crop->region;
            x = std::min<std::uint32_t>(width, static_cast<std::uint32_t>(std::max(0, region.position.x)));
            y = std::min<std::uint32_t>(height, static_cast<std::uint32_t>(std::max(0, region.position.y)));
            right = std::min(width, x + std::min(kLargest, region.size.width));
            bottom = std::min(height, y + std::min(kLargest, region.size.height));
        }
        if (x >= right || y >= bottom || width > kLargest || height > kLargest)
            return;
        const std::size_t stride = chunk.stride > 0 ? static_cast<std::size_t>(chunk.stride) : std::size_t{width} * 4;
        const std::size_t offset = chunk.offset % data.maxsize;
        // Whoever sends it may be mistaken about its size.
        if (stride < std::size_t{width} * 4 || offset + stride * (bottom - 1) + std::size_t{right} * 4 > data.maxsize)
            return;
        const bool swapped = format_.format == SPA_VIDEO_FORMAT_RGBx || format_.format == SPA_VIDEO_FORMAT_RGBA;

        const std::lock_guard lock{mutex_};
        latest_.width = static_cast<int>(right - x);
        latest_.height = static_cast<int>(bottom - y);
        const std::size_t row = std::size_t{right - x} * 4;
        latest_.pixels.resize(row * (bottom - y));
        const auto* from = static_cast<const std::uint8_t*>(data.data) + offset + stride * y + std::size_t{x} * 4;
        auto* to = latest_.pixels.data();
        for (auto line = y; line < bottom; ++line, from += stride, to += row) {
            std::memcpy(to, from, row);
            if (swapped)
                for (std::size_t i = 0; i < row; i += 4)
                    std::swap(to[i], to[i + 2]);
        }
        fresh_ = true;
    }

    const Library& pw_;
    pw_thread_loop* loop_ = nullptr;
    pw_context* context_ = nullptr;
    pw_core* core_ = nullptr;
    pw_stream* stream_ = nullptr;
    spa_hook listener_{};
    bool active_ = true;
    spa_video_info_raw format_{};  ///< Only for the thread of PipeWire.

    std::mutex mutex_;  ///< Never held while waiting for the thread of PipeWire.
    Image latest_;
    bool fresh_ = false;
    bool gone_ = false;
    std::string error_;

    Image shown_;
};

}  // namespace

bool pipewire::available() { return Library::get() != nullptr; }

std::unique_ptr<ScreenGrabber> pipewire::grab(int connection, std::uint32_t node, int fps) {
    const auto* library = Library::get();
    if (!library) {
        close(connection);
        throw std::runtime_error{"PipeWire is missing"};
    }
    return std::make_unique<PipeWireGrabber>(*library, connection, node, fps);
}

}  // namespace openspeak::app
