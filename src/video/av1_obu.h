#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace bro::video {

// What Matroska / WebM asks of an AV1 track (the "AV1 Codec Mapping" for
// Matroska), from a hardware encoder's low-overhead OBU stream.

// A temporal unit as a Block holds it: the OBUs of `tu` without its temporal
// delimiters (a Block is a temporal unit already). Every OBU is kept as it
// is otherwise, so an OBU without a size field must be the last. Empty when
// `tu` does not parse as OBUs.
std::vector<uint8_t> av1BlockFromTemporalUnit(std::span<const uint8_t> tu);

// The track's CodecPrivate: an AV1CodecConfigurationRecord (av1C) read from
// the first sequence header OBU in `tu`, that OBU appended as its
// configOBUs. Empty when `tu` holds no sequence header that parses.
std::vector<uint8_t> av1CodecPrivate(std::span<const uint8_t> tu);

}  // namespace bro::video
