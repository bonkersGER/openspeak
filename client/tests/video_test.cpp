#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <mutex>
#include <random>
#include <thread>

#include "core/h264_codec.hpp"
#include "core/h264_stream.hpp"
#include "core/rtp.hpp"
#include "core/screen_engine.hpp"
#include "core/video_codec.hpp"
#include "core/video_frame.hpp"
#include "core/video_rtp.hpp"

#ifdef _WIN32
#include <windows.h>

#include <d3d11_4.h>
#include <psapi.h>
#include <timeapi.h>
#include <wrl/client.h>

#include "core/gpu_frame_windows.hpp"
#undef small  // A macro of the Windows headers.
#endif

using namespace openspeak;
using namespace std::chrono_literals;

namespace {

/// Looks a little like a window with text. `offset` scrolls it.
std::vector<std::uint8_t> screen(int width, int height, int offset) {
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const int line = y + offset;
            const bool ink = line % 18 < 11 && ((x / 2) * 7919 + line / 18 * 104729 + (line % 18) / 2 * 31) % 5 == 0;
            auto* p = &pixels[static_cast<std::size_t>(y * width + x) * 4];
            p[0] = ink ? 40 : 250;
            p[1] = ink ? 30 : 245;
            p[2] = ink ? 20 : 240;
            p[3] = 255;
        }
    return pixels;
}

double psnr(const VideoFrame& a, const VideoFrame& b) {
    double sum = 0;
    for (std::size_t i = 0; i < a.y.size(); ++i) {
        const double difference = a.y[i] - b.y[i];
        sum += difference * difference;
    }
    return 10 * std::log10(255.0 * 255.0 / std::max(1e-9, sum / static_cast<double>(a.y.size())));
}

VideoFrame scrolled(int width, int height, int offset) {
    return fromBgra(screen(width, height, offset).data(), static_cast<std::size_t>(width) * 4, width,
                    height, 4096, 4096);
}

/// What the server adds to packets: here only who is sharing.
Packet forwarded(Packet packet) {
    packet[0] = std::byte{0x81};
    packet.insert(packet.begin() + 12, {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{7}});
    return packet;
}

EncodedFrame made(std::size_t size, bool key, std::uint8_t content) {
    return {std::vector<std::uint8_t>(size, content), key, 0};
}

}  // namespace

TEST_CASE("colors survive the conversion") {
    for (const auto& [b, g, r] : std::vector<std::array<int, 3>>{
             {0, 0, 0}, {255, 255, 255}, {128, 128, 128}, {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {30, 144, 200}}) {
        std::vector<std::uint8_t> pixels;
        for (int i = 0; i < 16; ++i)
            for (const int c : {b, g, r, 0})
                pixels.push_back(static_cast<std::uint8_t>(c));
        const auto frame = fromBgra(pixels.data(), 16, 4, 4, 100, 100);
        REQUIRE(frame.width == 4);
        std::vector<std::uint8_t> back(64);
        toBgra(frame, back.data(), 16);
        CHECK(std::abs(back[0] - b) <= 3);
        CHECK(std::abs(back[1] - g) <= 3);
        CHECK(std::abs(back[2] - r) <= 3);
        CHECK(back[3] == 255);
    }
}

TEST_CASE("whole rows become the same colors as single pixels") {
    // Wide ones are converted many pixels at once, two pixels one by one.
    VideoFrame wide{1030, 258};
    std::mt19937 random{5};
    for (auto* plane : {&wide.y, &wide.u, &wide.v})
        for (auto& value : *plane)
            value = static_cast<std::uint8_t>(random());
    const std::size_t stride = 1030 * 4 + 12;
    std::vector<std::uint8_t> pixels(stride * 258, 7);
    toBgra(wide, pixels.data(), stride);
    int wrong = 0;
    for (std::size_t row = 0; row < 258; ++row)
        for (std::size_t x = 0; x < 1030; x += 2) {
            VideoFrame small{2, 2};
            small.y = {wide.y[row * 1030 + x], wide.y[row * 1030 + x + 1], 0, 0};
            small.u = {wide.u[row / 2 * 515 + x / 2]};
            small.v = {wide.v[row / 2 * 515 + x / 2]};
            std::array<std::uint8_t, 16> two{};
            toBgra(small, two.data(), 8);
            wrong += !std::equal(two.begin(), two.begin() + 8, &pixels[row * stride + x * 4]);
        }
    CHECK(wrong == 0);
    CHECK(pixels[1030 * 4] == 7);  // Nothing beside the picture.
}

#ifdef _WIN32
TEST_CASE("a few bytes of VP9 cannot ask for gigabytes") {
    const auto memory = [] {
        PROCESS_MEMORY_COUNTERS counters{};
        REQUIRE(GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)));
        return static_cast<double>(counters.PagefileUsage) / (1024 * 1024);
    };
    // A picture that builds on the ones before, but has a size of its own. Unlike with
    // keyframes, libvpx does not tell that size beforehand.
    const auto resized = [](int width, int height) {
        std::vector<std::uint8_t> data(64);
        std::size_t at = 0;
        const auto put = [&](unsigned value, int bits) {
            for (int bit = bits - 1; bit >= 0; --bit, ++at)
                data[at / 8] |= static_cast<std::uint8_t>((value >> bit & 1) << (7 - at % 8));
        };
        put(0b10, 2);  // Frame marker
        put(0, 2);     // Profile
        put(0, 1);     // Does not show an existing one
        put(1, 1);     // No keyframe
        put(1, 1);     // Shown
        put(1, 1);     // Error resilient
        put(0, 8);     // Refreshes nothing
        put(0, 12);    // Three references, all the first
        put(0, 3);     // None has its size
        put(static_cast<unsigned>(width - 1), 16);
        put(static_cast<unsigned>(height - 1), 16);
        return data;
    };
    VideoEncoder encoder;
    encoder.setTarget(2000, 15);
    const auto key = encoder.encode(scrolled(1280, 720, 0), 0, true);
    REQUIRE(key);
    VideoDecoder decoder;
    REQUIRE(decoder.decode(key->data));

    const auto before = memory();
    CHECK(!decoder.decode(resized(11520, 11520)));
    CHECK(memory() - before < 50);
    // That it was understood at all: one within the limit does get its memory.
    VideoDecoder other;
    REQUIRE(other.decode(key->data));
    other.decode(resized(8000, 8000));
    CHECK(memory() - before > 80);
}
#endif

TEST_CASE("a slow viewer skips pictures instead of falling behind") {
    ScreenEngine sharer, viewer;
    sharer.setSinks([&](const Packet& p) { viewer.receiveVideo(0, forwarded(p)); }, {});
    viewer.setSinks([](const Packet&) {}, {[&](const Packet& p) { sharer.receiveFeedback(p); }});
    std::atomic<int> light{-1}, shown{0};
    viewer.setViewer([&](std::uint32_t, const VideoFrame& frame) {
        std::this_thread::sleep_for(50ms);
        light = frame.y[frame.y.size() / 2];
        ++shown;
    });
    sharer.share({60, 1920, 1080});
    sharer.setWatched(true);
    // Three seconds, after which more than a hundred pictures would be waiting.
    auto next = std::chrono::steady_clock::now();
    for (int i = 0; i < 180; ++i) {
        const std::vector<std::uint8_t> pixels(320 * 180 * 4, static_cast<std::uint8_t>(20 + i % 50));
        sharer.submit(pixels.data(), 320 * 4, 320, 180);
        std::this_thread::sleep_until(next += 16667us);
    }
    // After a pause: whoever wakes up late sends the next one so soon that it is left out.
    std::this_thread::sleep_for(30ms);
    const std::vector<std::uint8_t> last(320 * 180 * 4, std::uint8_t{250});
    sharer.submit(last.data(), 320 * 4, 320, 180);
    std::this_thread::sleep_for(300ms);
    MESSAGE(sharer.stats().framesSent << " sent, " << shown.load() << " shown");
    CHECK(sharer.stats().framesSent > 100);
    CHECK(shown.load() > 15);
    CHECK(light.load() > 200);
    CHECK(viewer.stats().requests == 0);  // It never had to start again.
}

