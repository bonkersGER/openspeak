#pragma once

#include <functional>
#include <map>
#include <span>
#include <vector>

namespace openspeak {

/// Makes one sound of several that arrive in pieces, each when it likes: stereo at 48 kHz.
/// Those that play together keep each other's pace, so no clock is needed. For one thread.
class SoundMixer {
public:
    /// Two interleaved channels, left first.
    using Sink = std::function<void(std::span<const float>)>;
    /// Whoever delivers nothing while another one has this much to play is not waited for.
    static constexpr std::size_t kPatience = 48000 / 1000 * 40;

    explicit SoundMixer(Sink sink) : sink_{std::move(sink)} {}
    /// Passes on whatever is complete by now.
    void add(int from, std::span<const float> stereo);
    /// It has ended, and what it left behind is forgotten.
    void remove(int from);

private:
    struct Source {
        std::vector<float> waiting;
        bool playing = false;
    };
    void mix();

    Sink sink_;
    std::map<int, Source> sources_;
    std::vector<float> mixed_;
};

}  // namespace openspeak
