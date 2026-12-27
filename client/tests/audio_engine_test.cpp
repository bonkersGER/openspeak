#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <numbers>
#include <thread>
#include <tuple>
#include <utility>

#include <opus.h>

#include "core/audio_engine.hpp"
#include "core/rtp.hpp"
#include "core/screen_sound.hpp"
#include "core/voice_gate.hpp"

using namespace openspeak;
using namespace std::chrono_literals;

namespace {

constexpr std::size_t kBlock = 480;

/// Test tones are exactly what noise suppression is meant to remove.
AudioEngine::Config unprocessed() {
    AudioEngine::Config config;
    config.processing = {false, false, false};
    // Stands still: on a busy computer the tests themselves would else make pauses that the engine
    // takes for a microphone that was gone. Tests about time have a clock of their own.
    config.clock = [] { return 1000.0; };
    return config;
}

std::vector<float> tone(float amplitude, std::size_t offset = 0) {
    std::vector<float> out(kBlock);
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = amplitude * std::sin(2 * std::numbers::pi_v<float> * 440.0f *
                                      static_cast<float>(offset + i) / kSampleRate);
    return out;
}

struct Recorder {
    explicit Recorder(AudioEngine& engine) {
        engine.setSink([this](std::vector<std::byte> packet) {
            const std::lock_guard lock{mutex};
            packets.push_back(std::move(packet));
        });
    }
    /// Waits for the encoder thread to work off what it was given.
    std::vector<std::vector<std::byte>> take() {
        for (std::size_t before = 0;;) {
            std::this_thread::sleep_for(100ms);
            const std::lock_guard lock{mutex};
            if (packets.size() == before)
                return std::exchange(packets, {});
            before = packets.size();
        }
    }
    std::mutex mutex;
    std::vector<std::vector<std::byte>> packets;
};

/// Speaks for `blocks` of 10 ms, in pieces that fit into the buffer of the microphone.
void speakFor(AudioEngine& engine, int blocks, float volume = 0.5f) {
    for (int i = 0; i < blocks; ++i) {
        engine.capture(tone(volume));
        if (i % 10 == 9)
            std::this_thread::sleep_for(30ms);
    }
}

/// Adds the speaker's id the way the server does.
std::vector<std::byte> from(std::uint8_t speaker, std::vector<std::byte> rtp) {
    rtp[0] = std::byte{0x81};
    rtp.insert(rtp.begin() + 12, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{speaker}});
    return rtp;
}

}  // namespace

TEST_CASE("the number of speakers heard at once can change") {
    AudioEngine engine{unprocessed()};
    CHECK(engine.slots() == 12);
    engine.setSlots(8);
    CHECK(engine.slots() == 8);
    engine.setSlots(40);
    CHECK(engine.slots() == AudioEngine::kMaxSlots);
    engine.setSlots(0);
    CHECK(engine.slots() == 1);
}

TEST_CASE("the voice gate") {
    VoiceGate gate;
    VoiceGate::Settings settings;
    const auto loud = tone(0.5f);
    const std::vector<float> quiet(kBlock);

    CHECK(levelDb(loud) == doctest::Approx(-9).epsilon(0.02));
    CHECK(levelDb(quiet) == doctest::Approx(-120));
    CHECK_FALSE(gate.update(levelDb(quiet), 10, settings, false));
    CHECK(gate.update(levelDb(loud), 10, settings, false));
    for (int i = 0; i < 29; ++i)
        CHECK(gate.update(levelDb(quiet), 10, settings, false));
    CHECK_FALSE(gate.update(levelDb(quiet), 10, settings, false));

    settings.mode = TransmitMode::PushToTalk;
    CHECK_FALSE(gate.update(levelDb(loud), 10, settings, false));
    CHECK(gate.update(levelDb(quiet), 10, settings, true));
    // The last syllable after the key was released.
    for (int i = 0; i < 19; ++i)
        CHECK(gate.update(levelDb(loud), 10, settings, false));
    CHECK_FALSE(gate.update(levelDb(loud), 10, settings, false));
    // Unless something else takes over.
    gate.update(levelDb(loud), 10, settings, true);
    gate.close();
    CHECK_FALSE(gate.update(levelDb(loud), 10, settings, false));
}