TEST_CASE("large screens are made smaller, in either orientation") {
    const auto size = [](int w, int h) {
        const auto frame = fromBgra(screen(w, h, 0).data(), static_cast<std::size_t>(w) * 4, w, h, 1920, 1080);
        return std::pair{frame.width, frame.height};
    };
    CHECK(size(3840, 2160) == std::pair{1920, 1080});
    CHECK(size(1440, 2560) == std::pair{1080, 1920});
    CHECK(size(3440, 1440) == std::pair{1920, 804});
    CHECK(size(801, 601) == std::pair{800, 600});
    CHECK(size(1, 600) == std::pair{0, 0});

    // Every source pixel counts: black and white stripes become even gray.
    std::vector<std::uint8_t> stripes;
    for (int i = 0; i < 300 * 300; ++i)
        for (int c = 0; c < 4; ++c)
            stripes.push_back(i % 300 % 3 == 0 ? 255 : 0);
    const auto gray = fromBgra(stripes.data(), 1200, 300, 300, 100, 100);
    REQUIRE(gray.width == 100);
    for (const auto y : gray.y)
        REQUIRE(std::abs(y - (16 + 219 / 3)) <= 2);
}

TEST_CASE("screens are encoded quickly and stay readable") {
    VideoEncoder encoder;
    VideoDecoder decoder;
    encoder.setTarget(4000, 15);
    double encodeMs = 0, convertMs = 0, quality = 0;
    std::size_t bytes = 0;
    constexpr int kFrames = 45;
    for (int i = 0; i < kFrames; ++i) {
        const auto pixels = screen(1920, 1080, i < 30 ? 0 : (i - 30) * 6);
        const auto start = std::chrono::steady_clock::now();
        const auto frame = fromBgra(pixels.data(), 1920 * 4, 1920, 1080, 1920, 1080);
        const auto converted = std::chrono::steady_clock::now();
        const auto encoded = encoder.encode(frame, i * 67, i == 0);
        const auto done = std::chrono::steady_clock::now();
        convertMs += std::chrono::duration<double, std::milli>(converted - start).count() / kFrames;
        encodeMs += std::chrono::duration<double, std::milli>(done - converted).count() / kFrames;
        if (!encoded)
            continue;
        CHECK(encoded->key == (i == 0));
        bytes += encoded->data.size();
        const auto decoded = decoder.decode(encoded->data);
        REQUIRE(decoded);
        REQUIRE(decoded->width == 1920);
        if (i == 29)
            quality = psnr(frame, *decoded);
    }
    MESSAGE("1920x1080: convert " << convertMs << " ms, encode " << encodeMs << " ms, " << bytes * 8 / 3000
                                  << " kbit/s, " << quality << " dB when still");
    CHECK(quality > 35);
    CHECK(bytes * 8 / 3 < 6'000'000);

    // Another size needs no new encoder, and garbage breaks nothing.
    const auto small = encoder.encode(scrolled(640, 480, 0), 10000, false);
    REQUIRE(small);
    CHECK(small->key);
    CHECK(decoder.decode(small->data)->width == 640);
    CHECK_FALSE(decoder.decode(std::vector<std::uint8_t>(500, 0x83)));
    CHECK_FALSE(decoder.decode({}));
}

TEST_CASE("a 1440p screen in motion is encoded quickly") {
    VideoEncoder encoder;
    encoder.setTarget(12000, 60);
    constexpr int kWidth = 2560, kHeight = 1440, kFrames = 120;
    std::vector<VideoFrame> frames;
    for (int i = 0; i < 8; ++i)
        frames.push_back(scrolled(kWidth, kHeight, i * 9));
    double encodeMs = 0, slowest = 0;
    std::size_t bytes = 0;
    for (int i = 0; i < kFrames; ++i) {
        const auto start = std::chrono::steady_clock::now();
        const auto encoded = encoder.encode(frames[static_cast<std::size_t>(i) % frames.size()], i * 17, i == 0);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (i >= 10) {
            encodeMs += ms / (kFrames - 10);
            slowest = std::max(slowest, ms);
        }
        if (encoded)
            bytes += encoded->data.size();
    }
    MESSAGE("2560x1440 at 60: encode " << encodeMs << " ms on average, " << slowest << " ms at most, "
                                       << bytes * 8 / 2000 << " kbit/s");
    // About 17 ms on a server processor of 2016 at 2.2 GHz, which is just enough for 60 per second.
    // Desktops are faster; slower machines leave out frames instead of falling behind.
    CHECK(encodeMs < 25);
}

TEST_CASE("a screen that stands still becomes sharp within a second") {
    // As the screen engine sends it: the same picture again five times a second.
    const auto still = [](int kbps) {
        VideoEncoder encoder;
        VideoDecoder decoder;
        encoder.setTarget(kbps, 15);
        const auto frame = scrolled(1280, 720, 0);
        std::vector<double> quality;
        std::size_t largest = 0;
        for (int i = 0; i <= 5; ++i) {
            const auto encoded = encoder.encode(frame, i * 200, i == 0);
            // With few bits, it may leave out one to stay within them.
            REQUIRE((encoded || i > 0));
            if (!encoded)
                continue;
            if (i > 0)
                largest = std::max(largest, encoded->data.size());
            const auto decoded = decoder.decode(encoded->data);
            REQUIRE(decoded);
            quality.push_back(psnr(frame, *decoded));
        }
        MESSAGE(kbps << " kbps: " << quality.front() << " dB at first, " << quality.back()
                     << " dB after a second, largest repetition " << largest / 1000 << " kB");
        return std::pair{quality.back() - quality.front(), largest};
    };
    const auto [better, largest] = still(1000);
    CHECK(better > 4);
    // With few bits it stays as it was, rather than sending pictures that take long to arrive.
    const auto [poor, poorLargest] = still(150);
    CHECK(poor < better);
    CHECK(poorLargest < largest);
}

TEST_CASE("VP9 takes more effort when there is time for it") {
    VideoEncoder encoder;
    encoder.setTarget(1000, 15);
    const int first = encoder.speed();
    CHECK(first >= 5);
    CHECK(first <= 9);
    // Small pictures take hardly any time, so after a few seconds it may take more.
    for (int i = 0; i < 200; ++i)
        encoder.encode(scrolled(320, 180, i * 3), i * 67, i == 0);
    CHECK(encoder.speed() == 5);
    // Each frame rate has its own range, and a fixed speed stays.
    encoder.setTarget(1000, 60);
    CHECK(encoder.speed() == 8);
    encoder.setSpeed(9);
    for (int i = 0; i < 400; ++i)
        encoder.encode(scrolled(320, 180, i * 3), 20000 + i * 17, false);
    CHECK(encoder.speed() == 9);
    encoder.setSpeed(std::nullopt);
    CHECK(encoder.speed() == 8);
}

TEST_CASE("settings for H.264 are read from text") {
    const auto tuning = H264Tuning::parse("rc=1,quality=80,buffer=250,refresh=2");
    CHECK(tuning.rateControl == 1);
    CHECK(tuning.qualityVsSpeed == 80);
    CHECK(tuning.bufferMs == 250);
    CHECK(tuning.refresh == 2);
    CHECK(tuning.describe() == "rc=1,quality=80,buffer=250,refresh=2");
    const auto odd = H264Tuning::parse("quality=x,,rc=3,nonsense,buffer=12ms");
    CHECK(odd.rateControl == 3);
    CHECK_FALSE(odd.qualityVsSpeed);
    CHECK_FALSE(odd.bufferMs);
    CHECK(H264Tuning{}.describe() == "default");
}

