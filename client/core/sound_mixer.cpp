#include "core/sound_mixer.hpp"

#include <algorithm>

namespace openspeak {

void SoundMixer::add(int from, std::span<const float> stereo) {
    auto& source = sources_[from];
    source.waiting.insert(source.waiting.end(), stereo.begin(), stereo.end() - static_cast<std::ptrdiff_t>(stereo.size() % 2));
    source.playing = source.playing || !source.waiting.empty();
    mix();
}

void SoundMixer::remove(int from) {
    sources_.erase(from);
    mix();
}

void SoundMixer::mix() {
    for (;;) {
        std::size_t longest = 0;
        for (const auto& [from, source] : sources_)
            longest = std::max(longest, source.waiting.size());
        if (longest == 0)
            return;
        auto ready = longest;
        for (auto& [from, source] : sources_) {
            if (source.waiting.empty() && longest >= kPatience * 2)
                source.playing = false;
            if (source.playing)
                ready = std::min(ready, source.waiting.size());
        }
        if (ready == 0)
            return;
        mixed_.assign(ready, 0.0f);
        for (auto& [from, source] : sources_) {
            if (source.waiting.empty())
                continue;
            for (std::size_t i = 0; i < ready; ++i)
                mixed_[i] += source.waiting[i];
            source.waiting.erase(source.waiting.begin(), source.waiting.begin() + static_cast<std::ptrdiff_t>(ready));
        }
        for (auto& value : mixed_)
            value = std::clamp(value, -1.0f, 1.0f);
        sink_(mixed_);
    }
}

}  // namespace openspeak