TEST_CASE("push-to-talk transmits while held and ends cleanly") {
    AudioEngine engine{unprocessed()};
    Recorder recorder{engine};
    engine.setGate({.mode = TransmitMode::PushToTalk});
    for (int i = 0; i < 10; ++i)
        engine.capture(tone(0.5f));
    CHECK(recorder.take().empty());

    engine.setPushToTalk(true);
    for (int i = 0; i < 10; ++i)
        engine.capture(tone(0.5f));
    const auto spoken = recorder.take();
    REQUIRE(spoken.size() == 5);
    CHECK(parseRtp(spoken[0])->marker);
    CHECK_FALSE(parseRtp(spoken[1])->marker);

    engine.setPushToTalk(false);
    speakFor(engine, 40);
    CHECK(recorder.take().size() == 11);  // 180 ms more, then a faded and a silent frame

    // Turning the microphone off ends it at once.
    engine.setPushToTalk(true);
    for (int i = 0; i < 10; ++i)
        engine.capture(tone(0.5f));
    recorder.take();
    engine.setPushToTalk(false);
    engine.setMuted(true);
    speakFor(engine, 40);
    CHECK(recorder.take().size() == 2);
}

TEST_CASE("talking is noticed while the microphone is off") {
    AudioEngine engine{unprocessed()};
    Recorder recorder{engine};
    const auto hear = [&](float volume, int blocks) {
        speakFor(engine, blocks, volume);
        recorder.take();
        return engine.talkingWhileMuted();
    };
    CHECK_FALSE(hear(0.5f, 100));  // Others hear it.
    engine.setMuted(true);
    CHECK_FALSE(hear(0.5f, 30));  // As short as a cough
    CHECK(hear(0.5f, 40));
    CHECK_FALSE(hear(0, 200));
    // Typing: loud for a moment, again and again.
    for (int i = 0; i < 15; ++i) {
        CHECK_FALSE(hear(0.5f, 2));
        CHECK_FALSE(hear(0, 12));
    }
    // With push-to-talk, only the key says that somebody wants to be heard.
    engine.setGate({.mode = TransmitMode::PushToTalk});
    CHECK_FALSE(hear(0.5f, 100));
    engine.setPushToTalk(true);
    CHECK(hear(0.5f, 60));
    engine.setMuted(false);
    CHECK_FALSE(hear(0.5f, 4));
}

TEST_CASE("the microphone test plays what was said, and transmits none of it") {
    using Test = AudioEngine::MicrophoneTest;
    AudioEngine engine{unprocessed()};
    Recorder recorder{engine};
    engine.setGate({.mode = TransmitMode::Continuous});
    speakFor(engine, 10);
    CHECK_FALSE(recorder.take().empty());

    // Also with the microphone and the sound off.
    engine.setMuted(true);
    engine.setDeafened(true);
    recorder.take();
    engine.setMuted(false);
    engine.setDeafened(false);
    engine.startMicrophoneTest();
    CHECK(engine.microphoneTest() == Test::Recording);
    std::vector<float> out(kBlock);
    for (int i = 0; i < 50 * AudioEngine::kTestSeconds && engine.microphoneTest() == Test::Recording; ++i) {
        // First, as the recording is played as soon as it is complete.
        engine.render(out);
        CHECK(std::ranges::max(out) == 0.0f);
        engine.capture(tone(0.5f));
        engine.capture(tone(0.5f));
        std::this_thread::sleep_for(3ms);
        if (i == 5)
            // A faded and a silent frame may end what was said before.
            CHECK(recorder.take().size() <= 2);
    }
    std::this_thread::sleep_for(100ms);
    REQUIRE(engine.microphoneTest() == Test::Playing);
    CHECK_FALSE(engine.transmitting());
    // Neither does the channel hear it from the speaker. Each piece is waited for until the engine has
    // seen it, as anything left over would take up the pause that follows.
    const auto speakAndWait = [&](float volume) {
        const float level = 20 * std::log10(volume) - 3;
        speakFor(engine, 2, volume);
        for (int i = 0; i < 5000 && std::abs(engine.microphoneDb() - level) > 1; ++i)
            std::this_thread::sleep_for(1ms);
        CHECK(engine.microphoneDb() == doctest::Approx(level).epsilon(0.1));
    };
    float loudest = 0;
    int blocks = 0;
    for (; engine.microphoneTest() == Test::Playing && blocks < 1000; ++blocks) {
        engine.render(out);
        loudest = std::max(loudest, std::ranges::max(out));
        if (blocks % 50 == 0)
            speakAndWait(blocks % 100 == 0 ? 0.25f : 0.5f);
    }
    CHECK(blocks == 100 * AudioEngine::kTestSeconds);
    CHECK(loudest > 0.4f);
    CHECK(recorder.take().empty());
    // A moment later the channel hears us again.
    speakFor(engine, 10);
    CHECK(recorder.take().empty());
    speakFor(engine, 30);
    CHECK_FALSE(recorder.take().empty());
}

