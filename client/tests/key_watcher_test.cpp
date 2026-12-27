#include <doctest/doctest.h>

#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "core/key_watcher.hpp"

using openspeak::KeyWatcher;

namespace {

/// Another program that uses the keyboard, in place of whoever sits there.
struct Hands {
    Display* display = XOpenDisplay(nullptr);
    ~Hands() {
        if (display)
            XCloseDisplay(display);
    }
    void key(int code, bool down) {
        XTestFakeKeyEvent(display, static_cast<unsigned>(code), down, CurrentTime);
        XSync(display, False);
    }
    void button(unsigned number, bool down) {
        XTestFakeButtonEvent(display, number, down, CurrentTime);
        XSync(display, False);
    }
};

template <typename Condition>
bool soon(Condition condition) {
    for (int i = 0; i < 200 && !condition(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    return condition();
}

struct Counter {
    std::atomic<int> presses{0}, releases{0};
    auto callback() {
        return [this](bool down) { ++(down ? presses : releases); };
    }
};

}  // namespace

TEST_CASE("keys are noticed whoever they go to") {
    if (!KeyWatcher::supported()) {
        MESSAGE("no X server, so nothing is tested here");
        return;
    }
    Hands hands;
    REQUIRE(hands.display);
    const int f8 = KeyWatcher::codeOf("f8").value_or(0), f9 = KeyWatcher::codeOf("F9").value_or(0);
    REQUIRE(f8 != 0);
    REQUIRE(f9 != 0);
    REQUIRE(f8 != f9);

    Counter one, two;
    KeyWatcher first{f8, one.callback()};
    KeyWatcher second{f9, two.callback()};

    SUBCASE("each watcher hears of its own key") {
        hands.key(f8, true);
        CHECK(soon([&] { return one.presses == 1; }));
        CHECK(one.releases == 0);
        hands.key(f9, true);
        CHECK(soon([&] { return two.presses == 1; }));
        hands.key(f8, false);
        hands.key(f9, false);
        CHECK(soon([&] { return one.releases == 1 && two.releases == 1; }));
        CHECK(one.presses == 1);
        CHECK(two.presses == 1);
    }
    SUBCASE("also while a game keeps the keyboard to itself") {
        REQUIRE(XGrabKeyboard(hands.display, DefaultRootWindow(hands.display), False, GrabModeAsync, GrabModeAsync,
                              CurrentTime) == GrabSuccess);
        hands.key(f8, true);
        CHECK(soon([&] { return one.presses == 1; }));
        hands.key(f8, false);
        CHECK(soon([&] { return one.releases == 1; }));
        XUngrabKeyboard(hands.display, CurrentTime);
        XSync(hands.display, False);
    }
    SUBCASE("holding a key counts once") {
        XkbSetAutoRepeatRate(hands.display, XkbUseCoreKbd, 50, 20);
        hands.key(f8, true);
        std::this_thread::sleep_for(std::chrono::milliseconds{400});
        hands.key(f8, false);
        CHECK(soon([&] { return one.releases == 1; }));
        CHECK(one.presses == 1);
    }
    SUBCASE("a key that is held when nobody follows it any more counts as let go") {
        Counter three;
        {
            KeyWatcher third{f8, three.callback()};
            hands.key(f8, true);
            CHECK(soon([&] { return three.presses == 1; }));
        }
        CHECK(three.releases == 1);
        hands.key(f8, false);
        CHECK(soon([&] { return one.releases == 1; }));
        CHECK(three.releases == 1);
    }
}

TEST_CASE("mouse buttons are noticed as well") {
    if (!KeyWatcher::supported())
        return;
    Hands hands;
    REQUIRE(hands.display);
    Counter fourth, fifth;
    KeyWatcher back{KeyWatcher::codeOf("mouse4").value_or(0), fourth.callback()};
    KeyWatcher forward{KeyWatcher::codeOf("mouse5").value_or(0), fifth.callback()};
    hands.button(8, true);
    CHECK(soon([&] { return fourth.presses == 1; }));
    hands.button(8, false);
    CHECK(soon([&] { return fourth.releases == 1; }));
    CHECK(fifth.presses == 0);
    hands.button(9, true);
    hands.button(9, false);
    CHECK(soon([&] { return fifth.presses == 1 && fifth.releases == 1; }));
}

TEST_CASE("only keys that exist have a number") {
    CHECK_FALSE(KeyWatcher::codeOf("F0"));
    CHECK_FALSE(KeyWatcher::codeOf("F99"));
    CHECK_FALSE(KeyWatcher::codeOf("Fx"));
    CHECK_FALSE(KeyWatcher::codeOf(""));
    CHECK_FALSE(KeyWatcher::codeOf("return"));
    if (KeyWatcher::supported()) {
        CHECK(KeyWatcher::codeOf("a"));
        CHECK(KeyWatcher::codeOf("A") == KeyWatcher::codeOf("a"));
        CHECK(KeyWatcher::codeOf("A") != KeyWatcher::codeOf("B"));
    }
}
