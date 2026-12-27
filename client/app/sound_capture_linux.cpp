#include "app/sound_capture_linux.hpp"

#include "app/sound_capture.hpp"

#include <QMetaObject>
#include <QPointer>

#include <unistd.h>

#include <pulse/pulseaudio.h>

#include <charconv>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "app/screen_grabber_linux.hpp"
#include "core/log.hpp"
#include "core/screen_sound.hpp"
#include "core/sound_mixer.hpp"

namespace openspeak::app {
namespace {

constexpr pa_sample_spec kFormat{PA_SAMPLE_FLOAT32NE, 48000, 2};

/// Whoever started a process, from /proc: "123 (a name) S 45 ...". The name may contain anything.
pid_t parentOf(pid_t process) {
    std::ifstream file{"/proc/" + std::to_string(process) + "/stat"};
    std::string text;
    std::getline(file, text, '\0');
    const auto end = text.rfind(')');
    pid_t parent = 0;
    if (end != std::string::npos && end + 4 < text.size())
        std::from_chars(text.data() + end + 4, text.data() + text.size(), parent);
    return parent;
}

/// Browsers, for example, play their sound from another process than the one with the window.
bool isPartOf(pid_t process, pid_t program) {
    for (int i = 0; i < 64 && process > 1; ++i, process = parentOf(process))
        if (process == program)
            return true;
    return false;
}

}  // namespace

struct ProgramSounds::Impl {
    Impl(std::optional<pid_t> p, Sink sink, Ended e)
        : program{p}, mixer{std::move(sink)}, ended{std::move(e)}, loop{pa_threaded_mainloop_new()} {
        if (!loop)
            throw std::runtime_error{"out of memory"};
        context = pa_context_new(pa_threaded_mainloop_get_api(loop), "OpenSpeak");
        pa_context_set_state_callback(context, [](pa_context*, void* self) { static_cast<Impl*>(self)->contextChanged(); },
                                      this);
        // A server that is not there is not to be started for this. If it fails at once, the state says so, too.
        pa_context_connect(context, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr);
        pa_threaded_mainloop_start(loop);
    }

    ~Impl() {
        pa_threaded_mainloop_lock(loop);
        ended = nullptr;
        while (!recordings.empty())
            stop(recordings.begin()->first);
        pa_context_set_state_callback(context, nullptr, nullptr);
        pa_context_set_subscribe_callback(context, nullptr, nullptr);
        pa_context_disconnect(context);
        pa_context_unref(context);
        pa_threaded_mainloop_unlock(loop);
        pa_threaded_mainloop_stop(loop);
        pa_threaded_mainloop_free(loop);
    }

    // All of this happens on the thread of `loop`, or while it is locked.

    void contextChanged() {
        const auto state = pa_context_get_state(context);
        if (state == PA_CONTEXT_READY) {
            begun = true;
            pa_context_set_subscribe_callback(
                context,
                [](pa_context*, pa_subscription_event_type_t type, std::uint32_t index, void* self) {
                    static_cast<Impl*>(self)->somethingChanged(type, index);
                },
                this);
            forget(pa_context_subscribe(context, PA_SUBSCRIPTION_MASK_SINK_INPUT, nullptr, nullptr));
            forget(pa_context_get_sink_input_info_list(context, consider, this));
        } else if (state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED) {
            log::info(std::string{"sound of the screen: "} + pa_strerror(pa_context_errno(context)));
            if (const auto tell = std::exchange(ended, nullptr))
                tell(begun);
        }
    }

    static void forget(pa_operation* operation) {
        if (operation)
            pa_operation_unref(operation);
    }

    void somethingChanged(pa_subscription_event_type_t type, std::uint32_t index) {
        if ((type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) != PA_SUBSCRIPTION_EVENT_SINK_INPUT)
            return;
        if ((type & PA_SUBSCRIPTION_EVENT_TYPE_MASK) == PA_SUBSCRIPTION_EVENT_REMOVE)
            stop(index);
        else
            forget(pa_context_get_sink_input_info(context, index, consider, this));
    }