TEST_CASE("a microphone test that is stopped leaves nothing to hear") {
    using Test = AudioEngine::MicrophoneTest;
    AudioEngine engine{unprocessed()};
    std::vector<float> out(kBlock);
    engine.startMicrophoneTest();
    speakFor(engine, 100 * AudioEngine::kTestSeconds + 10);
    std::this_thread::sleep_for(100ms);
    REQUIRE(engine.microphoneTest() == Test::Playing);
    engine.stopMicrophoneTest();
    CHECK(engine.microphoneTest() == Test::Off);
    engine.render(out);
    CHECK(std::ranges::max(out) == 0.0f);
    // Another sound is not the end of a test.
    engine.startMicrophoneTest();
    engine.play(tone(0.5f), 1);
    engine.render(out);
    engine.render(out);
    CHECK(engine.microphoneTest() == Test::Recording);
}

TEST_CASE("nothing whispered reaches the channel") {
    AudioEngine engine{unprocessed()};
    Recorder recorder{engine};
    engine.setGate({.mode = TransmitMode::Continuous});
    const auto speak = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
            engine.capture(tone(0.5f));
            if (i % 10 == 9)  // The queue of the microphone holds 200 ms.
                std::this_thread::sleep_for(20ms);
        }
        return recorder.take();
    };
    // Serialized packets have the id of the whisper where received ones have the speaker.
    const auto audience = [](const std::vector<std::byte>& p) { return parseRtp(p)->speaker; };
    for (const auto& p : speak(10))
        CHECK_FALSE(audience(p));

    // The channel gets silence to end with, then the others hear us.
    engine.setWhisperTarget(5);
    engine.setWhispering(true);
    auto packets = speak(20);
    REQUIRE(packets.size() == 10);
    for (std::size_t i = 0; i < packets.size(); ++i)
        CHECK(audience(packets[i]) == (i < 2 ? std::nullopt : std::optional{5u}));
    CHECK(parseRtp(packets[2])->marker);
    CHECK(engine.whispering());

    // Afterwards it takes a moment until the channel hears us again.
    engine.setWhispering(false);
    packets = speak(40);
    REQUIRE(packets.size() == 12);
    for (std::size_t i = 0; i < packets.size(); ++i)
        CHECK(audience(packets[i]) == (i < 2 ? std::optional{5u} : std::nullopt));
    CHECK(parseRtp(packets[2])->marker);
    CHECK(engine.transmitting());
    CHECK_FALSE(engine.whispering());

    // Not even a trace of it is left: the channel gets the same silence as from somebody who
    // has never said anything.
    engine.setWhispering(true);
    CHECK_FALSE(speak(20).empty());
    engine.setWhispering(false);
    CHECK(speak(16).size() == 2);
    const auto silence = [](AudioEngine& from, Recorder& into) {
        for (int i = 0; i < 18; ++i)
            from.capture(std::vector<float>(kBlock));
        std::vector<std::vector<std::uint8_t>> payloads;
        for (const auto& p : into.take())
            payloads.push_back(parseRtp(p)->payload);
        return payloads;
    };
    const auto after = silence(engine, recorder);
    AudioEngine untouched{unprocessed()};
    Recorder other{untouched};
    untouched.setGate({.mode = TransmitMode::Continuous});
    auto expected = silence(untouched, other);
    REQUIRE(after.size() == 7);  // without the rest of the pause
    expected.resize(after.size());
    CHECK(after == expected);

    // Whispering to nobody is silence, not a fallback to the channel.
    engine.setWhisperTarget(0);
    engine.setWhispering(true);
    packets = speak(20);
    CHECK(packets.size() == 2);
    CHECK_FALSE(engine.transmitting());
    engine.setWhispering(false);
    CHECK(speak(20).empty());

    // It needs no open gate, but a microphone that is on.
    engine.setGate({.mode = TransmitMode::PushToTalk});
    speak(10);
    engine.setWhisperTarget(6);
    engine.setWhispering(true);
    packets = speak(10);
    REQUIRE(packets.size() == 5);
    CHECK(audience(packets[0]) == 6);
    engine.setMuted(true);
    speak(10);
    CHECK(speak(10).empty());
}