TEST_CASE("frames are put together in spite of loss and disorder") {
    VideoPacketizer sender{42};
    VideoAssembler receiver;
    std::mt19937 random{1};
    std::vector<std::uint8_t> received;
    std::size_t requests = 0;
    struct Event {
        double at;
        bool toReceiver;
        Packet packet;
    };
    std::deque<Event> network;  // 20 ms in each direction, 10 % loss, some jitter
    const auto travel = [&](double now, bool toReceiver, const Packet& packet) {
        if (random() % 10 != 0)
            network.push_back({now + 20 + random() % 8, toReceiver, packet});
    };
    constexpr int kFrames = 200;
    for (double now = 0; now < kFrames * 33 + 500; now += 1) {
        if (const int frame = static_cast<int>(now) / 33; static_cast<int>(now) % 33 == 0)
            for (const auto& p : sender.split(made(1 + random() % 20000, frame == 0, static_cast<std::uint8_t>(frame)))) {
                if (frame == 0)  // Without its beginning there is nothing to wait for.
                    network.push_back({now + 20, true, p});
                else
                    travel(now, true, p);
            }
        for (std::size_t i = 0; i < network.size();) {
            if (network[i].at > now) {
                ++i;
                continue;
            }
            const auto event = std::move(network[i]);
            network.erase(network.begin() + static_cast<std::ptrdiff_t>(i));
            if (!event.toReceiver) {
                for (const auto& missing : sender.feedback(event.packet).missing)
                    travel(now, true, missing);
                continue;
            }
            const auto result = receiver.push(forwarded(event.packet), now);
            for (const auto& frame : result.frames) {
                CHECK(frame.sharer == 7);
                received.push_back(frame.data[0]);
                REQUIRE(std::ranges::all_of(frame.data, [&](auto b) { return b == frame.data[0]; }));
            }
            requests += result.control.size();
            for (const auto& control : result.control)
                travel(now, false, control);
        }
    }
    REQUIRE(received.size() >= kFrames);
    for (int i = 0; i < kFrames; ++i)
        REQUIRE(received[static_cast<std::size_t>(i)] == i);
    CHECK(requests > 50);
}

TEST_CASE("a key frame is requested when nothing else helps") {
    VideoPacketizer sender{42};
    VideoAssembler receiver;
    const auto push = [&](const Packet& p, double now) { return receiver.push(p, now); };

    // In the middle of a stream.
    auto result = push(sender.split(made(10, false, 1))[0], 0);
    REQUIRE(result.control.size() == 1);
    CHECK(sender.feedback(result.control[0]).keyframeWanted);
    CHECK_FALSE(VideoPacketizer{43}.feedback(result.control[0]).keyframeWanted);
    CHECK(push(sender.split(made(10, false, 1))[0], 500).control.empty());
    CHECK(push(sender.split(made(10, false, 1))[0], 1001).control.size() == 1);
    CHECK(push(sender.split(made(10, true, 2))[0], 1010).frames.size() == 1);

    // Something is gone for good.
    sender.split(made(10, false, 3));
    CHECK(push(sender.split(made(10, false, 4))[0], 2000).frames.empty());
    result = push(sender.split(made(10, false, 5))[0], 2020);
    REQUIRE(result.control.size() == 1);
    CHECK(sender.feedback(result.control[0]).missing.size() == 1);
    result = push(sender.split(made(10, false, 6))[0], 2700);
    CHECK(result.frames.empty());
    REQUIRE(result.control.size() == 1);
    CHECK(sender.feedback(result.control[0]).keyframeWanted);

    // A new key frame does not wait for what is missing before it.
    sender.split(made(10, false, 7));
    CHECK(push(sender.split(made(10, true, 8))[0], 2800).frames.size() == 1);
}

TEST_CASE("packets the server had to ask for count as lost") {
    // The report of a server that got everything in the end, and its question for one packet.
    const auto report = [] {
        Packet p(32);
        p[0] = std::byte{0x81}, p[1] = std::byte{201}, p[3] = std::byte{7}, p[11] = std::byte{42};
        return p;
    }();
    const auto question = [](const Packet& lost) {
        Packet p(16);
        p[0] = std::byte{0x81}, p[1] = std::byte{205}, p[3] = std::byte{3}, p[11] = std::byte{42};
        p[12] = lost[2], p[13] = lost[3];
        return p;
    };
    VideoPacketizer sender{42};
    std::vector<Packet> sent;
    const auto send = [&](int packets) {
        sent.clear();
        for (int i = 0; i < packets; ++i)
            sent.push_back(sender.split(made(10, false, 1))[0]);
    };
    send(100);
    // Asking twice for the same does not make it two.
    for (std::size_t i = 0; i < 20; ++i)
        for (int again = 0; again < 2; ++again)
            CHECK(sender.feedback(question(sent[i])).missing.size() == 1);
    CHECK(sender.feedback(report).loss == doctest::Approx(0.2));
    // Each only once, also over a long time.
    send(5000);
    CHECK(sender.feedback(report).loss == 0.0);
    // One of a few says little.
    send(5);
    sender.feedback(question(sent[0]));
    CHECK(sender.feedback(report).loss == 0.0);
    send(45);
    CHECK(sender.feedback(report).loss == doctest::Approx(0.02));
}

TEST_CASE("packets that are sent again are recognized, and garbage is harmless") {
    VideoPacketizer sender{42};
    VideoAssembler receiver;
    const auto packets = sender.split(made(2000, true, 9));
    REQUIRE(packets.size() == 2);
    receiver.push(packets[0], 0);
    auto again = *parseRtp(packets[1], kVp9PayloadType);
    const auto original = again.sequence;
    again.payload.insert(again.payload.begin(), {static_cast<std::uint8_t>(original >> 8),
                                                 static_cast<std::uint8_t>(original & 0xff)});
    again.payloadType = kVp9RepairPayloadType;
    again.ssrc = 99;
    again.sequence = 5;
    const auto result = receiver.push(serializeRtp(again), 10);
    REQUIRE(result.frames.size() == 1);
    CHECK(result.frames[0].data.size() == 2000);

    std::mt19937 random{2};
    for (int i = 0; i < 5000; ++i) {
        Packet junk(random() % 60);
        for (auto& b : junk)
            b = static_cast<std::byte>(random());
        if (junk.size() > 12) {
            junk[0] = static_cast<std::byte>(0x80 | (random() % 64));
            junk[1] = static_cast<std::byte>(i % 2 ? 98 : 99);
        }
        receiver.push(junk, i);
        sender.feedback(junk);
        if (junk.size() > 12) {
            junk[1] = static_cast<std::byte>(200 + random() % 8);
            junk[2] = std::byte{0};
            junk[3] = static_cast<std::byte>(junk.size() / 4 - 1);
            sender.feedback(junk);
        }
    }
}

