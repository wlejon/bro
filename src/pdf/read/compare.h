#pragma once

// Two documents held against one another: what words were changed, wherever
// they now stand, and what is drawn differently.

#include "pdf/read/article.h"

#include <string>
#include <vector>

namespace bro::pdf::read {

enum class How : uint8_t { Added, Removed, Changed, Moved };
const char* nameOf(How h);

struct TextChange {
    How how = How::Changed;
    std::string before, after;
    std::vector<Place> beforeAt, afterAt;   // a box to a line
};
struct DrawnChange {
    How how = How::Changed;
    Place before{-1, {}}, after{-1, {}};    // of page -1 where it is not there
};
struct Comparison {
    std::vector<std::pair<int, int>> pages;   // which became which; -1 for none
    std::vector<TextChange> text;
    std::vector<DrawnChange> drawing;
    bool whole = true;                        // there was time for all of it
};

struct Version {
    Document& doc;
    TextOfPage textOf;
    const Styles& styles;
};
/// Lines that stand on page after page are compared apart: their changes have no place.
Comparison compare(const Version& before, const Version& after, bool drawing);

} // namespace bro::pdf::read