TEST_CASE("after a pause of the microphone the time goes on") {
    std::atomic<double> now{1000};
    auto config = unprocessed();
    config.clock = [&now] { return now.load(); };
    AudioEngine engine{config};
    Recorder recorder{engine};
    engine.setGate({.mode = TransmitMode::Continuous});
    speakFor(engine, 10);
    const auto before = recorder.take();
    REQUIRE(before.size() == 5);
    now = 2000;  // Another microphone, for example.
    speakFor(engine, 10);
    const auto after = recorder.take();
    REQUIRE(after.size() == 5);
    CHECK(parseRtp(after[0])->marker);
    CHECK_FALSE(parseRtp(after[1])->marker);
    // One second, at 48 kHz.
    CHECK(parseRtp(after[0])->timestamp - parseRtp(before[4])->timestamp == 48000 + 960);

    // What was going on still ends in silence, also if the pause came just before that.
    now = 3000;
    engine.setMuted(true);
    speakFor(engine, 10);
    CHECK(recorder.take().size() == 2);
}

TEST_CASE("muting stops transmission in every mode") {
    AudioEngine engine{unprocessed()};
    Recorder recorder{engine};
    engine.setGate({.mode = TransmitMode::Continuous});
    engine.setMuted(true);
    for (int i = 0; i < 10; ++i)
        engine.capture(tone(0.5f));
    CHECK(recorder.take().empty());
    CHECK_FALSE(engine.transmitting());
}

TEST_CASE("speakers are decoded, mixed and individually adjustable") {
    AudioEngine sender{unprocessed()};
    AudioEngine receiver{unprocessed()};
    Recorder recorder{sender};
    sender.setGate({.mode = TransmitMode::Continuous});
    for (std::size_t i = 0; i < 20; ++i)
        sender.capture(tone(0.25f, i * kBlock));
    const auto packets = recorder.take();
    REQUIRE(packets.size() == 10);

    const auto loudness = [&] {
        for (const auto& p : packets) {
            receiver.receive(0, from(7, p));
            receiver.receive(1, from(8, p));
        }
        std::this_thread::sleep_for(50ms);  // initial buffering
        float loudest = -120;
        std::vector<float> out(kBlock);
        for (int i = 0; i < 12; ++i) {
            receiver.render(out);
            loudest = std::max(loudest, levelDb(out));
        }
        return loudest;
    };

    SUBCASE("both") { CHECK(loudness() == doctest::Approx(-9).epsilon(0.15)); }
    SUBCASE("one turned off") {
        receiver.setUserVolume(8, 0);
        CHECK(loudness() == doctest::Approx(-15).epsilon(0.15));
    }
    SUBCASE("both turned off") {
        receiver.setUserVolume(7, 0);
        receiver.setUserVolume(8, 0);
        CHECK(loudness() < -100);
    }
    SUBCASE("deafened") {
        receiver.setDeafened(true);
        CHECK(loudness() < -100);
    }
    CHECK(receiver.speakers().size() == 2);
}

