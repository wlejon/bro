// The used colour scheme's say in a computed style: light-dark() and the system
// colours become the colours they are in it.

#include "dom/document.h"
#include "css/color.h"

#include <cctype>
#include <string>
#include <string_view>

namespace bro::dom {

namespace {

// light-dark(<light>, <dark>) resolves at computed-value time to one of its
// two arguments, picked by the element's used colour scheme. The cascade
// hands values over as text, and every consumer (paint, getComputedStyle,
// transitions, inheritance) reads that text, so the pick happens here, on the
// text: each light-dark(...) is replaced by the chosen argument verbatim.
// Replacing it with the argument's text rather than a resolved rgb() keeps
// `currentcolor` inside a branch meaning what it means where it is used.
// Nested calls (a light-dark() inside a branch or inside color-mix()) are
// resolved by repeating until none remain.
void resolveLightDark(std::string& value, bool dark) {
    static constexpr std::string_view kFn = "light-dark(";
    for (int guard = 0; guard < 64; ++guard) {
        // Case-insensitive search for the function name.
        size_t at = std::string::npos;
        for (size_t i = 0; i + kFn.size() <= value.size(); ++i) {
            bool match = true;
            for (size_t k = 0; k < kFn.size(); ++k) {
                if (std::tolower(static_cast<unsigned char>(value[i + k])) != kFn[k]) {
                    match = false;
                    break;
                }
            }
            // Not the tail of a longer identifier (`my-light-dark(`).
            if (match && i > 0) {
                const unsigned char p = static_cast<unsigned char>(value[i - 1]);
                if (std::isalnum(p) || p == '-' || p == '_') match = false;
            }
            if (match) { at = i; break; }
        }
        if (at == std::string::npos) break;

        // Split the arguments at the top-level comma, find the closing paren.
        const size_t open = at + kFn.size();
        int depth = 0;
        size_t comma = std::string::npos, close = std::string::npos;
        for (size_t i = open; i < value.size(); ++i) {
            const char c = value[i];
            if (c == '(') ++depth;
            else if (c == ')') {
                if (depth == 0) { close = i; break; }
                --depth;
            } else if (c == ',' && depth == 0 && comma == std::string::npos) {
                comma = i;
            }
        }
        if (close == std::string::npos || comma == std::string::npos) break;  // malformed: leave it

        auto trim = [](std::string_view s) {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
            return std::string(s);
        };
        const std::string_view whole(value);
        const std::string pick = dark ? trim(whole.substr(comma + 1, close - comma - 1))
                                      : trim(whole.substr(open, comma - open));
        value.replace(at, close + 1 - at, pick);
    }
}

// The CSS Color 4 §6.2 system colours and their deprecated §6.2.1 aliases,
// lowercase. htmlayout's parser holds their light and dark values; this list
// only says which identifiers to hand it.
bool isSystemColorName(std::string_view lower) {
    static constexpr std::string_view kNames[] = {
        "accentcolor", "accentcolortext", "activetext", "buttonborder", "buttonface",
        "buttontext", "canvas", "canvastext", "field", "fieldtext", "graytext",
        "highlight", "highlighttext", "linktext", "mark", "marktext", "selecteditem",
        "selecteditemtext", "visitedtext",
        "activeborder", "activecaption", "appworkspace", "background", "buttonhighlight",
        "buttonshadow", "captiontext", "inactiveborder", "inactivecaption",
        "inactivecaptiontext", "infobackground", "infotext", "menu", "menutext",
        "scrollbar", "threeddarkshadow", "threedface", "threedhighlight",
        "threedlightshadow", "threedshadow", "window", "windowframe", "windowtext",
    };
    for (std::string_view n : kNames)
        if (n == lower) return true;
    return false;
}

// Properties whose values may hold a <color>. Only these are scanned for
// system colours, since the same words are ordinary identifiers elsewhere
// (`animation-name: highlight`, `transition-property: background`).
bool isColorBearingProperty(std::string_view prop) {
    if (prop == "color-scheme") return false;
    if (prop.find("color") != std::string_view::npos) return true;
    static constexpr std::string_view kProps[] = {
        "background", "background-image", "border", "border-top", "border-right",
        "border-bottom", "border-left", "outline", "box-shadow", "text-shadow",
        "fill", "stroke", "text-decoration", "column-rule", "filter",
    };
    for (std::string_view p : kProps)
        if (p == prop) return true;
    return false;
}

// Replace every system colour keyword in `value` with the rgb() it has in
// the used colour scheme, the way light-dark() is replaced by its branch, so
// paint, getComputedStyle, transitions and inheritance see the scheme's
// colour. Quoted strings and url() bodies are skipped, as are identifiers
// that name a function or are part of a longer one (`--canvas`).
void resolveSystemColors(std::string& value, htmlayout::css::ColorScheme scheme) {
    auto identChar = [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_'; };
    size_t i = 0;
    while (i < value.size()) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        if (c == '"' || c == '\'') {
            size_t j = value.find(static_cast<char>(c), i + 1);
            i = j == std::string::npos ? value.size() : j + 1;
            continue;
        }
        if (!identChar(c)) { ++i; continue; }
        size_t j = i;
        while (j < value.size() && identChar(static_cast<unsigned char>(value[j]))) ++j;
        // Lowercased into a stack buffer: the longest system colour name is
        // 19 characters, and most identifiers here are much shorter.
        char buf[24];
        const size_t len = j - i;
        const bool fits = len < sizeof(buf);
        if (fits) {
            for (size_t k = 0; k < len; ++k)
                buf[k] = static_cast<char>(std::tolower(static_cast<unsigned char>(value[i + k])));
        }
        const std::string_view lower = fits ? std::string_view(buf, len) : std::string_view();
        if (j < value.size() && value[j] == '(') {
            if (lower == "url") {  // an unquoted url() body is not colour text
                size_t close = value.find(')', j);
                i = close == std::string::npos ? value.size() : close + 1;
            } else {
                i = j + 1;
            }
            continue;
        }
        if (!fits || !isSystemColorName(lower)) { i = j; continue; }
        htmlayout::css::ColorContext ctx;
        ctx.scheme = scheme;
        htmlayout::css::Color col;
        if (!htmlayout::css::tryParseColor(std::string(lower), col, ctx)) { i = j; continue; }
        std::string rgb = "rgb(" + std::to_string(col.r) + ", " + std::to_string(col.g) + ", " +
                          std::to_string(col.b) + ")";
        value.replace(i, j - i, rgb);
        i += rgb.size();
    }
}

void resolveLightDarkValues(htmlayout::css::ComputedStyle& computed,
                            const htmlayout::css::MediaContext* media) {
    // Cheap reject: most styles name no light-dark() at all. Every spelling
    // of the name has a '-' followed by d/D, then "ark(" in some case.
    auto mentions = [](const std::string& v) {
        for (size_t i = v.find('-'); i != std::string::npos; i = v.find('-', i + 1)) {
            if (i + 6 <= v.size() && (v[i + 1] | 0x20) == 'd' && (v[i + 2] | 0x20) == 'a' &&
                (v[i + 3] | 0x20) == 'r' && (v[i + 4] | 0x20) == 'k' && v[i + 5] == '(')
                return true;
        }
        return false;
    };
    // The used scheme, worked out on first need: most styles need it for
    // neither.
    bool haveScheme = false;
    auto scheme = htmlayout::css::ColorScheme::Light;
    auto usedScheme = [&]() {
        if (!haveScheme) {
            haveScheme = true;
            const auto preferred = (media && media->colorScheme == "dark")
                                       ? htmlayout::css::ColorScheme::Dark
                                       : htmlayout::css::ColorScheme::Light;
            auto csIt = computed.find("color-scheme");
            const std::string_view csValue = csIt != computed.end()
                                                 ? std::string_view(csIt->second)
                                                 : std::string_view("normal");
            scheme = htmlayout::css::usedColorScheme(csValue, preferred);
        }
        return scheme;
    };
    for (auto& [prop, val] : computed) {
        // A custom property is a token stream until var() substitutes it into
        // a real property, which is where its colours are resolved.
        if (prop.size() > 1 && prop[0] == '-' && prop[1] == '-') continue;
        if (mentions(val))
            resolveLightDark(val, usedScheme() == htmlayout::css::ColorScheme::Dark);
        // System colours (Canvas, CanvasText, ...) take the same scheme.
        if (isColorBearingProperty(prop)) {
            bool any = false;
            for (unsigned char c : val)
                if (std::isalpha(c)) { any = true; break; }
            if (any) resolveSystemColors(val, usedScheme());
        }
    }
}

}  // namespace

void Document::resolveColorSchemeValues(htmlayout::css::ComputedStyle& style) const {
    resolveLightDarkValues(style, hasMediaContext_ ? &mediaContext_ : nullptr);
}

}  // namespace bro::dom
