#include <doctest/doctest.h>

#include <span>
#include <utility>
#include <vector>

#include "core/sound_mixer.hpp"

using openspeak::SoundMixer;

namespace {

/// Frames with this on both sides.
std::vector<float> sound(std::size_t frames, float value) { return std::vector<float>(frames * 2, value); }

/// Without all the numbers in the message.
bool same(const std::vector<float>& a, const std::vector<float>& b) { return a == b; }

}  // namespace

TEST_CASE("sounds that play together are mixed without a clock") {
    std::vector<float> out;
    SoundMixer mixer{[&](std::span<const float> samples) { out.insert(out.end(), samples.begin(), samples.end()); }};
    const auto taken = [&] { return std::exchange(out, {}); };

    // Alone, each piece goes on at once.
    mixer.add(1, sound(480, 0.25f));
    CHECK(same(taken(), sound(480, 0.25f)));
    // Two wait for each other, whatever pieces they come in.
    mixer.add(2, sound(100, 0.5f));
    CHECK(out.empty());
    mixer.add(1, sound(480, 0.25f));
    CHECK(same(taken(), sound(100, 0.75f)));
    mixer.add(2, sound(380, 0.5f));
    CHECK(same(taken(), sound(380, 0.75f)));
    // Never louder than possible.
    mixer.add(1, sound(10, 0.75f));
    mixer.add(2, sound(10, 0.75f));
    CHECK(same(taken(), sound(10, 1.0f)));
    mixer.add(1, sound(10, -0.75f));
    mixer.add(2, sound(10, -0.75f));
    CHECK(same(taken(), sound(10, -1.0f)));
}

TEST_CASE("a sound that pauses does not hold up the others") {
    std::vector<float> out;
    SoundMixer mixer{[&](std::span<const float> samples) { out.insert(out.end(), samples.begin(), samples.end()); }};
    mixer.add(1, sound(480, 0.25f));
    mixer.add(2, sound(480, 0.5f));
    mixer.add(1, sound(480, 0.25f));
    out.clear();
    std::size_t sent = 0;
    while (out.empty() && sent < 48000) {
        mixer.add(1, sound(480, 0.25f));
        sent += 480;
    }
    // Late, but complete.
    CHECK(sent == SoundMixer::kPatience);
    CHECK(same(out, sound(sent, 0.25f)));
    out.clear();
    mixer.add(1, sound(480, 0.25f));
    CHECK(same(out, sound(480, 0.25f)));
    // Going on, it takes part again.
    out.clear();
    mixer.add(2, sound(480, 0.5f));
    mixer.add(1, sound(480, 0.25f));
    CHECK(same(out, sound(480, 0.75f)));

    // One that has ended is not waited for at all.
    out.clear();
    mixer.add(1, sound(480, 0.25f));
    mixer.remove(2);
    CHECK_FALSE(out.empty());
    out.clear();
    mixer.add(1, sound(480, 0.25f));
    CHECK(same(out, sound(480, 0.25f)));
    mixer.remove(1);
    mixer.remove(1);
}
