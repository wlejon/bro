// CSS colour parsing for the painter and the replaced controls. Delegates
// directly to htmlayout's CSS Color 4/5 parser so hex (#rgb/#rgba/#rrggbb/
// #rrggbbaa), named/system colours, and every functional notation match the
// cascade identically.

#include "layout/draw_traversal.h"
#include "css/color.h"

#include <cctype>
#include <string_view>

namespace bro::layout {

using bromath::cfromColor8;

namespace {

bool isBareCurrentColor(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    constexpr std::string_view kTarget = "currentcolor";
    if (s.size() != kTarget.size()) return false;
    for (size_t i = 0; i < kTarget.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(s[i])) != kTarget[i]) return false;
    }
    return true;
}

} // namespace

bool DrawTraversal::tryParseColor(const std::string& colorStr, bromath::Color& out) {
    if (colorStr.empty()) return false;
    // A bare `currentcolor` is left to the caller (returns false), which knows
    // the element's resolved `color` property.
    if (isBareCurrentColor(colorStr)) return false;

    htmlayout::css::Color c;
    if (!htmlayout::css::tryParseColor(colorStr, c)) return false;
    out = cfromColor8({c.r, c.g, c.b, c.a});
    return true;
}

bromath::Color DrawTraversal::parseColor(const std::string& color) {
    bromath::Color c = cfromColor8({0, 0, 0, 255});
    tryParseColor(color, c);
    return c;
}

} // namespace bro::layout
