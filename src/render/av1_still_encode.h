#pragma once

// One picture as an AV1 key frame: the sequence header and the frame a still
// image file holds.

#include <cstdint>
#include <string>
#include <vector>

namespace bro::render::av1 {

struct Still {
    int width = 0, height = 0;
    int bitDepth = 8;           // 8 or 10
    bool mono = false;          // luma only
    bool halved = false;        // chroma at half width and height (4:2:0)
    int qIndex = 0;             // 0 exact, else 1 (finest) to 255
    // H.273 code points, as the file's colour box also has them.
    int primaries = 1, transfer = 13, matrix = 6;
    bool fullRange = true;
    // Rows one after another, with no gap; chroma sizes round up.
    std::vector<uint16_t> planes[3];
};

struct CodedStill {
    std::vector<uint8_t> obus;     // sequence header, frame
    uint8_t config[4] = {};        // the body of an av1C box
};

// False, with the reason, for a size or depth it does not take.
bool encodeStill(const Still& still, CodedStill& out, std::string* why);

}  // namespace bro::render::av1
