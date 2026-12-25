#include "layout/image_candidates.h"

#include "css/length.h"
#include "css/parser.h"
#include "dom/document.h"
#include "dom/element.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace bro::layout {

namespace {

using htmlayout::css::MediaContext;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
    return s;
}

bool named(const dom::Node* n, std::string_view upper, std::string_view lower) {
    if (!n || n->nodeType() != dom::NodeType::Element) return false;
    const std::string& tag = static_cast<const dom::Element*>(n)->tagName();
    return tag == upper || tag == lower;
}

// ---- srcset ----------------------------------------------------------------

// HTML's valid non-negative integer.
bool integerOf(std::string_view s, int& out) {
    if (s.empty() || !std::all_of(s.begin(), s.end(), isDigit)) return false;
    const double v = std::strtod(std::string(s).c_str(), nullptr);
    out = v > 2147483647.0 ? 2147483647 : static_cast<int>(v);
    return true;
}

// HTML's valid floating-point number: `-`? digits? (. digits)? (e [+-]? digits)?
bool numberOf(std::string_view s, double& out) {
    size_t i = 0;
    const auto digits = [&] {
        const size_t from = i;
        while (i < s.size() && isDigit(s[i])) ++i;
        return i > from;
    };
    if (i < s.size() && s[i] == '-') ++i;
    const bool whole = digits();
    if (i < s.size() && s[i] == '.') {
        ++i;
        if (!digits()) return false;
    } else if (!whole) {
        return false;
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
        if (!digits()) return false;
    }
    if (i != s.size()) return false;
    out = std::strtod(std::string(s).c_str(), nullptr);
    return true;
}

bool applyDescriptors(const std::vector<std::string>& descriptors, ImageCandidate& c) {
    bool density = false, height = false;
    for (const std::string& d : descriptors) {
        const std::string_view value = std::string_view(d).substr(0, d.size() - 1);
        int whole = 0;
        double real = 0;
        if (d.back() == 'w' && integerOf(value, whole)) {
            if (c.width || density || whole == 0) return false;
            c.width = whole;
        } else if (d.back() == 'x' && numberOf(value, real)) {
            if (c.width || density || height || real < 0) return false;
            c.density = real;
            density = true;
        } else if (d.back() == 'h' && integerOf(value, whole)) {
            if (height || density || whole == 0) return false;
            height = true;
        } else {
            return false;
        }
    }
    return !height || c.width;
}

// ---- sizes -----------------------------------------------------------------

// Where a comment was: it parts two tokens and is no white space.
constexpr char kGap = '\x01';

bool isGap(char c) { return isSpace(c) || c == kGap; }

std::string withoutComments(std::string_view s) {
    std::string out;
    char quote = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (quote) {
            if (s[i] == quote) quote = 0;
        } else if (s[i] == '"' || s[i] == '\'') {
            quote = s[i];
        } else if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '*') {
            const size_t end = s.find("*/", i + 2);
            out += kGap;
            if (end == std::string_view::npos) break;
            i = end + 1;
            continue;
        }
        if (s[i] == '\\' && i + 1 < s.size()) out += s[i++];
        out += s[i];
    }
    return out;
}

bool isOpen(char c) { return c == '(' || c == '[' || c == '{'; }
bool isClose(char c) { return c == ')' || c == ']' || c == '}'; }
char closerOf(char c) { return c == '(' ? ')' : c == '[' ? ']' : '}'; }

size_t afterString(std::string_view s, size_t i) {
    const char quote = s[i++];
    while (i < s.size() && s[i] != quote) i += s[i] == '\\' ? 2 : 1;
    return std::min(i + 1, s.size());
}