TEST_CASE("somebody who spoke before is heard at once on a new connection") {
    AudioEngine sender{unprocessed()};
    AudioEngine receiver{unprocessed()};
    Recorder recorder{sender};
    sender.setGate({.mode = TransmitMode::Continuous});
    for (std::size_t i = 0; i < 20; ++i)
        sender.capture(tone(0.25f, i * kBlock));
    const auto packets = recorder.take();
    REQUIRE(packets.size() == 10);

    // The server numbers the packets of every connection from 1 on, in a stream of its own.
    const auto loudest = [&](std::uint8_t connection, int first) {
        auto sequence = first;
        for (auto packet : packets) {
            packet[2] = static_cast<std::byte>(sequence >> 8);
            packet[3] = static_cast<std::byte>(sequence & 0xff);
            packet[8] = std::byte{connection};
            ++sequence;
            receiver.receive(0, from(7, packet));
        }
        std::this_thread::sleep_for(50ms);  // initial buffering
        float level = -120;
        std::vector<float> out(kBlock);
        for (int i = 0; i < 40; ++i) {
            receiver.render(out);
            level = std::max(level, levelDb(out));
        }
        return level;
    };
    CHECK(loudest(1, 3000) > -20);
    CHECK(loudest(1, 1) < -60);  // On the same connection these are only late.
    CHECK(loudest(2, 1) > -20);
}

TEST_CASE("speaking with priority turns the others down, but not whispers") {
    AudioEngine sender{unprocessed()};
    AudioEngine receiver{unprocessed()};
    Recorder recorder{sender};
    sender.setGate({.mode = TransmitMode::Continuous});
    for (std::size_t i = 0; i < 40; ++i) {
        sender.capture(tone(0.25f, i * kBlock));
        if (i % 10 == 9)  // The queue of the microphone holds 200 ms.
            std::this_thread::sleep_for(20ms);
    }
    const auto packets = recorder.take();
    REQUIRE(packets.size() == 20);
    // Adds a second CSRC as well, as the server does for whispers and priority.
    const auto marked = [](std::uint8_t speaker, std::uint8_t mark, std::vector<std::byte> rtp) {
        rtp = from(speaker, std::move(rtp));
        rtp[0] = std::byte{0x82};
        rtp.insert(rtp.begin() + 16, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{mark}});
        return rtp;
    };
    // Only 7 is loud enough to matter; 8 speaks with priority.
    receiver.setUserVolume(8, 0.001f);
    const auto level = [&](std::optional<std::uint8_t> mark7, std::optional<std::uint8_t> mark8) {
        for (const auto& p : packets) {
            receiver.receive(0, mark7 ? marked(7, *mark7, p) : from(7, p));
            if (mark8)
                receiver.receive(1, marked(8, *mark8, p));
        }
        std::this_thread::sleep_for(50ms);  // initial buffering
        std::vector<float> out(kBlock);
        float last = -120;
        for (int i = 0; i < 20; ++i) {  // past the ramp
            receiver.render(out);
            last = levelDb(out);
        }
        return last;
    };

    SUBCASE("alone") { CHECK(level(std::nullopt, std::nullopt) == doctest::Approx(-15).epsilon(0.15)); }
    SUBCASE("turned down") {
        CHECK(level(std::nullopt, kPriorityMark) == doctest::Approx(-33).epsilon(0.1));
        const auto speakers = receiver.speakers();
        CHECK(std::ranges::count_if(speakers, [](const auto& s) { return s.priority; }) == 1);
    }
    SUBCASE("not for somebody who is turned off here") {
        receiver.setUserVolume(8, 0);
        CHECK(level(std::nullopt, kPriorityMark) == doctest::Approx(-15).epsilon(0.15));
    }
    SUBCASE("whispering") {
        CHECK(level(kWhisperedMark, kPriorityMark) == doctest::Approx(-15).epsilon(0.15));
    }
    SUBCASE("two with priority") {
        CHECK(level(kPriorityMark, kPriorityMark) == doctest::Approx(-15).epsilon(0.15));
    }
}

