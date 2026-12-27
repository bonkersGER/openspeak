#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace openspeak {

/// Whether receivers can begin with this frame in Annex B.
bool isH264Key(std::span<const std::uint8_t> frame);

/// The frame as receivers get it: the parameter sets first, each in a unit of its own, and nothing that they do
/// not need. A key frame without parameter sets gets `parameterSets`, as some encoders give them apart.
std::vector<std::uint8_t> tidyH264(std::span<const std::uint8_t> frame, std::span<const std::uint8_t> parameterSets,
                                   bool key);

}  // namespace openspeak