// Past the block that opens at `i`. `missing` counts what the text ends
// without; `stray` is set by a closer of nothing.
size_t afterBlock(std::string_view s, size_t i, size_t* missing = nullptr, bool* stray = nullptr) {
    std::string open;
    while (i < s.size()) {
        const char c = s[i];
        if (c == '"' || c == '\'') {
            i = afterString(s, i);
            continue;
        }
        if (c == '\\') {
            i += 2;
            continue;
        }
        if (isOpen(c)) open += closerOf(c);
        else if (!open.empty() && c == open.back()) open.pop_back();
        else if (stray && isClose(c)) *stray = true;
        ++i;
        if (open.empty()) return i;
    }
    if (missing) *missing = open.size();
    return s.size();
}

// CSS component values, near enough: a block, a function, a string, or the
// characters up to the next of those or to a gap.
std::vector<std::string_view> components(std::string_view s) {
    std::vector<std::string_view> out;
    size_t i = 0;
    while (i < s.size()) {
        if (isGap(s[i])) {
            ++i;
            continue;
        }
        const size_t from = i;
        if (isOpen(s[i])) {
            i = afterBlock(s, i);
        } else if (s[i] == '"' || s[i] == '\'') {
            i = afterString(s, i);
        } else {
            while (i < s.size() && !isGap(s[i]) && !isOpen(s[i]) && s[i] != '"' && s[i] != '\'')
                i = std::min(i + (s[i] == '\\' ? 2 : 1), s.size());
            if (i < s.size() && s[i] == '(') i = afterBlock(s, i);
        }
        out.push_back(s.substr(from, i - from));
    }
    return out;
}

std::vector<std::string_view> splitAtCommas(std::string_view s) {
    std::vector<std::string_view> out;
    size_t from = 0, i = 0;
    while (i < s.size()) {
        if (s[i] == ',') {
            out.push_back(s.substr(from, i - from));
            from = ++i;
        } else if (isOpen(s[i])) {
            i = afterBlock(s, i);
        } else if (s[i] == '"' || s[i] == '\'') {
            i = afterString(s, i);
        } else {
            i = std::min(i + (s[i] == '\\' ? 2 : 1), s.size());
        }
    }
    out.push_back(s.substr(from));
    return out;
}

// A <length>, not negative, in px; below 0 for anything else. em and its like
// are of the initial font, whatever the element's is.
double lengthOf(std::string_view s, const MediaContext& media) {
    constexpr float kFont = 16.0f;
    htmlayout::css::setLengthViewport(media.viewportWidth, media.viewportHeight);
    if (const size_t paren = s.find('('); paren != std::string_view::npos) {
        const std::string name = lowered(s.substr(0, paren));
        if (name.empty() || !std::all_of(name.begin(), name.end(), [](char c) { return (c >= 'a' && c <= 'z') || c == '-'; }))
            return -1;
        size_t missing = 0;
        afterBlock(s, paren, &missing);
        std::string whole = name + std::string(s.substr(paren));
        std::replace(whole.begin(), whole.end(), kGap, ' ');
        whole.append(missing, ')');
        if (whole.find('%') != std::string::npos || !htmlayout::css::isLengthMathFunction(whole)) return -1;
        return std::max(0.0f, htmlayout::css::evalLengthCalc(whole, 0.0f, kFont));
    }
    size_t i = 0;
    const auto digits = [&] {
        const size_t from = i;
        while (i < s.size() && isDigit(s[i])) ++i;
        return i > from;
    };
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
    const bool whole = digits();
    if (i + 1 < s.size() && s[i] == '.' && isDigit(s[i + 1])) {
        ++i;
        digits();
    } else if (!whole) {
        return -1;
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        const size_t sign = i + 1 < s.size() && (s[i + 1] == '+' || s[i + 1] == '-') ? 1 : 0;
        if (i + 1 + sign < s.size() && isDigit(s[i + 1 + sign])) {
            i += 1 + sign;
            digits();
        }
    }
    const double value = std::strtod(std::string(s.substr(0, i)).c_str(), nullptr);
    std::string unit;
    for (char c : s.substr(i))
        if (c != '\\') unit += c;
    unit = lowered(unit);
    if (value < 0) return -1;
    if (unit.empty()) return value == 0 ? 0 : -1;
    static constexpr const char* kUnits[] = {
        "px", "em", "ex", "ch", "rem", "cap", "ic", "lh", "rlh", "cm", "mm", "q", "in", "pt", "pc",
        "vw", "vh", "vi", "vb", "vmin", "vmax", "svw", "svh", "svi", "svb", "svmin", "svmax",
        "lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax", "dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax"};
    if (std::none_of(std::begin(kUnits), std::end(kUnits), [&](const char* u) { return unit == u; })) return -1;
    if (unit == "cap" || unit == "ic" || unit == "lh" || unit == "rlh") unit = "em";
    char text[64];
    std::snprintf(text, sizeof text, "%.9g", value);
    return htmlayout::css::resolveSingleLength(text + unit, 0.0f, kFont);
}

