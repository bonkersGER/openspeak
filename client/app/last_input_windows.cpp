#include "app/last_input.hpp"

#include <windows.h>

namespace openspeak::app {

std::chrono::steady_clock::time_point systemLastInput() {
    LASTINPUTINFO info{};
    info.cbSize = sizeof(info);
    if (!GetLastInputInfo(&info))
        return std::chrono::steady_clock::time_point::min();
    // Both count milliseconds since the start and wrap around together.
    const std::chrono::milliseconds idle{static_cast<DWORD>(GetTickCount() - info.dwTime)};
    return std::chrono::steady_clock::now() - idle;
}

}  // namespace openspeak::app