    static void consider(pa_context*, const pa_sink_input_info* info, int, void* self) {
        if (info)
            static_cast<Impl*>(self)->consider(*info);
    }

    void consider(const pa_sink_input_info& playing) {
        // When it goes on to another device, PulseAudio ends the recording first, and then comes here again.
        if (!wanted(playing))
            stop(playing.index);
        else if (!recordings.contains(playing.index))
            record(playing.index);
    }

    bool wanted(const pa_sink_input_info& playing) const {
        // What the server itself plays is a copy of what programs play, on its way through an effect for example.
        // PipeWire marks both ends of such a way.
        if (playing.client == PA_INVALID_INDEX || pa_proplist_contains(playing.proplist, "node.link-group") > 0)
            return false;
        const char* text = pa_proplist_gets(playing.proplist, PA_PROP_APPLICATION_PROCESS_ID);
        pid_t process = 0;
        if (text)
            std::from_chars(text, text + std::strlen(text), process);
        return program ? process > 0 && isPartOf(process, *program) : process != getpid();
    }

    struct Recording {
        Impl& owner;
        std::uint32_t index;  ///< Of what is recorded.
        pa_stream* stream;
    };

    void record(std::uint32_t index) {
        // With a name of its own, as the server remembers a volume for each name.
        auto* about = pa_proplist_new();
        pa_proplist_sets(about, PA_PROP_APPLICATION_NAME, "OpenSpeak (shared sound)");
        auto* stream = pa_stream_new_with_proplist(context, "Shared sound", &kFormat, nullptr, about);
        pa_proplist_free(about);
        if (!stream)
            return;
        auto* self = &recordings.emplace(index, Recording{*this, index, stream}).first->second;
        pa_stream_set_read_callback(
            stream, [](pa_stream* s, std::size_t, void* r) { take(s, *static_cast<Recording*>(r)); }, self);
        const auto check = [](pa_stream* s, void* r) {
            if (const auto state = pa_stream_get_state(s); state == PA_STREAM_FAILED || state == PA_STREAM_TERMINATED) {
                const auto& recording = *static_cast<Recording*>(r);
                recording.owner.stop(recording.index);
            }
        };
        pa_stream_set_state_callback(stream, check, self);
        // Never of anything else, which might be the microphone. It must not be moved anyway, see below.
        pa_stream_set_moved_callback(
            stream,
            [](pa_stream*, void* r) {
                const auto& recording = *static_cast<Recording*>(r);
                recording.owner.stop(recording.index);
            },
            self);
        pa_stream_set_monitor_stream(stream, index);
        // In small pieces, or it would come late.
        pa_buffer_attr pieces{};
        pieces.maxlength = pieces.tlength = pieces.prebuf = pieces.minreq = static_cast<std::uint32_t>(-1);
        pieces.fragsize = static_cast<std::uint32_t>(pa_usec_to_bytes(20'000, &kFormat));
        constexpr auto flags = static_cast<pa_stream_flags_t>(PA_STREAM_DONT_MOVE | PA_STREAM_ADJUST_LATENCY |
                                                              PA_STREAM_START_UNMUTED |
                                                              PA_STREAM_DONT_INHIBIT_AUTO_SUSPEND);
        if (pa_stream_connect_record(stream, nullptr, &pieces, flags) < 0)
            stop(index);
    }

    static void take(pa_stream* stream, Recording& recording) {
        const void* data = nullptr;
        std::size_t bytes = 0;
        while (pa_stream_readable_size(stream) > 0 && pa_stream_peek(stream, &data, &bytes) == 0 && bytes > 0) {
            const auto count = bytes / sizeof(float);
            // Without data, there is a gap of this size.
            if (data)
                recording.owner.mixer.add(static_cast<int>(recording.index), {static_cast<const float*>(data), count});
            else
                recording.owner.mixer.add(static_cast<int>(recording.index), std::vector<float>(count));
            pa_stream_drop(stream);
        }
    }

    void stop(std::uint32_t index) {
        const auto place = recordings.find(index);
        if (place == recordings.end())
            return;
        auto* stream = place->second.stream;
        pa_stream_set_read_callback(stream, nullptr, nullptr);
        pa_stream_set_state_callback(stream, nullptr, nullptr);
        pa_stream_set_moved_callback(stream, nullptr, nullptr);
        if (pa_stream_get_state(stream) == PA_STREAM_CREATING) {
            // The server is just making it, and only takes back what it has made. Forgotten now, it would go on.
            pa_stream_set_state_callback(
                stream,
                [](pa_stream* s, void*) {
                    if (pa_stream_get_state(s) == PA_STREAM_READY)
                        pa_stream_disconnect(s);
                    else if (pa_stream_get_state(s) != PA_STREAM_CREATING)
                        pa_stream_unref(s);
                },
                nullptr);
        } else {
            pa_stream_disconnect(stream);
            pa_stream_unref(stream);
        }
        recordings.erase(place);
        mixer.remove(static_cast<int>(index));
    }

    const std::optional<pid_t> program;
    SoundMixer mixer;
    Ended ended;
    bool begun = false;
    pa_threaded_mainloop* loop;
    pa_context* context = nullptr;
    std::map<std::uint32_t, Recording> recordings;
};

ProgramSounds::ProgramSounds(std::optional<pid_t> program, Sink sink, Ended ended)
    : impl_{std::make_unique<Impl>(program, std::move(sink), std::move(ended))} {}
ProgramSounds::~ProgramSounds() = default;

struct SoundCapture::Impl {
    std::unique_ptr<ProgramSounds> sounds;
    int attempt = 0;  ///< So that the end of an earlier one does not end this.
};

SoundCapture::SoundCapture(ScreenSound& sound, QObject* parent)
    : QObject{parent}, sound_{sound}, impl_{std::make_unique<Impl>()} {}

SoundCapture::~SoundCapture() { stop(); }

bool SoundCapture::running() const { return impl_->sounds != nullptr; }

void SoundCapture::stop() {
    impl_->sounds.reset();
    ++impl_->attempt;
}

void SoundCapture::start(const ScreenCapture::Source& source) {
    stop();
    const auto fail = [this](const QString& reason) {
        QMetaObject::invokeMethod(this, [this, reason] { Q_EMIT failed(reason); }, Qt::QueuedConnection);
    };
    std::optional<pid_t> program;
    if (ScreenCapture::isWindow(source)) {
        const auto* window = std::any_cast<std::uint32_t>(&source.window);
        if (!window)
            return fail(tr("Your desktop does not tell which program the window belongs to. The sound comes along "
                           "when you share a whole screen."));
        program = x11::programOf(*window);
        // Its sound must not become that of OpenSpeak, which is the voices of the others.
        if (!program || *program == getpid())
            return fail(tr("There is no sound to record for this window."));
    }
    QPointer<SoundCapture> self{this};
    const auto ended = [self, attempt = impl_->attempt](bool begun) {
        QMetaObject::invokeMethod(
            self.data(),
            [self, attempt, begun] {
                if (!self || self->impl_->attempt != attempt)
                    return;
                self->stop();
                Q_EMIT self->failed(begun ? tr("Recording the sound has ended. Share again to go on with sound.")
                                          : tr("No sound server answers. It takes PipeWire or PulseAudio."));
            },
            Qt::QueuedConnection);
    };
    try {
        impl_->sounds = std::make_unique<ProgramSounds>(
            program, [this](std::span<const float> samples) { sound_.submit(samples); }, ended);
        log::info(std::string{"recording the sound of "} + (program ? "a program" : "the computer"));
    } catch (const std::runtime_error&) {
        fail(tr("Recording the sound did not start."));
    }
}

}  // namespace openspeak::app
