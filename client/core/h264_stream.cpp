#include "core/h264_stream.hpp"

#include <algorithm>

#include "core/video_rtp.hpp"

namespace openspeak {
namespace {

constexpr int kKeySlice = 5, kSei = 6, kSps = 7, kPps = 8, kDelimiter = 9, kFiller = 12;

using Unit = std::span<const std::uint8_t>;

int typeOf(Unit unit) { return unit.empty() ? 0 : unit[0] & 0x1f; }
bool isSet(Unit unit) { return typeOf(unit) == kSps || typeOf(unit) == kPps; }

}  // namespace

bool isH264Key(std::span<const std::uint8_t> frame) {
    const auto units = nalUnits(frame);
    return std::ranges::any_of(units, [](Unit unit) { return typeOf(unit) == kKeySlice; });
}

std::vector<std::uint8_t> tidyH264(std::span<const std::uint8_t> frame, std::span<const std::uint8_t> parameterSets,
                                   bool key) {
    auto units = nalUnits(frame);
    std::erase_if(units, [](Unit unit) {
        // Filler is there to reach a constant bitrate, even while the picture stands still.
        const int type = typeOf(unit);
        return unit.empty() || type == kSei || type == kDelimiter || type == kFiller;
    });
    if (key && std::ranges::none_of(units, [](Unit unit) { return typeOf(unit) == kSps; })) {
        auto sets = nalUnits(parameterSets);
        std::erase_if(sets, [](Unit unit) { return !isSet(unit); });
        units.insert(units.begin(), sets.begin(), sets.end());
    }
    std::ranges::stable_partition(units, isSet);
    std::vector<std::uint8_t> out;
    out.reserve(frame.size() + parameterSets.size() + 16);
    for (const auto unit : units) {
        out.insert(out.end(), {0, 0, 0, 1});
        out.insert(out.end(), unit.begin(), unit.end());
    }
    return out;
}

}  // namespace openspeak