enum class Truth { No, Yes, Unknown, Invalid };

Truth conditionOf(const std::vector<std::string_view>& parts, const MediaContext& media);

// `(feature)`, `(condition)`, or a function there is none of.
Truth inParens(std::string_view s, const MediaContext& media) {
    if (s.empty()) return Truth::Invalid;
    const size_t open = s.find('(');
    bool stray = false;
    if (open == std::string_view::npos || isDigit(s[0]) || isClose(s[0])) return Truth::Invalid;
    afterBlock(s, open, nullptr, &stray);
    if (stray) return Truth::Invalid;
    if (open > 0) return Truth::Unknown;
    std::string_view inside = s.substr(1);
    if (!inside.empty() && inside.back() == ')') inside.remove_suffix(1);
    const std::vector<std::string_view> parts = components(inside);
    if (parts.empty()) return Truth::Unknown;
    if (parts[0][0] == '(' || (parts.size() > 1 && lowered(parts[0]) == "not")) return conditionOf(parts, media);

    std::string text(inside);
    std::replace(text.begin(), text.end(), kGap, ' ');
    if (text.find_first_of("<>=") == std::string::npos) {
        const size_t colon = text.find(':');
        std::string name = lowered(trimmed(std::string_view(text).substr(0, colon)));
        if (name.rfind("min-", 0) == 0 || name.rfind("max-", 0) == 0) name.erase(0, 4);
        const bool length = name == "width" || name == "height" || name == "device-width" || name == "device-height";
        static constexpr const char* kOther[] = {
            "aspect-ratio", "device-aspect-ratio", "orientation", "resolution", "color", "color-index", "color-gamut",
            "monochrome", "hover", "any-hover", "pointer", "any-pointer", "display-mode", "scripting", "update", "grid",
            "scan", "overflow-block", "overflow-inline", "dynamic-range", "video-dynamic-range", "inverted-colors",
            "forced-colors"};
        if (!length && name.rfind("prefers-", 0) != 0 && name.rfind("-webkit-", 0) != 0 &&
            std::none_of(std::begin(kOther), std::end(kOther), [&](const char* k) { return name == k; }))
            return Truth::Unknown;
        if (length && colon != std::string::npos) {
            const std::string_view value = trimmed(std::string_view(text).substr(colon + 1));
            const bool number = !value.empty() && (isDigit(value[0]) || value[0] == '.' || value[0] == '-' || value[0] == '+');
            if (!number && value.find('(') == std::string_view::npos) return Truth::Unknown;
        }
    }
    return htmlayout::css::evaluateMediaQuery("(" + text + ")", media) ? Truth::Yes : Truth::No;
}

