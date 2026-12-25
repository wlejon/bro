#include "bronze_host/host_canvas2d_font.h"

#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_runtime.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "layout/computed_style.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string_view>

namespace bro::bronze_host {

namespace {

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// The size of a font shorthand: its number, its unit in lower case, and what
// it takes up in the string, the line height after it included.
struct FontSize {
    size_t begin = 0, end = 0;
    float number = 0.0f;
    std::string unit;
};

std::optional<FontSize> sizeIn(const std::string& font) {
    for (size_t at = 0; at < font.size();) {
        if (isSpace(font[at])) { ++at; continue; }
        size_t end = at;
        while (end < font.size() && !isSpace(font[end]) && font[end] != '/') {
            if (font[end] == '(' || font[end] == '"' || font[end] == '\'') return std::nullopt;   // calc(), or the family already
            ++end;
        }
        const std::string word = font.substr(at, end - at);
        char* rest = nullptr;
        const char first = word.empty() ? '\0' : word.front();
        const bool numeric = (first >= '0' && first <= '9') || first == '.' || first == '+';
        const float number = numeric ? std::strtof(word.c_str(), &rest) : 0.0f;
        std::string unit = numeric ? std::string(rest) : std::string();
        // (A number alone is a weight, and one in degrees `oblique`'s.)
        if (unit.empty() || unit == "deg") {
            at = end + (end < font.size() && font[end] == '/' ? 1 : 0);
            continue;
        }
        std::transform(unit.begin(), unit.end(), unit.begin(),
                       [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; });
        size_t after = end;
        while (after < font.size() && isSpace(font[after])) ++after;
        if (after < font.size() && font[after] == '/') {
            ++after;
            while (after < font.size() && isSpace(font[after])) ++after;
            while (after < font.size() && !isSpace(font[after])) ++after;
            end = after;
        }
        return FontSize{at, end, number, std::move(unit)};
    }
    return std::nullopt;
}

// What one of `unit` is in px; 0 for an absolute unit, or none.
float pxOf(std::string_view unit, const CanvasLengths& of) {
    // The font's own proportions are taken as halves of its size, as in the
    // rest of what a canvas parses.
    const struct { std::string_view name; float px; } units[] = {
        {"em", of.fontSize},          {"%", of.fontSize / 100.0f},      {"ex", of.fontSize * 0.5f},
        {"ch", of.fontSize * 0.5f},   {"cap", of.fontSize * 0.7f},      {"ic", of.fontSize},
        {"lh", of.lineHeight},        {"rem", of.rootFontSize},         {"rex", of.rootFontSize * 0.5f},
        {"rch", of.rootFontSize * 0.5f}, {"rcap", of.rootFontSize * 0.7f}, {"ric", of.rootFontSize},
        {"rlh", of.rootLineHeight},   {"vw", of.viewportW / 100.0f},    {"vh", of.viewportH / 100.0f},
        {"vi", of.viewportW / 100.0f}, {"vb", of.viewportH / 100.0f},
        {"vmin", std::min(of.viewportW, of.viewportH) / 100.0f},
        {"vmax", std::max(of.viewportW, of.viewportH) / 100.0f}};
    // The small, large and dynamic viewports are the one there is.
    if (unit.size() > 2 && (unit[0] == 's' || unit[0] == 'l' || unit[0] == 'd') && unit[1] == 'v') unit.remove_prefix(1);
    for (const auto& u : units)
        if (u.name == unit) return u.px;
    return 0.0f;
}

bool isRelative(std::string_view unit) {
    CanvasLengths any;
    any.viewportW = any.viewportH = 100.0f;
    return pxOf(unit, any) != 0.0f;
}

float pxProperty(dom::Element* el, const char* name, engine::Engine& eng, float usual) {
    const std::string value = layout::computedProperty(el, name, eng.textMetrics());
    const float px = std::strtof(value.c_str(), nullptr);   // ("normal" is 0)
    return px > 0.0f && std::isfinite(px) ? px : usual;
}

}  // namespace

CanvasLengths canvasLengthsOf(dom::Element* el) {
    CanvasLengths out;
    if (!el) return out;
    engine::Engine* eng = hostEngine();
    el = liveCanvasElementFor(el);
    dom::Document* doc = el ? el->document() : nullptr;
    if (!eng || !doc) return out;
    out.viewportW = static_cast<float>(eng->contentWidth());
    out.viewportH = static_cast<float>(eng->contentHeight());
    if (auto* wh = eng->windowHosts().forDocument(doc)) {
        out.viewportW = static_cast<float>(wh->boxW);
        out.viewportH = static_cast<float>(wh->boxH);
    } else if (auto* ifr = eng->iframes().forDocument(doc)) {
        out.viewportW = static_cast<float>(ifr->boxW);
        out.viewportH = static_cast<float>(ifr->boxH);
    }
    constexpr float kNormal = 1.2f;   // line-height: normal
    if (dom::Element* root = doc->documentElement()) {
        out.rootFontSize = pxProperty(root, "font-size", *eng, out.rootFontSize);
        out.rootLineHeight = pxProperty(root, "line-height", *eng, out.rootFontSize * kNormal);
    }
    out.fontSize = pxProperty(el, "font-size", *eng, out.fontSize);
    out.lineHeight = pxProperty(el, "line-height", *eng, out.fontSize * kNormal);
    return out;
}

std::string canvasFontInPx(const std::string& font, dom::Element* el) {
    const std::optional<FontSize> size = sizeIn(font);
    if (!size || !isRelative(size->unit)) return font;
    if (engine::Engine* eng = el ? hostEngine() : nullptr)
        if (dom::Element* live = liveCanvasElementFor(el); live && live->document()) eng->flushLayoutForRead(live->document());
    const float px = size->number * pxOf(size->unit, canvasLengthsOf(el));
    if (!std::isfinite(px)) return font;
    char text[64];
    const auto written = std::to_chars(text, text + sizeof text, px, std::chars_format::fixed);
    if (written.ec != std::errc()) return font;
    return font.substr(0, size->begin) + std::string(text, written.ptr) + "px" + font.substr(size->end);
}

}  // namespace bro::bronze_host
