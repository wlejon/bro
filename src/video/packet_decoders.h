#pragma once

#include "video/audio_decoder.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace bro::video {

/// G.711, eight bits a sample: A-law, else mu-law.
std::unique_ptr<AudioDecoder> createG711Decoder(bool alaw, uint32_t sampleRate, uint32_t channels);

/// AAC whose packets are ADTS frames (ISO 13818-7), and say for themselves
/// what the decoder has to know.
std::unique_ptr<AudioDecoder> createAdtsDecoder();

/// MPEG audio of any layer, a frame in each packet. A frame that is made from
/// ones that were not given is silence.
std::unique_ptr<AudioDecoder> createMp3Decoder();

/// FLAC, whole frames in each packet. `description`: how the file begins,
/// "fLaC" and its STREAMINFO block; null for another.
std::unique_ptr<AudioDecoder> createFlacDecoder(const std::vector<uint8_t>& description);

} // namespace bro::video
