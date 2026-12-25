#include "layout/color_value.h"

#include "css/color.h"
#include "css/color_space.h"
#include "dom/element.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace bro::layout {

namespace {

namespace cs = htmlayout::css::colorspace;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

std::string lowered(std::string_view v) {
    while (!v.empty() && isSpace(v.front())) v.remove_prefix(1);
    while (!v.empty() && isSpace(v.back())) v.remove_suffix(1);
    std::string out(v);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string_view nextWord(std::string_view& rest) {
    while (!rest.empty() && isSpace(rest.front())) rest.remove_prefix(1);
    size_t n = 0;
    if (!rest.empty() && rest.front() == '/') n = 1;
    else
        while (n < rest.size() && !isSpace(rest[n]) && rest[n] != '/') ++n;
    const std::string_view word = rest.substr(0, n);
    rest.remove_prefix(n);
    return word;
}

/// A number, a percentage (of 1) or `none`.
bool readComponent(std::string_view word, double& out) {
    if (word == "none") {
        out = 0;
        return true;
    }
    if (word.empty() || word.find_first_not_of("0123456789.+-e%") != std::string_view::npos) return false;
    const std::string text(word);
    char* end = nullptr;
    out = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || !std::isfinite(out)) return false;
    if (*end == '%') {
        out /= 100.0;
        ++end;
    }
    return *end == '\0';
}

/// "color(<space> a b c [/ alpha])" with plain components, at full precision
/// and outside sRGB where it is. False for everything else.
bool readColorFunction(const std::string& text, cs::ColorVal& out) {
    std::string_view rest = text;
    if (rest.substr(0, 6) != "color(" || rest.back() != ')') return false;
    rest = rest.substr(6, rest.size() - 7);
    const auto space = cs::spaceFromName(nextWord(rest));
    if (!space || cs::isPolar(*space) || *space == cs::Space::Lab || *space == cs::Space::OKLab) return false;
    out = cs::ColorVal{};
    out.space = *space;
    for (double& c : out.c)
        if (!readComponent(nextWord(rest), c)) return false;
    const std::string_view slash = nextWord(rest);
    if (slash.empty()) return true;
    if (slash != "/" || !readComponent(nextWord(rest), out.alpha)) return false;
    out.alpha = std::clamp(out.alpha, 0.0, 1.0);
    return nextWord(rest).empty();
}

cs::ColorVal readColor(const std::string& value) {
    const std::string text = lowered(value);
    cs::ColorVal out;
    if (readColorFunction(text, out)) return out;
    out = cs::ColorVal{};
    htmlayout::css::Color c;
    if (!htmlayout::css::tryParseColor(text, c)) return out;
    out.c[0] = c.r / 255.0;
    out.c[1] = c.g / 255.0;
    out.c[2] = c.b / 255.0;
    out.alpha = c.a / 255.0;
    return out;
}

int byteOf(double v) { return static_cast<int>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); }

/// To six places, without the zeros after the last.
std::string componentText(double v) {
    char buf[352];
    std::snprintf(buf, sizeof buf, "%.6f", v);
    std::string out = buf;
    out.erase(out.find_last_not_of('0') + 1);
    if (!out.empty() && out.back() == '.') out.pop_back();
    return out == "-0" ? "0" : out;
}

}  // namespace

std::string sanitizedColorValue(const dom::Element* el, const std::string& value) {
    const bool alpha = el && el->hasAttribute("alpha");
    const bool wide = el && lowered(el->getAttribute("colorspace")) == "display-p3";
    cs::ColorVal c = cs::convert(readColor(value), wide ? cs::Space::DisplayP3 : cs::Space::SRGB);
    if (!wide) {
        const int r = byteOf(c.c[0]), g = byteOf(c.c[1]), b = byteOf(c.c[2]);
        if (!alpha) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "#%02x%02x%02x", r & 255, g & 255, b & 255);
            return buf;
        }
        c.c[0] = r / 255.0;
        c.c[1] = g / 255.0;
        c.c[2] = b / 255.0;
        c.alpha = byteOf(c.alpha) / 255.0;
    }
    std::string out = wide ? "color(display-p3" : "color(srgb";
    for (const double v : c.c) out += " " + componentText(v);
    if (alpha && c.alpha < 1.0) out += " / " + componentText(c.alpha);
    return out + ")";
}

}  // namespace bro::layout
