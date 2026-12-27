#pragma once

#include <sys/types.h>

#include <functional>
#include <memory>
#include <optional>
#include <span>

namespace openspeak::app {

/// What programs play, recorded from PulseAudio, or from PipeWire, which speaks the same language.
/// Each program by itself, as only this leaves out some of them.
class ProgramSounds {
public:
    /// Two interleaved channels at 48 kHz.
    using Sink = std::function<void(std::span<const float>)>;
    /// No server answers, or it has ended. `begun` tells whether anything has worked before.
    using Ended = std::function<void(bool begun)>;

    /// Of `program` and all that it has started, or of everybody but this process. Calls both functions
    /// from a thread of its own, but not after its end.
    ProgramSounds(std::optional<pid_t> program, Sink sink, Ended ended);
    ~ProgramSounds();
    ProgramSounds(const ProgramSounds&) = delete;
    ProgramSounds& operator=(const ProgramSounds&) = delete;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak::app