TEST_CASE("speaking with priority marks the packets and needs no open gate") {
    AudioEngine engine{unprocessed()};
    Recorder recorder{engine};
    engine.setGate({.mode = TransmitMode::PushToTalk});
    const auto speak = [&](int blocks) {
        for (int i = 0; i < blocks; ++i)
            engine.capture(tone(0.5f));
        return recorder.take();
    };
    const auto mark = [](const std::vector<std::byte>& p) { return parseRtp(p)->speaker; };
    CHECK(speak(10).empty());

    engine.setPrioritySpeaking(true);
    auto packets = speak(10);
    REQUIRE(packets.size() == 5);
    for (const auto& p : packets)
        CHECK(mark(p) == kPrioritySpeech);
    CHECK(engine.prioritySpeaking());

    // It ends like push-to-talk, with the mark to the last.
    engine.setPrioritySpeaking(false);
    packets = speak(10);
    REQUIRE(packets.size() == 2);
    for (const auto& p : packets)
        CHECK(mark(p) == kPrioritySpeech);
    CHECK_FALSE(engine.prioritySpeaking());

    // Whispering goes first.
    engine.setWhisperTarget(5);
    engine.setWhispering(true);
    engine.setPrioritySpeaking(true);
    packets = speak(10);
    REQUIRE_FALSE(packets.empty());
    for (const auto& p : packets)
        CHECK(mark(p) == 5u);
    CHECK_FALSE(engine.prioritySpeaking());

    engine.setMuted(true);
    engine.setWhispering(false);
    speak(10);
    CHECK(speak(10).empty());
}

TEST_CASE("a microphone that is gone does not speak on") {
    std::atomic<double> now{1000};
    auto config = unprocessed();
    config.clock = [&now] { return now.load(); };
    AudioEngine engine{config};
    Recorder recorder{engine};
    engine.setGate({.mode = TransmitMode::Continuous});
    for (int i = 0; i < 4; ++i)
        engine.capture(tone(0.5f));
    REQUIRE_FALSE(recorder.take().empty());
    CHECK(engine.transmitting());
    now = 1300;
    CHECK_FALSE(engine.transmitting());
}

TEST_CASE("garbage from the network is harmless") {
    AudioEngine engine{unprocessed()};
    std::vector<float> out(kBlock);
    for (int i = 0; i < 50; ++i) {
        RtpPacket p;
        p.sequence = static_cast<std::uint16_t>(i);
        p.timestamp = static_cast<std::uint32_t>(i) * 960;
        p.payload = {0xff, static_cast<std::uint8_t>(i * 37), 0x03, 0xff};
        engine.receive(static_cast<std::size_t>(i) % 10, serializeRtp(p));
    }
    std::this_thread::sleep_for(50ms);
    bool finite = true;
    for (int i = 0; i < 50; ++i) {
        engine.render(out);
        finite = finite && std::ranges::all_of(out, [](float s) { return std::isfinite(s); });
    }
    CHECK(finite);
}

TEST_CASE("missing voice packets are counted, pauses and late ones are not") {
    AudioEngine engine{unprocessed()};
    const auto send = [&engine](std::size_t slot, std::uint32_t speaker, int sequence, bool marker = false) {
        RtpPacket p;
        p.sequence = static_cast<std::uint16_t>(sequence);
        p.timestamp = static_cast<std::uint32_t>(sequence) * 960;
        p.speaker = speaker;
        p.marker = marker;
        p.payload = {0xf8, 0xff, 0xfe};
        engine.receive(slot, serializeRtp(p));
    };
    for (const int s : {65530, 65531, 65534, 65535, 0, 3})  // 3 missing, across the wrap.
        send(0, 7, s);
    CHECK(engine.traffic().received == 6);
    CHECK(engine.traffic().lost == 4);
    send(0, 7, 2);  // Late after all.
    CHECK(engine.traffic().lost == 3);
    send(0, 7, 200);         // A long pause, or whispers to others.
    send(0, 7, 205, true);   // A new talkspurt.
    CHECK(engine.traffic().lost == 3);
    send(0, 8, 1000);        // Somebody else takes over the stream.
    send(1, 9, 10);
    send(1, 9, 12);
    CHECK(engine.traffic().received == 12);
    CHECK(engine.traffic().lost == 4);
}

