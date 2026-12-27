#pragma once

#include <chrono>
#include <memory>

namespace openspeak::app {

/// Knows when somebody last used keyboard or mouse, in whatever way this desktop tells it.
class LastInputSource {
public:
    /// Nothing if it does not tell.
    static std::unique_ptr<LastInputSource> create();
    virtual ~LastInputSource() = default;
    virtual std::chrono::steady_clock::time_point lastInput() = 0;
};

}  // namespace openspeak::app
