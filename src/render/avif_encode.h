#pragma once

// AVIF files from pixels: AV1 stills (av1_still_encode.h) in a HEIF file.

#include <cstdint>
#include <string>
#include <vector>

namespace bro::render {

struct AvifOptions {
    int quality = 70;        // 0..100
    bool lossless = false;   // the same pixels back; quality and fullChroma are not looked at
    int depth = 8;           // 8 or 10 bits a sample
    bool fullChroma = false; // 4:4:4, else 4:2:0
};

// rgba: 8 bits a channel, alpha not multiplied in, rows `stride` bytes apart.
// Alpha is stored only where some pixel is not opaque. False, with the
// reason, when there is no file.
bool encodeAvif(const uint8_t* rgba, int width, int height, int stride, const AvifOptions& options,
                std::vector<uint8_t>& out, std::string* why = nullptr);

}  // namespace bro::render