TEST_CASE("the server's report on our voice is kept for a while") {
    double now = 0;
    auto config = unprocessed();
    config.clock = [&now] { return now; };
    AudioEngine engine{config};
    CHECK_FALSE(engine.traffic().sentLoss);
    std::vector<std::byte> report(32);
    const std::uint8_t head[] = {0x81, 201, 0, 7, 1, 2, 3, 4};
    for (std::size_t i = 0; i < sizeof head; ++i)
        report[i] = std::byte{head[i]};
    for (int i = 0; i < 4; ++i)
        report[8 + static_cast<std::size_t>(i)] = std::byte{static_cast<std::uint8_t>(engine.ssrc() >> (24 - 8 * i))};
    report[12] = std::byte{26};  // About 10 %.
    engine.receiveFeedback(report);
    REQUIRE(engine.traffic().sentLoss);
    CHECK(*engine.traffic().sentLoss == doctest::Approx(26 / 256.0));
    now = 60000;
    CHECK_FALSE(engine.traffic().sentLoss);
}

TEST_CASE("music in stereo keeps its sides, and voice is in the middle") {
    // A bot playing a tone on the left only.
    int error = OPUS_OK;
    OpusEncoder* encoder = opus_encoder_create(kSampleRate, 2, OPUS_APPLICATION_AUDIO, &error);
    REQUIRE(error == OPUS_OK);
    opus_encoder_ctl(encoder, OPUS_SET_BITRATE(128000));
    AudioEngine receiver{unprocessed()};
    for (std::size_t n = 0; n < 10; ++n) {
        const auto left = tone(0.25f, n * 2 * kBlock);
        const auto more = tone(0.25f, n * 2 * kBlock + kBlock);
        std::vector<float> frame(2 * 2 * kBlock);
        for (std::size_t i = 0; i < 2 * kBlock; ++i)
            frame[2 * i] = i < kBlock ? left[i] : more[i - kBlock];
        RtpPacket packet;
        packet.sequence = static_cast<std::uint16_t>(n);
        packet.timestamp = static_cast<std::uint32_t>(n * 960);
        packet.speaker = 9;
        packet.payload.resize(1275);
        const int size = opus_encode_float(encoder, frame.data(), 960, packet.payload.data(), 1275);
        REQUIRE(size > 0);
        packet.payload.resize(static_cast<std::size_t>(size));
        receiver.receive(0, serializeRtp(packet));
    }
    opus_encoder_destroy(encoder);
    std::this_thread::sleep_for(50ms);

    float leftDb = -120, rightDb = -120;
    std::vector<float> out(2 * kBlock), left(kBlock), right(kBlock);
    for (int i = 0; i < 12; ++i) {
        receiver.renderStereo(out);
        for (std::size_t j = 0; j < kBlock; ++j)
            std::tie(left[j], right[j]) = std::pair{out[2 * j], out[2 * j + 1]};
        leftDb = std::max(leftDb, levelDb(left));
        rightDb = std::max(rightDb, levelDb(right));
    }
    CHECK(leftDb == doctest::Approx(-15).epsilon(0.15));
    CHECK(rightDb < leftDb - 20);
}

TEST_CASE("voice is played on both sides") {
    AudioEngine sender{unprocessed()};
    AudioEngine receiver{unprocessed()};
    Recorder recorder{sender};
    sender.setGate({.mode = TransmitMode::Continuous});
    for (std::size_t i = 0; i < 20; ++i)
        sender.capture(tone(0.25f, i * kBlock));
    for (const auto& p : recorder.take())
        receiver.receive(0, from(7, p));
    std::this_thread::sleep_for(50ms);
    float leftDb = -120, rightDb = -120;
    std::vector<float> out(2 * kBlock), left(kBlock), right(kBlock);
    for (int i = 0; i < 12; ++i) {
        receiver.renderStereo(out);
        for (std::size_t j = 0; j < kBlock; ++j)
            std::tie(left[j], right[j]) = std::pair{out[2 * j], out[2 * j + 1]};
        leftDb = std::max(leftDb, levelDb(left));
        rightDb = std::max(rightDb, levelDb(right));
    }
    CHECK(leftDb == doctest::Approx(-15).epsilon(0.15));
    CHECK(rightDb == doctest::Approx(leftDb).epsilon(0.01));
}