TEST_CASE("a screen gets from one engine to another, if somebody is watching") {
    ScreenEngine sharer, viewer;
    sharer.setSinks([&](const Packet& p) { viewer.receiveVideo(0, forwarded(p)); }, {});
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::uint8_t> seen;
    viewer.setSinks([](const Packet&) {}, {[&](const Packet& p) { sharer.receiveFeedback(p); }});
    viewer.setViewer([&](std::uint32_t who, VideoFrame frame) {
        CHECK(who == 7);
        const std::lock_guard lock{mutex};
        seen.push_back(frame.y[0]);
        changed.notify_all();
    });
    const auto show = [&](int brightness) {
        const std::vector<std::uint8_t> pixels(320 * 240 * 4, static_cast<std::uint8_t>(brightness));
        sharer.submit(pixels.data(), 320 * 4, 320, 240);
    };
    const auto waitFor = [&](int brightness) {
        const int light = 16 + brightness * 219 / 255;
        std::unique_lock lock{mutex};
        // A still picture gets sharper with every repetition; slow machines repeat it less often.
        return changed.wait_for(lock, 3s, [&] { return !seen.empty() && std::abs(seen.back() - light) < 8; });
    };
    show(200);  // Not shared yet.
    sharer.share({});
    show(200);  // Nobody is watching.
    std::this_thread::sleep_for(300ms);
    CHECK(sharer.stats().bytesSent == 0);
    sharer.setWatched(true);
    std::this_thread::sleep_for(300ms);
    CHECK(sharer.stats().bytesSent == 0);  // That picture was not meant for anybody.
    show(100);
    CHECK(waitFor(100));
    std::this_thread::sleep_for(100ms);
    show(220);
    CHECK(waitFor(220));

    // Sharing something else never shows the old picture again.
    sharer.stopSharing();
    std::this_thread::sleep_for(100ms);
    {
        const std::lock_guard lock{mutex};
        seen.clear();
    }
    sharer.share({});
    std::this_thread::sleep_for(500ms);
    {
        const std::lock_guard lock{mutex};
        CHECK(seen.empty());
    }
    show(50);
    CHECK(waitFor(50));
    {
        const std::lock_guard lock{mutex};
        for (const auto light : seen)
            CHECK(light < 80);
    }

    // The same without stopping: whoever watches sees what comes next, in another size.
    show(180);
    std::this_thread::sleep_for(100ms);
    sharer.share({.fps = 30});
    std::this_thread::sleep_for(300ms);  // What was on its way has arrived.
    {
        const std::lock_guard lock{mutex};
        seen.clear();
    }
    std::this_thread::sleep_for(500ms);
    {
        const std::lock_guard lock{mutex};
        CHECK(seen.empty());
    }
    const std::vector<std::uint8_t> wider(640 * 200 * 4, std::uint8_t{110});
    sharer.submit(wider.data(), 640 * 4, 640, 200);
    CHECK(waitFor(110));
}

namespace {

/// NAL units in Annex B, each with a start code of four bytes.
std::vector<std::uint8_t> annexB(const std::vector<std::vector<std::uint8_t>>& units) {
    std::vector<std::uint8_t> out;
    for (const auto& unit : units) {
        out.insert(out.end(), {0, 0, 0, 1});
        out.insert(out.end(), unit.begin(), unit.end());
    }
    return out;
}

std::vector<std::uint8_t> unit(std::uint8_t header, std::size_t size, std::uint8_t content) {
    std::vector<std::uint8_t> out(size, content);
    out[0] = header;
    return out;
}

/// The type of the first NAL unit.
int firstUnit(const std::vector<std::uint8_t>& data) { return data.size() > 4 ? data[4] & 0x1f : -1; }

void allowSoftwareH264(bool allowed) {
#ifdef _WIN32
    _putenv_s("OPENSPEAK_H264_SOFTWARE", allowed ? "1" : "");
#else
    allowed ? setenv("OPENSPEAK_H264_SOFTWARE", "1", 1) : unsetenv("OPENSPEAK_H264_SOFTWARE");
#endif
}

}  // namespace

TEST_CASE("the sharer may send less than the server allows, never more") {
    ScreenEngine engine;
    engine.setMaxKbps(8000);
    ScreenEngine::Quality quality;
    engine.share(quality);
    CHECK(engine.stats().targetKbps == 8000);
    quality.maxKbps = 3000;
    engine.share(quality);
    CHECK(engine.stats().targetKbps == 3000);
    // A new limit of the server while sharing: the lower one counts.
    engine.setMaxKbps(2000);
    CHECK(engine.stats().targetKbps == 2000);
    engine.setMaxKbps(12000);
    CHECK(engine.stats().targetKbps == 3000);
    quality.maxKbps = 20000;
    engine.share(quality);
    CHECK(engine.stats().targetKbps == 12000);
}

TEST_CASE("H.264 is split into packets and put together again") {
    VideoPacketizer sender{42};
    VideoAssembler receiver;
    const auto key = annexB({unit(0x67, 12, 1), unit(0x68, 4, 2), unit(0x65, 3001, 3)});
    const auto packets = sender.split({key, true, 900, VideoCodec::H264});
    // The parameter sets alone, then the slice in fragments.
    REQUIRE(packets.size() == 5);
    for (std::size_t i = 0; i < packets.size(); ++i) {
        const auto packet = parseRtp(packets[i], kH264PayloadType);
        REQUIRE(packet);
        CHECK(packet->marker == (i + 1 == packets.size()));
        CHECK(packet->payload.size() <= 1150);
    }
    CHECK(parseRtp(packets[0], kH264PayloadType)->payload[0] == 0x67);
    CHECK((parseRtp(packets[2], kH264PayloadType)->payload[0] & 0x1f) == 28);

    std::vector<VideoAssembler::Frame> frames;
    for (const auto& packet : packets)
        for (auto& frame : receiver.push(forwarded(packet), 0).frames)
            frames.push_back(std::move(frame));
    REQUIRE(frames.size() == 1);
    CHECK(frames[0].key);
    CHECK(frames[0].codec == VideoCodec::H264);
    CHECK(frames[0].sharer == 7);
    CHECK(frames[0].data == key);

    // A frame that needs the ones before, with one packet lost on the way.
    const auto inter = annexB({unit(0x41, 2500, 4)});
    const auto parts = sender.split({inter, false, 1800, VideoCodec::H264});
    REQUIRE(parts.size() == 3);
    CHECK(receiver.push(forwarded(parts[0]), 10).frames.empty());
    CHECK(receiver.push(forwarded(parts[2]), 30).frames.empty());
    auto result = receiver.push(forwarded(parts[2]), 50);  // Asks only after a moment.
    CHECK(result.frames.empty());
    REQUIRE(result.control.size() == 1);
    const auto missing = sender.feedback(result.control[0]).missing;
    REQUIRE(missing.size() == 1);
    result = receiver.push(forwarded(missing[0]), 40);
    REQUIRE(result.frames.size() == 1);
    CHECK_FALSE(result.frames[0].key);
    CHECK(result.frames[0].data == inter);

    // Small units may also come together in one packet (STAP-A), as other senders do it.
    RtpPacket together;
    together.payloadType = kH264PayloadType;
    together.sequence = 60000;
    together.ssrc = 5;
    together.marker = true;
    together.payload = {24, 0, 3, 0x67, 1, 1, 0, 2, 0x68, 2, 0, 3, 0x65, 3, 3};
    VideoAssembler other;
    const auto joined = other.push(forwarded(serializeRtp(together)), 0);
    REQUIRE(joined.frames.size() == 1);
    CHECK(joined.frames[0].key);
    CHECK(joined.frames[0].data == annexB({{0x67, 1, 1}, {0x68, 2}, {0x65, 3, 3}}));
}

