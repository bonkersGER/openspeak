#pragma once

#include <chrono>

namespace openspeak::app {

/// When keyboard or mouse were last used anywhere on the computer, or the earliest time there is where
/// the system does not tell. Only for the thread of the window, about once a second.
std::chrono::steady_clock::time_point systemLastInput();

}  // namespace openspeak::app