TEST_CASE("the sound of a screen is played apart from the voice of who shares it") {
    // The sharer: a tone on the left only.
    ScreenSound sound;
    std::vector<std::vector<std::byte>> sent;
    sound.setSink([&](const std::vector<std::byte>& packet) { sent.push_back(packet); });
    std::vector<float> stereo(2 * 960);
    const auto play = [&](int frames) {
        for (int n = 0; n < frames; ++n) {
            const auto left = tone(0.25f, static_cast<std::size_t>(n) * 2 * kBlock);
            const auto more = tone(0.25f, static_cast<std::size_t>(n) * 2 * kBlock + kBlock);
            for (std::size_t i = 0; i < 2 * kBlock; ++i)
                stereo[2 * i] = i < kBlock ? left[i] : more[i - kBlock];
            sound.submit(stereo);
        }
    };
    play(3);
    CHECK(sent.empty());  // Not shared, not watched.
    sound.setSharing(true);
    play(3);
    CHECK(sent.empty());
    sound.setWatched(true);
    // In pieces of any size.
    sound.submit(std::span{stereo}.first(100));
    sound.submit(std::span{stereo}.subspan(100));
    CHECK(sent.size() == 1);
    sent.clear();
    play(10);
    REQUIRE(sent.size() == 10);
    CHECK(sound.packetsSent() == 11);

    // What the server makes of it, on its way to somebody who watches.
    // `apart`: on a stream of its own rather than among the voices, as newer servers send it.
    const auto receive = [&](AudioEngine& receiver, bool apart = false) {
        for (const auto& bytes : sent) {
            auto packet = parseRtp(bytes);
            REQUIRE(packet);
            packet->speaker = 9;
            packet->screenSound = true;
            if (apart)
                receiver.receiveScreenSound(AudioEngine::kScreenSoundSlots - 1, serializeRtp(*packet));
            else
                receiver.receive(0, serializeRtp(*packet));
        }
        std::this_thread::sleep_for(50ms);
        float leftDb = -120, rightDb = -120;
        std::vector<float> out(2 * kBlock), left(kBlock), right(kBlock);
        for (int i = 0; i < 12; ++i) {
            receiver.renderStereo(out);
            for (std::size_t j = 0; j < kBlock; ++j)
                std::tie(left[j], right[j]) = std::pair{out[2 * j], out[2 * j + 1]};
            leftDb = std::max(leftDb, levelDb(left));
            rightDb = std::max(rightDb, levelDb(right));
        }
        return std::pair{leftDb, rightDb};
    };
    {
        AudioEngine receiver{unprocessed()};
        // The voice volume of the sharer does not matter.
        receiver.setUserVolume(9, 0);
        const auto [leftDb, rightDb] = receive(receiver);
        CHECK(leftDb == doctest::Approx(-15).epsilon(0.15));
        CHECK(rightDb < leftDb - 20);
        // Nobody is shown as speaking.
        CHECK(receiver.speakers().empty());
    }
    {
        AudioEngine receiver{unprocessed()};
        receiver.setScreenVolume(9, 0);
        CHECK(receive(receiver).first < -60);
    }
    {
        AudioEngine receiver{unprocessed()};
        const auto [leftDb, rightDb] = receive(receiver, true);
        CHECK(leftDb == doctest::Approx(-15).epsilon(0.15));
        CHECK(receiver.speakers().empty());
    }
    {
        AudioEngine receiver{unprocessed()};
        receiver.setScreenVolume(9, 0);
        CHECK(receive(receiver, true).first < -60);
        // Beyond the streams for it, nothing happens.
        receiver.receiveScreenSound(AudioEngine::kScreenSoundSlots, sent.front());
        receiver.receive(AudioEngine::kMaxSlots, sent.front());
        CHECK(receiver.traffic().received == sent.size());
    }
}