TEST_CASE("H.264 is sent without what nobody needs") {
    const auto annexB = [](const std::vector<std::vector<std::uint8_t>>& units) {
        std::vector<std::uint8_t> data;
        for (const auto& unit : units) {
            data.insert(data.end(), {0, 0, 0, 1});
            data.insert(data.end(), unit.begin(), unit.end());
        }
        return data;
    };
    const std::vector<std::uint8_t> sps{0x67, 1, 1}, pps{0x68, 2}, key{0x65, 3, 3}, inter{0x41, 4}, sei{0x06, 5}, delimiter{0x09, 6},
        filler{0x0c, 0xff, 0xff};
    const auto sets = annexB({sps, pps});
    CHECK(isH264Key(annexB({delimiter, sps, pps, key})));
    CHECK(!isH264Key(annexB({sei, inter})));
    CHECK(!isH264Key({}));
    // The sets go first, and come from elsewhere only if there are none.
    CHECK(tidyH264(annexB({delimiter, sei, sps, pps, key, filler}), {}, true) == annexB({sps, pps, key}));
    CHECK(tidyH264(annexB({sei, sps, sei, key, pps}), sets, true) == annexB({sps, pps, key}));
    CHECK(tidyH264(annexB({key}), annexB({sei, sps, pps}), true) == annexB({sps, pps, key}));
    CHECK(tidyH264(annexB({inter, filler}), sets, false) == annexB({inter}));
    CHECK(tidyH264({}, {}, true).empty());
}

/// Pictures as Windows encoded them, each after its length in four bytes: 640x360, first the same one six
/// times and then scrolling, and at last one of 322x242. OPENSPEAK_RECORD_H264=1 makes the file again.
std::vector<std::vector<std::uint8_t>> recordedH264() {
    const std::string path = OPENSPEAK_TEST_DATA "/screen.h264";
    const auto original = [](int i) { return scrolled(640, 360, i < 6 ? 0 : (i - 6) * 6); };
    if (std::getenv("OPENSPEAK_RECORD_H264")) {
        const auto encoder = H264Encoder::create(true);
        REQUIRE(encoder);
        encoder->setTarget(1500, 30);
        std::ofstream file{path, std::ios::binary};
        for (int i = 0; i < 17; ++i) {
            const auto out = encoder->encode(i < 16 ? original(i) : scrolled(322, 242, 0), i * 33, i == 0);
            REQUIRE(out);
            for (int shift = 24; shift >= 0; shift -= 8)
                file.put(static_cast<char>(out->data.size() >> shift));
            file.write(reinterpret_cast<const char*>(out->data.data()), static_cast<std::streamsize>(out->data.size()));
        }
    }
    std::ifstream file{path, std::ios::binary};
    REQUIRE(file);
    std::vector<std::vector<std::uint8_t>> pictures;
    for (std::array<std::uint8_t, 4> size; file.read(reinterpret_cast<char*>(size.data()), 4);) {
        std::vector<std::uint8_t> data(std::size_t{size[0]} << 24 | std::size_t{size[1]} << 16 | std::size_t{size[2]} << 8 | size[3]);
        file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
        REQUIRE(file);
        pictures.push_back(std::move(data));
    }
    return pictures;
}

TEST_CASE("screens in H.264 as Windows sends them are shown at once") {
    if (!H264Decoder::available()) {
        MESSAGE("no H.264 here");
        return;
    }
    const auto pictures = recordedH264();
    REQUIRE(pictures.size() == 17);
    const auto decoder = H264Decoder::create();
    REQUIRE(decoder);
    for (int i = 0; i < 17; ++i) {
        INFO("picture ", i);
        const auto decoded = decoder->decode(pictures[static_cast<std::size_t>(i)]);
        REQUIRE(decoded.ok);
        REQUIRE(decoded.frame);
        const auto original = i < 16 ? scrolled(640, 360, i < 6 ? 0 : (i - 6) * 6) : scrolled(322, 242, 0);
        REQUIRE(decoded.frame->width == original.width);
        REQUIRE(decoded.frame->height == original.height);
        if (i > 3 && i < 16)
            CHECK(psnr(original, *decoded.frame) > 28);
    }
}

TEST_CASE("broken H.264 breaks nothing") {
    if (!H264Decoder::available())
        return;
    const auto pictures = recordedH264();
    std::mt19937 random{7};
    const auto start = std::chrono::steady_clock::now();
    int refused = 0;
    for (int round = 0; round < 60; ++round) {
        const auto decoder = H264Decoder::create();
        REQUIRE(decoder);
        for (auto data : pictures) {
            if (random() % 4 == 0)
                data.resize(random() % data.size());
            for (auto hits = random() % 4; hits > 0 && !data.empty(); --hits)
                data[random() % data.size()] = static_cast<std::uint8_t>(random());
            const auto decoded = decoder->decode(data);
            refused += !decoded.ok;
            if (decoded.frame)
                CHECK(decoded.frame->y.size() == static_cast<std::size_t>(decoded.frame->width) * decoded.frame->height);
        }
    }
#ifndef _WIN32  // Windows shows whatever it can make of it.
    CHECK(refused > 0);
#endif
    MESSAGE(refused << " of " << 60 * pictures.size() << " refused, in "
                    << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count() << " ms");
    // Without a key frame there is nothing to build on.
    const auto late = H264Decoder::create();
    CHECK(!late->decode(pictures[3]).frame);
}

TEST_CASE("H.264 comes out of the encoder readable, with the parameter sets first") {
    const auto encoder = H264Encoder::create(true);
    if (!encoder || !H264Decoder::available()) {
        MESSAGE("no H.264 here");
        return;
    }
    MESSAGE("encoder: " << encoder->name());
    const auto decoder = H264Decoder::create();
    REQUIRE(decoder);
    encoder->setTarget(4000, 30);
    int encoded = 0, shown = 0;
    double quality = 0, encodeMs = 0;
    for (int i = 0; i < 30; ++i) {
        const auto frame = scrolled(1280, 720, i < 15 ? 0 : (i - 15) * 6);
        const auto start = std::chrono::steady_clock::now();
        const auto out = encoder->encode(frame, i * 33, i == 0);
        encodeMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 30;
        if (!out)
            continue;
        ++encoded;
        CHECK(out->codec == VideoCodec::H264);
        CHECK(out->key == (i == 0));
        if (out->key)
            CHECK(firstUnit(out->data) == 7);
        const auto decoded = decoder->decode(out->data);
        REQUIRE(decoded.ok);
        if (!decoded.frame)
            continue;
        ++shown;
        CHECK(decoded.frame->width == 1280);
        CHECK(decoded.frame->height == 720);
        if (i == 14)
            quality = psnr(frame, *decoded.frame);
    }
    MESSAGE("1280x720: encode " << encodeMs << " ms, " << quality << " dB when still");
    CHECK(encoded >= 28);
    CHECK(shown >= 28);
    CHECK(quality > 30);

    // Key frames when asked for, and another size.
    const auto again = encoder->encode(scrolled(1280, 720, 0), 31 * 33, true);
    REQUIRE(again);
    CHECK(again->key);
    CHECK(firstUnit(again->data) == 7);
    const auto small = encoder->encode(scrolled(642, 482, 0), 32 * 33, false);
    REQUIRE(small);
    CHECK(small->key);
    CHECK(firstUnit(small->data) == 7);
    const auto decoded = decoder->decode(small->data);
    REQUIRE(decoded.ok);
    REQUIRE(decoded.frame);
    CHECK(decoded.frame->width == 642);
    CHECK(decoded.frame->height == 482);
    // Garbage breaks nothing.
    decoder->decode(std::vector<std::uint8_t>(500, 0x83));
    decoder->decode({});
}

