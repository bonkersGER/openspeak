#include "core/log.hpp"

#include <cstddef>
#include <memory>
#include <mutex>
#include <utility>

namespace openspeak::log {

namespace {

std::mutex mutex;
std::shared_ptr<const Sink> current;

}  // namespace

void setSink(Sink sink) {
    auto next = sink ? std::make_shared<const Sink>(std::move(sink)) : nullptr;
    const std::lock_guard lock{mutex};
    current = std::move(next);
}

void write(Level level, std::string_view text) {
    std::shared_ptr<const Sink> sink;
    {
        const std::lock_guard lock{mutex};
        sink = current;
    }
    // Outside the lock, so that setting a sink never waits for a slow one. It stays alive while
    // it runs.
    if (sink)
        (*sink)(level, text);
}

std::string brief(std::string_view text) {
    constexpr std::size_t kMost = 200;
    if (text.size() <= kMost)
        return std::string{text};
    auto end = kMost;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
        --end;
    return std::string{text.substr(0, end)} + "...";
}

}  // namespace openspeak::log
