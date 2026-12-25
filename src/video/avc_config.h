#pragma once
// H.264 as an encoder gives it, with start codes, to what MP4 holds.

#include <cstdint>
#include <span>
#include <vector>

namespace bro::video {

/// The avcC of a key picture's parameter sets; empty when it has none.
std::vector<uint8_t> avcCodecPrivate(std::span<const uint8_t> annexB);

/// A picture's units with their lengths before them, four bytes each, without
/// what the avcC says and the marks between pictures.
std::vector<uint8_t> avcSample(std::span<const uint8_t> annexB);

} // namespace bro::video