TEST_CASE("H.264 keeps to the bitrate, also when it changes") {
    const auto encoder = H264Encoder::create(true);
    if (!encoder || !H264Decoder::available())
        return;
    const auto decoder = H264Decoder::create();
    REQUIRE(decoder);
    // Small squares, new ones each time: more than fits into any of these bitrates.
    std::mt19937 random{3};
    const auto picture = [&] {
        VideoFrame frame{640, 360};
        std::ranges::fill(frame.u, std::uint8_t{128});
        std::ranges::fill(frame.v, std::uint8_t{128});
        for (int y = 0; y < 360; y += 4)
            for (int x = 0; x < 640; x += 4) {
                const auto light = static_cast<std::uint8_t>(60 + random() % 120);
                for (int row = y; row < y + 4; ++row)
                    std::fill_n(frame.y.begin() + row * 640 + x, 4, light);
            }
        return frame;
    };
    std::int64_t ms = 0;
    // Whatever leaves the encoder in these pictures, in kbit/s.
    const auto run = [&](int kbps, int pictures) {
        std::size_t bytes = 0;
        for (int i = 0; i < pictures; ++i, ms += 33) {
            encoder->setTarget(kbps, 30);
            for (auto out = encoder->encode(picture(), ms, ms == 0); out; out = encoder->more()) {
                CHECK(out->key == isH264Key(out->data));
                REQUIRE(decoder->decode(out->data).ok);
                bytes += out->data.size();
            }
        }
        return static_cast<int>(static_cast<std::int64_t>(bytes) * 8 / (pictures * 33));
    };
    run(6000, 30);
    const int much = run(6000, 60);
    run(1000, 30);
    const int little = run(1000, 60);
    run(6000, 30);
    const int again = run(6000, 60);
    MESSAGE("6000, 1000 and 6000 kbit/s wanted: " << much << ", " << little << ", " << again);
    CHECK(little < 2000);
    CHECK(much > little * 2);
    CHECK(again > little * 2);
    CHECK(much < 9000);
}

TEST_CASE("screens go in H.264 while all who watch can show it") {
    allowSoftwareH264(true);
    struct Reset {
        ~Reset() { allowSoftwareH264(false); }
    } reset;
    if (!H264Encoder::create(true) || !ScreenEngine::canShowH264()) {
        MESSAGE("no H.264 here");
        return;
    }
    ScreenEngine sharer, viewer;
    sharer.setSinks([&](const Packet& p) { viewer.receiveVideo(0, forwarded(p)); }, {});
    viewer.setSinks([](const Packet&) {}, {[&](const Packet& p) { sharer.receiveFeedback(p); }});
    std::mutex mutex;
    std::condition_variable changed;
    int light = -1;
    viewer.setViewer([&](std::uint32_t, VideoFrame frame) {
        const std::lock_guard lock{mutex};
        light = frame.y[frame.y.size() / 2];
        changed.notify_all();
    });
    const auto show = [&](int brightness) {
        const std::vector<std::uint8_t> pixels(640 * 360 * 4, static_cast<std::uint8_t>(brightness));
        sharer.submit(pixels.data(), 640 * 4, 640, 360);
    };
    const auto waitFor = [&](int brightness) {
        const int wanted = 16 + brightness * 219 / 255;
        std::unique_lock lock{mutex};
        return changed.wait_for(lock, 5s, [&] { return std::abs(light - wanted) < 8; });
    };
    sharer.setH264Watchers(true);
    sharer.share({30, 1920, 1080});
    sharer.setWatched(true);
    show(100);
    REQUIRE(waitFor(100));
    CHECK(viewer.codecOf(7) == VideoCodec::H264);
    CHECK(sharer.stats().codec == VideoCodec::H264);

    // Somebody who cannot show it starts watching: VP9 from the next frame on.
    sharer.setH264Watchers(false);
    std::this_thread::sleep_for(100ms);
    show(200);
    REQUIRE(waitFor(200));
    CHECK(viewer.codecOf(7) == VideoCodec::Vp9);
    CHECK(sharer.stats().codec == VideoCodec::Vp9);

    // And back, unless the graphics card must not encode.
    sharer.setH264Watchers(true);
    std::this_thread::sleep_for(100ms);
    show(60);
    REQUIRE(waitFor(60));
    CHECK(viewer.codecOf(7) == VideoCodec::H264);
    sharer.setHardware(false);
    std::this_thread::sleep_for(100ms);
    show(160);
    REQUIRE(waitFor(160));
    CHECK(viewer.codecOf(7) == VideoCodec::Vp9);
}

#ifdef _WIN32
namespace {

using Microsoft::WRL::ComPtr;

ComPtr<ID3D11Device> device(D3D_DRIVER_TYPE type) {
    ComPtr<ID3D11Device> made;
    for (const UINT more : {UINT{D3D11_CREATE_DEVICE_VIDEO_SUPPORT}, UINT{0}})
        if (SUCCEEDED(D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | more, nullptr, 0,
                                        D3D11_SDK_VERSION, &made, nullptr, nullptr))) {
            ComPtr<ID3D11Multithread> protection;
            REQUIRE(SUCCEEDED(made.As(&protection)));
            protection->SetMultithreadProtected(TRUE);
            return made;
        }
    return nullptr;
}

ComPtr<ID3D11Texture2D> upload(ID3D11Device* card, const std::vector<std::uint8_t>& pixels, int width, int height) {
    D3D11_TEXTURE2D_DESC wanted{};
    wanted.Width = static_cast<UINT>(width);
    wanted.Height = static_cast<UINT>(height);
    wanted.MipLevels = wanted.ArraySize = wanted.SampleDesc.Count = 1;
    wanted.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    wanted.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), static_cast<UINT>(width) * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    REQUIRE(SUCCEEDED(card->CreateTexture2D(&wanted, &data, &texture)));
    return texture;
}

int largestDifference(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    REQUIRE(a.size() == b.size());
    int largest = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        largest = std::max(largest, std::abs(a[i] - b[i]));
    return largest;
}

}  // namespace

TEST_CASE("the graphics card converts pictures just as the processor does") {
    for (const auto type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        const auto card = device(type);
        if (!card)
            continue;
        CAPTURE(type);
        std::unique_ptr<GpuConverter> converter;
        try {
            converter = std::make_unique<GpuConverter>(card.Get());
        } catch (const std::exception& e) {
            MESSAGE(e.what());
            continue;
        }
        struct Size {
            int width, height;
        };
        for (const auto& [width, height] :
             {Size{640, 360}, Size{1921, 1081}, Size{2560, 1440}, Size{3840, 2160}, Size{1440, 2560}, Size{1701, 903}}) {
            CAPTURE(width);
            CAPTURE(height);
            auto pixels = screen(width, height, 5);
            // Colors too, not only text.
            for (int y = height / 2; y < height; ++y)
                for (int x = 0; x < width; ++x) {
                    auto* p = &pixels[static_cast<std::size_t>(y * width + x) * 4];
                    p[0] = static_cast<std::uint8_t>(x * 3 + y);
                    p[1] = static_cast<std::uint8_t>(y * 5);
                    p[2] = static_cast<std::uint8_t>(x + y * 2);
                }
            const auto stride = static_cast<std::size_t>(width) * 4;
            const auto expected = fromBgra(pixels.data(), stride, width, height, 1920, 1080);
            const auto frame = converter->convert(upload(card.Get(), pixels, width, height).Get(), 1920, 1080);
            REQUIRE(frame);
            CHECK(frame->width() == expected.width);
            CHECK(frame->height() == expected.height);
            const auto got = frame->read();
            // The processor rounds in between, once for each pixel and once for the color.
            CHECK(largestDifference(got.y, expected.y) <= 2);
            CHECK(largestDifference(got.u, expected.u) <= 3);
            CHECK(largestDifference(got.v, expected.v) <= 3);
            MESSAGE(width << " x " << height << ": " << psnr(got, expected) << " dB alike");
        }
        // Whoever keeps all of them gets no more, and then again as soon as they are let go of.
        const auto texture = upload(card.Get(), screen(640, 360, 0), 640, 360);
        std::vector<std::shared_ptr<const GpuFrame>> kept;
        CHECK_THROWS([&] {
            for (int i = 0; i < 100; ++i)
                kept.push_back(converter->convert(texture.Get(), 1920, 1080));
        }());
        kept.clear();
        CHECK(converter->convert(texture.Get(), 1920, 1080));
    }
}

