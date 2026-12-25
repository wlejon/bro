#include "pdf/write/leaders.h"

#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/paged_content.h"
#include "render/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace bro::pdf::write {

namespace {

std::string valueOf(const htmlayout::css::ComputedStyle& s, const char* name) {
    const auto it = s.find(name);
    return it == s.end() ? std::string() : it->second;
}

float pxOf(const htmlayout::css::ComputedStyle& s, const char* name, float otherwise) {
    const std::string v = valueOf(s, name);
    char* end = nullptr;
    const float px = std::strtof(v.c_str(), &end);
    return end != v.c_str() ? px : otherwise;
}

// The width one more of `text` adds, spacing with it.
float widthOf(const std::string& text, const htmlayout::css::ComputedStyle& s, render::Renderer& shaper) {
    std::string family = valueOf(s, "font-family");
    if (family.empty()) family = "sans-serif";
    render::FontRef font;
    font.family = family;
    font.size = pxOf(s, "font-size", 16);
    const std::string weight = valueOf(s, "font-weight"), slant = valueOf(s, "font-style");
    font.weight = weight == "bold" ? 700 : weight.empty() || weight == "normal" ? 400 : std::atoi(weight.c_str());
    font.italic = slant == "italic" || slant == "oblique";
    std::string ten, twenty;
    for (int i = 0; i < 10; ++i) ten += text;
    twenty = ten + ten;
    const float width = (shaper.measureText(twenty, font).width - shaper.measureText(ten, font).width) / 10;
    size_t letters = 0;
    for (const char c : text) letters += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    return width + pxOf(s, "letter-spacing", 0) * float(letters);
}

// Where the line at `y` in `el` ends: on the left, where it is read from the right.
std::optional<float> lineEnd(const dom::Element* el, float y, bool rtl) {
    for (const dom::Element* a = el; a; a = a->layoutParent()) {
        const std::string display = valueOf(a->computedStyle(), "display");
        if (display.find("flex") != std::string::npos || display.find("grid") != std::string::npos) {
            const dom::AbsoluteRect box = dom::absoluteContentBox(a);
            return rtl ? box.x : box.x + box.width;
        }
        const auto& lines = a->layoutBox().lineBoxes;
        if (lines.empty()) continue;
        const dom::AbsolutePoint at = dom::absoluteContentOrigin(a);
        for (const auto& l : lines)
            if (y >= at.y + l.top - 0.5f && y <= at.y + l.top + l.height + 0.5f) return at.x + l.left + (rtl ? 0.0f : l.width);
    }
    return std::nullopt;
}

} // namespace

bool fillLeaders(dom::PagedContent& paged, render::Renderer& shaper) {
    bool changed = false;
    for (auto& [where, leader] : paged.leaders) {
        const auto& [el, which] = where;
        if (leader.text.empty() || !el->hasPseudo(which)) continue;
        const auto& box = el->pseudoBox(which);
        if (box.textRuns.empty()) continue;
        const auto& run = box.textRuns.back();
        const dom::AbsolutePoint at = dom::absoluteContentOrigin(el);
        const float one = widthOf(leader.text, el->pseudoStyle(which), shaper);
        const bool rtl = valueOf(el->computedStyle(), "direction") == "rtl";
        const auto end = lineEnd(el, at.y + box.contentRect.y + run.y + run.height / 2, rtl);
        if (!end || !(one > 0.01f)) continue;
        // How far its last line reaches: dots and digits can be runs of their own.
        float reach = rtl ? run.x : run.x + run.width;
        for (const auto& r : box.textRuns)
            if (std::abs(r.y - run.y) < 0.5f * run.height) reach = rtl ? std::min(reach, r.x) : std::max(reach, r.x + r.width);
        reach += at.x + box.contentRect.x;
        const float room = (rtl ? reach - *end : *end - reach) + leader.indent + float(leader.count) * one - 0.1f;
        const int count = std::clamp(int(std::floor(room / one)), 0, 4000);
        const float indent = std::max(0.0f, room - float(count) * one);
        if (count == leader.count && std::abs(indent - leader.indent) < 0.25f) continue;
        leader.count = count;
        leader.indent = indent;
        changed = true;
    }
    return changed;
}

} // namespace bro::pdf::write