// <media-condition>: no media types.
Truth conditionOf(const std::vector<std::string_view>& parts, const MediaContext& media) {
    if (parts.empty()) return Truth::Invalid;
    if (lowered(parts[0]) == "not") {
        if (parts.size() != 2) return Truth::Invalid;
        const Truth t = inParens(parts[1], media);
        return t == Truth::Yes ? Truth::No : t == Truth::No ? Truth::Yes : t;
    }
    Truth all = inParens(parts[0], media);
    if (all == Truth::Invalid || parts.size() % 2 == 0) return Truth::Invalid;
    std::string joint;
    for (size_t i = 1; i + 1 < parts.size(); i += 2) {
        const std::string word = lowered(parts[i]);
        if ((word != "and" && word != "or") || (!joint.empty() && word != joint)) return Truth::Invalid;
        joint = word;
        const Truth t = inParens(parts[i + 1], media);
        if (t == Truth::Invalid) return t;
        const Truth decides = word == "and" ? Truth::No : Truth::Yes;
        if (all == decides || t == decides) all = decides;
        else if (all == Truth::Unknown || t == Truth::Unknown) all = Truth::Unknown;
    }
    return all;
}

// ---- the choice ------------------------------------------------------------

bool isShownType(std::string_view type) {
    type = trimmed(type.substr(0, type.find(';')));
    if (type.empty()) return true;
    const std::string t = lowered(type);
    static constexpr const char* kTypes[] = {
        "image/png", "image/apng", "image/x-png", "image/jpeg", "image/jpg", "image/pjpeg", "image/gif", "image/webp",
        "image/avif", "image/svg+xml", "image/bmp", "image/x-icon", "image/vnd.microsoft.icon", "image/tiff",
        "image/heic", "image/heif"};
    return std::any_of(std::begin(kTypes), std::end(kTypes), [&](const char* k) { return t == k; });
}

// HTML's rules for a dimension; -1 for none, and for percent, which is not a size.
float dimensionOf(const dom::Element* el, const char* name) {
    if (!el->hasAttribute(name)) return -1.0f;
    const std::string& text = el->getAttribute(name);
    const std::string_view s = trimmed(text);
    size_t i = 0;
    while (i < s.size() && isDigit(s[i])) ++i;
    if (i == 0) return -1.0f;
    if (i < s.size() && s[i] == '.')
        for (++i; i < s.size() && isDigit(s[i]);) ++i;
    if (i < s.size() && s[i] == '%') return -1.0f;
    return static_cast<float>(std::strtod(std::string(s.substr(0, i)).c_str(), nullptr));
}

void choose(std::vector<ImageCandidate> all, const dom::Element* sizesOf, double autoWidth, const MediaContext& media,
            ImageSelection& out) {
    if (all.empty()) return;
    if (std::any_of(all.begin(), all.end(), [](const ImageCandidate& c) { return c.width > 0; })) {
        const double size = evaluateSizes(sizesOf->getAttribute("sizes"), media, autoWidth);
        for (ImageCandidate& c : all)
            if (c.width > 0) c.density = size > 0 ? c.width / size : std::numeric_limits<double>::infinity();
    }
    // The least that fills the screen's pixels, or the most there is; the
    // first of equals.
    const double wanted = media.resolution > 0 ? media.resolution : 1.0;
    const ImageCandidate* best = nullptr;
    for (const ImageCandidate& c : all) {
        const bool enough = c.density >= wanted;
        const bool had = best && best->density >= wanted;
        if (!best || (enough && !had) || (enough && c.density < best->density) || (!enough && !had && c.density > best->density))
            best = &c;
    }
    out.url = best->url;
    out.density = best->density;
}

}  // namespace