TEST_CASE("pictures go from the graphics card into its encoder") {
    const auto card = device(D3D_DRIVER_TYPE_HARDWARE);
    const auto encoder = H264Encoder::create();
    if (!card || !encoder || !H264Decoder::available()) {
        MESSAGE("no graphics card that encodes here");
        return;
    }
    GpuConverter converter{card.Get()};
    std::vector<ComPtr<ID3D11Texture2D>> textures;
    std::vector<VideoFrame> expected;
    for (int i = 0; i < 4; ++i) {
        const auto pixels = screen(2560, 1440, i * 6);
        textures.push_back(upload(card.Get(), pixels, 2560, 1440));
        expected.push_back(fromBgra(pixels.data(), 2560 * 4, 2560, 1440, 1920, 1080));
    }
    constexpr int kFrames = 240;
    // As while capturing. Waiting for the encoder takes 15 ms otherwise.
    timeBeginPeriod(1);
    struct Reset {
        ~Reset() { timeEndPeriod(1); }
    } reset;
    // How much the worst picture is like the original, with the same ones from either memory.
    const auto worstOf = [&](bool onCard, int kbps) {
        const auto made = H264Encoder::create();
        REQUIRE(made);
        auto& by = *made;
        const auto decoder = H264Decoder::create();
        REQUIRE(decoder);
        by.setTarget(kbps, 60);
        int shown = 0;
        double encodeMs = 0, worst = 1000;
        for (int i = 0; i < kFrames; ++i) {
            // Ten times the same one each, which then has to look like it and not like another.
            const auto which = static_cast<std::size_t>(i / 10 % 4);
            const auto begin = std::chrono::steady_clock::now();
            const auto out = onCard ? by.encode(converter.convert(textures[which].Get(), 1920, 1080), i * 17, i == 100)
                                    : by.encode(expected[which], i * 17, i == 100);
            encodeMs +=
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / kFrames;
            if (!out)
                continue;
            if (i == 0 || i == 100)
                CHECK(out->key);
            const auto decoded = decoder->decode(out->data);
            REQUIRE(decoded.ok);
            while (by.more()) {
            }
            if (!decoded.frame)
                continue;
            ++shown;
            REQUIRE(decoded.frame->width == 1920);
            REQUIRE(decoded.frame->height == 1080);
            if (i % 10 == 9)
                worst = std::min(worst, psnr(*decoded.frame, expected[which]));
        }
        CHECK(shown >= kFrames - 2);
        MESSAGE(by.name() << std::string{onCard ? ", on the card, " : ", in memory, "} << kbps << " kbps: " << encodeMs
                          << " ms, at least " << worst << " dB");
        return worst;
    };
    for (const int kbps : {12000, 50000}) {
        const double inMemory = worstOf(false, kbps), onCard = worstOf(true, kbps);
        CHECK(onCard > inMemory - 1);
        // With less, this much text that jumps is blurred from either.
        if (kbps == 50000)
            CHECK(onCard > 30);
    }
    // Ordinary pictures in between, as after a change of the source.
    REQUIRE(encoder->encode(converter.convert(textures[0].Get(), 1920, 1080), 0, false));
    const auto ordinary = encoder->encode(expected[0], 17, false);
    REQUIRE(ordinary);
    CHECK(ordinary->key);
}

TEST_CASE("pictures on the graphics card reach viewers with either codec") {
    auto card = device(D3D_DRIVER_TYPE_HARDWARE);
    if (!card)
        card = device(D3D_DRIVER_TYPE_WARP);
    if (!card)
        return;
    std::unique_ptr<GpuConverter> converter;
    try {
        converter = std::make_unique<GpuConverter>(card.Get());
    } catch (const std::exception& e) {
        MESSAGE(e.what());
        return;
    }
    ScreenEngine sharer, viewer;
    sharer.setSinks([&](const Packet& p) { viewer.receiveVideo(0, forwarded(p)); }, {});
    viewer.setSinks([](const Packet&) {}, {[&](const Packet& p) { sharer.receiveFeedback(p); }});
    std::mutex mutex;
    std::condition_variable changed;
    int light = -1;
    viewer.setViewer([&](std::uint32_t, VideoFrame frame) {
        const std::lock_guard lock{mutex};
        light = frame.y[frame.y.size() / 2];
        changed.notify_all();
    });
    const auto show = [&](int brightness) {
        const std::vector<std::uint8_t> pixels(640 * 360 * 4, static_cast<std::uint8_t>(brightness));
        sharer.submit(converter->convert(upload(card.Get(), pixels, 640, 360).Get(), 1920, 1080));
    };
    const auto waitFor = [&](int brightness) {
        const int wanted = 16 + brightness * 219 / 255;
        std::unique_lock lock{mutex};
        return changed.wait_for(lock, 5s, [&] { return std::abs(light - wanted) < 8; });
    };
    CHECK(!sharer.wantsGpuFrames());
    sharer.share({30, 1920, 1080});
    sharer.setWatched(true);
    // Nobody asked for them, but they are sent all the same.
    show(100);
    REQUIRE(waitFor(100));
    CHECK(viewer.codecOf(7) == VideoCodec::Vp9);
    CHECK(!sharer.stats().onCard);

    if (!H264Encoder::create() || !ScreenEngine::canShowH264())
        return;
    sharer.setH264Watchers(true);
    CHECK(sharer.wantsGpuFrames());
    std::this_thread::sleep_for(100ms);
    show(200);
    REQUIRE(waitFor(200));
    MESSAGE("stays on the graphics card: " << sharer.stats().onCard);
    // Back while nothing new comes: the last picture has to be fetched.
    sharer.setH264Watchers(false);
    std::this_thread::sleep_for(600ms);
    CHECK(viewer.codecOf(7) == VideoCodec::Vp9);
    REQUIRE(waitFor(200));
    // Sharing again works after everything was let go of.
    sharer.stopSharing();
    std::this_thread::sleep_for(100ms);
    sharer.setH264Watchers(true);
    sharer.share({30, 1920, 1080});
    show(60);
    REQUIRE(waitFor(60));
}

