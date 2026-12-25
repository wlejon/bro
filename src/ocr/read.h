#pragma once

// The text in a picture of a page or of a screen: printed letters, found by
// drawing them in the machine's own fonts and holding them against the ink.

#include "ocr/image.h"
#include "pdf/read/text.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::ocr {

struct Options {
    std::string language = "en";   // Language::of
    float scale = 0;               // pixels to a point, for a page that has points; the boxes are in these then
    double seconds = 25;
};

struct Result {
    std::shared_ptr<const pdf::read::PageText> text;   // boxes on the picture as it was given, in pixels or in points
    std::string markdown;                              // its headings, lists and tables told by how it is set
    std::vector<float> confidence;                    // of each of its words, from 0 to 1
    float skew = 0;                                    // degrees clockwise the page was turned by
    bool whole = true;                                 // false when time ran out
    std::string refused;                               // why nothing is said of a page that cannot be read
    Judged judged;
    float fit = 0;                                     // how much of the ink the letters read leave unexplained: about 0.1 on a clean page
};
/// `rgba` is not multiplied by alpha; where it is clear there is white paper.
Result read(const uint8_t* rgba, int w, int h, const Options& options);

} // namespace bro::ocr