std::vector<ImageCandidate> parseSrcset(std::string_view s) {
    std::vector<ImageCandidate> out;
    size_t i = 0;
    for (;;) {
        while (i < s.size() && (isSpace(s[i]) || s[i] == ',')) ++i;
        if (i >= s.size()) return out;
        const size_t from = i;
        while (i < s.size() && !isSpace(s[i])) ++i;
        ImageCandidate c;
        c.url = std::string(s.substr(from, i - from));
        std::vector<std::string> descriptors;
        if (c.url.back() == ',') {
            while (!c.url.empty() && c.url.back() == ',') c.url.pop_back();
        } else {
            std::string word;
            bool inParens = false;
            for (; i < s.size(); ++i) {
                const char ch = s[i];
                if (inParens) {
                    word += ch;
                    if (ch == ')') inParens = false;
                } else if (isSpace(ch)) {
                    if (!word.empty()) descriptors.push_back(std::move(word));
                    word.clear();
                } else if (ch == ',') {
                    ++i;
                    break;
                } else {
                    word += ch;
                    if (ch == '(') inParens = true;
                }
            }
            if (!word.empty()) descriptors.push_back(std::move(word));
        }
        if (applyDescriptors(descriptors, c)) out.push_back(std::move(c));
    }
}

double evaluateSizes(std::string_view sizes, const MediaContext& media, double autoWidth) {
    const std::string text = withoutComments(sizes);
    bool first = true;
    for (const std::string_view entry : splitAtCommas(text)) {
        std::vector<std::string_view> parts = components(entry);
        const bool wasFirst = first;
        first = false;
        if (parts.empty()) continue;
        if (wasFirst && autoWidth >= 0 && parts.size() == 1 && lowered(parts[0]) == "auto") return autoWidth;
        const double length = lengthOf(parts.back(), media);
        if (length < 0) continue;
        parts.pop_back();
        if (parts.empty() || conditionOf(parts, media) == Truth::Yes) return length;
    }
    return media.viewportWidth;   // 100vw
}

bool isLazyImage(const dom::Element* img) {
    return img && lowered(img->getAttribute("loading")) == "lazy" && !dom::isImageButton(img);
}

ImageSelection selectImage(const dom::Element* img) {
    ImageSelection out;
    if (!img) return out;
    const dom::Node* parent = img->parentNode();
    const bool inPicture = named(parent, "PICTURE", "picture");
    const std::string& src = img->getAttribute("src");
    const std::string& srcset = img->getAttribute("srcset");
    if ((!inPicture && srcset.empty()) || dom::isImageButton(img)) {
        out.url = src;
        return out;
    }

    static const MediaContext kNone;
    const dom::Document* doc = img->document();
    const MediaContext& media = doc ? doc->mediaContext() : kNone;
    double autoWidth = -1;
    if (isLazyImage(img) && lowered(trimmed(img->getAttribute("sizes"))).rfind("auto", 0) == 0) {
        // (Before it is laid out: as the size it would have without one.)
        const float w = img->layoutBox().contentRect.width;
        autoWidth = w > 0 ? w : 300.0;
    }

    out.fromSet = true;
    if (inPicture) {
        for (const dom::Node* n : parent->childNodes()) {
            if (n == img) break;
            if (!named(n, "SOURCE", "source")) continue;
            const auto* source = static_cast<const dom::Element*>(n);
            if (!source->hasAttribute("srcset")) continue;
            std::vector<ImageCandidate> all = parseSrcset(source->getAttribute("srcset"));
            if (all.empty()) continue;
            const std::string& query = source->getAttribute("media");
            if (!trimmed(query).empty() && !htmlayout::css::evaluateMediaQuery(query, media)) continue;
            if (!isShownType(source->getAttribute("type"))) continue;
            choose(std::move(all), source, autoWidth, media, out);
            out.width = dimensionOf(source, "width");
            out.height = dimensionOf(source, "height");
            out.sized = source->hasAttribute("width") || source->hasAttribute("height");
            return out;
        }
    }
    std::vector<ImageCandidate> all = parseSrcset(srcset);
    if (!src.empty() && std::none_of(all.begin(), all.end(), [](const ImageCandidate& c) { return c.width > 0 || c.density == 1.0; }))
        all.push_back({src, 1.0, 0});
    choose(std::move(all), img, autoWidth, media, out);
    return out;
}

}  // namespace bro::layout