TEST_CASE("pictures of another graphics card than the encoder's go through ordinary memory") {
    // Windows' own encoder knows no graphics card at all, which is as good as another one.
    allowSoftwareH264(true);
    struct Reset {
        ~Reset() { allowSoftwareH264(false); }
    } reset;
    const auto card = device(D3D_DRIVER_TYPE_WARP);
    if (!card || !H264Encoder::create(true) || !ScreenEngine::canShowH264())
        return;
    std::unique_ptr<GpuConverter> converter;
    try {
        converter = std::make_unique<GpuConverter>(card.Get());
    } catch (const std::exception& e) {
        MESSAGE(e.what());
        return;
    }
    ScreenEngine sharer;
    std::atomic<int> packets{0};
    sharer.setSinks([&](const Packet&) { ++packets; }, {});
    sharer.setH264Watchers(true);
    sharer.share({30, 1920, 1080});
    sharer.setWatched(true);
    REQUIRE(sharer.wantsGpuFrames());
    sharer.submit(converter->convert(upload(card.Get(), screen(640, 360, 0), 640, 360).Get(), 1920, 1080));
    for (int i = 0; i < 100 && packets == 0; ++i)
        std::this_thread::sleep_for(50ms);
    CHECK(packets > 0);
    CHECK(sharer.stats().codec == VideoCodec::H264);
    CHECK(!sharer.stats().onCard);
    CHECK(!sharer.wantsGpuFrames());
}
TEST_CASE("pictures of decoders can be opened by whoever draws them") {
    const auto card = device(D3D_DRIVER_TYPE_HARDWARE);
    if (!card) {
        MESSAGE("no graphics card");
        return;
    }
    std::unique_ptr<GpuConverter> converter;
    std::unique_ptr<SharedFramePool> pool;
    try {
        converter = std::make_unique<GpuConverter>(card.Get());
        pool = std::make_unique<SharedFramePool>(card.Get());
    } catch (const std::exception& e) {
        MESSAGE(e.what());
        return;
    }
    const auto pixels = screen(1281, 721, 3);
    const auto converted = converter->convert(upload(card.Get(), pixels, 1281, 721).Get(), 1920, 1080);
    REQUIRE(converted);
    const auto* source = dynamic_cast<const D3dFrame*>(converted.get());
    REQUIRE(source);
    const auto expected = converted->read();
    // Smaller than the texture it comes from, as decoders hand out pictures in larger ones.
    const auto shared = pool->copy(source->texture(), 0, expected.width - 2, expected.height - 2);
    REQUIRE(shared);
    CHECK(shared->width() == expected.width - 2);
    CHECK(shared->height() == expected.height - 2);
    const auto got = shared->read();
    REQUIRE(got.width == expected.width - 2);
    for (int row = 0; row < got.height; row += 37)
        for (int column = 0; column < got.width; column += 11)
            REQUIRE(got.y[static_cast<std::size_t>(row) * got.width + column] ==
                    expected.y[static_cast<std::size_t>(row) * expected.width + column]);
    for (int row = 0; row < got.height / 2; row += 17)
        for (int column = 0; column < got.width / 2; column += 7) {
            REQUIRE(got.u[static_cast<std::size_t>(row) * (got.width / 2) + column] ==
                    expected.u[static_cast<std::size_t>(row) * (expected.width / 2) + column]);
            REQUIRE(got.v[static_cast<std::size_t>(row) * (got.width / 2) + column] ==
                    expected.v[static_cast<std::size_t>(row) * (expected.width / 2) + column]);
        }

    // Another device opens it, as the one that draws does.
    const auto other = device(D3D_DRIVER_TYPE_HARDWARE);
    REQUIRE(other);
    ComPtr<ID3D11Device1> opener;
    REQUIRE(SUCCEEDED(other.As(&opener)));
    ComPtr<ID3D11Texture2D> opened;
    REQUIRE(SUCCEEDED(opener->OpenSharedResource1(shared->shared(), IID_PPV_ARGS(&opened))));
    ComPtr<IDXGIKeyedMutex> mutex;
    REQUIRE(SUCCEEDED(opened.As(&mutex)));
    REQUIRE(mutex->AcquireSync(0, 1000) == S_OK);
    const auto there = readNv12(other.Get(), opened.Get(), got.width, got.height);
    mutex->ReleaseSync(0);
    CHECK(there.y == got.y);
    CHECK(there.u == got.u);
    CHECK(there.v == got.v);

    // Textures are used again, and whoever keeps too many gets no more for a while.
    const auto id = shared->texture_id();
    std::vector<std::shared_ptr<const SharedFrame>> kept;
    kept.push_back(shared);
    for (int i = 0; i < 30; ++i)
        if (auto more = pool->copy(source->texture(), 0, got.width, got.height))
            kept.push_back(std::move(more));
    CHECK(kept.size() < 30);
    for (std::size_t i = 1; i < kept.size(); ++i)
        CHECK(kept[i]->texture_id() != id);
    kept.clear();
    CHECK(pool->copy(source->texture(), 0, got.width, got.height));
}

TEST_CASE("H.264 decoded with the graphics card looks as decoded with the processor") {
    const auto encoder = H264Encoder::create(true);
    if (!encoder || !H264Decoder::available()) {
        MESSAGE("no H.264 here");
        return;
    }
    const auto onCard = H264Decoder::create(true);
    if (!onCard) {
        MESSAGE("the graphics card does not decode H.264 here");
        return;
    }
    const auto onProcessor = H264Decoder::create();
    REQUIRE(onProcessor);
    encoder->setTarget(4000, 30);
    int fromCard = 0, fromMemory = 0;
    for (int i = 0; i < 20; ++i) {
        const auto out = encoder->encode(scrolled(1282, 722, i * 4), i * 33, i == 0);
        if (!out)
            continue;
        auto card = onCard->decode(out->data);
        const auto processor = onProcessor->decode(out->data);
        REQUIRE(card.ok);
        REQUIRE(processor.ok);
        if (!processor.frame)
            continue;
        VideoFrame got;
        if (card.card) {
            ++fromCard;
            got = card.card->read();
        } else if (card.frame) {
            ++fromMemory;
            got = std::move(*card.frame);
        } else {
            continue;
        }
        REQUIRE(got.width == processor.frame->width);
        REQUIRE(got.height == processor.frame->height);
        CHECK(psnr(got, *processor.frame) > 45);
    }
    MESSAGE(fromCard << " pictures stayed on the graphics card, " << fromMemory << " came in ordinary memory");
    CHECK(fromCard + fromMemory >= 18);
}

TEST_CASE("screens decoded with the graphics card reach whoever draws from there") {
    allowSoftwareH264(true);
    struct Reset {
        ~Reset() { allowSoftwareH264(false); }
    } reset;
    if (!H264Encoder::create(true) || !ScreenEngine::canShowH264()) {
        MESSAGE("no H.264 here");
        return;
    }
    const bool cardDecodes = H264Decoder::create(true) != nullptr;
    ScreenEngine sharer, viewer;
    sharer.setSinks([&](const Packet& p) { viewer.receiveVideo(0, forwarded(p)); }, {});
    viewer.setSinks([](const Packet&) {}, {[&](const Packet& p) { sharer.receiveFeedback(p); }});
    std::mutex mutex;
    std::condition_variable changed;
    int inMemory = 0, onCard = 0, light = -1;
    viewer.setViewer([&](std::uint32_t, VideoFrame frame) {
        const std::lock_guard lock{mutex};
        ++inMemory;
        light = frame.y[frame.y.size() / 2];
        changed.notify_all();
    });
    viewer.setCardViewer([&](std::uint32_t, std::shared_ptr<const GpuFrame> frame) {
        CHECK(dynamic_cast<const SharedFrame*>(frame.get()));
        const auto read = frame->read();
        const std::lock_guard lock{mutex};
        ++onCard;
        light = read.y[read.y.size() / 2];
        changed.notify_all();
    });
    const auto show = [&](int brightness) {
        const std::vector<std::uint8_t> pixels(640 * 360 * 4, static_cast<std::uint8_t>(brightness));
        sharer.submit(pixels.data(), 640 * 4, 640, 360);
    };
    const auto waitFor = [&](int brightness) {
        const int wanted = 16 + brightness * 219 / 255;
        std::unique_lock lock{mutex};
        return changed.wait_for(lock, 5s, [&] { return std::abs(light - wanted) < 8; });
    };
    viewer.setDecodeOnCard(true);
    sharer.setH264Watchers(true);
    sharer.share({30, 1920, 1080});
    sharer.setWatched(true);
    show(100);
    REQUIRE(waitFor(100));
    CHECK(viewer.codecOf(7) == VideoCodec::H264);
    {
        const std::lock_guard lock{mutex};
        MESSAGE(onCard << " on the graphics card, " << inMemory << " in ordinary memory");
        CHECK((onCard > 0) == cardDecodes);
    }
    // Switched off, they come in ordinary memory again.
    viewer.setDecodeOnCard(false);
    std::this_thread::sleep_for(100ms);
    {
        const std::lock_guard lock{mutex};
        onCard = inMemory = 0;
    }
    show(200);
    REQUIRE(waitFor(200));
    const std::lock_guard lock{mutex};
    CHECK(inMemory > 0);
    CHECK(onCard == 0);
}
#endif
