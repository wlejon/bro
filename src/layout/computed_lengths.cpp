#include "layout/computed_lengths.h"

#include "css/math_functions.h"
#include "dom/element_geometry.h"
#include "layout/formatting_context.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace bro::layout {
namespace {

using htmlayout::css::ComputedStyle;
using htmlayout::layout::resolveLength;

bool isAlpha(char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; }
bool isDigit(char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }

const std::string& styleOf(const ComputedStyle& style, const char* prop) {
    static const std::string none;
    const auto it = style.find(prop);
    return it != style.end() ? it->second : none;
}

std::string px(float v) {
    if (v == 0.0f) v = 0.0f;   // no "-0px"
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.6gpx", v);
    return buf;
}

bool isMath(const std::string& value) {
    const size_t open = value.find('(');
    return open != std::string::npos && value.back() == ')' &&
           htmlayout::css::isMathFunctionName(std::string_view(value).substr(0, open));
}

bool boxless(const std::string& display) { return display == "none" || display == "contents"; }

// The nearest ancestor that is not an inline box: a relative box's containing
// block. A pseudo-element's parent is its element.
const dom::Element* blockAround(const dom::Element* el, const char* pseudo) {
    for (const dom::Element* p = pseudo ? el : el->layoutParent(); p; p = p->layoutParent()) {
        const std::string& display = styleOf(p->computedStyle(), "display");
        if (display != "inline" && display != "contents") return p;
    }
    return nullptr;
}

}  // namespace

std::string absoluteLengths(const std::string& value, float fontSize) {
    std::string out;
    size_t i = 0;
    while (i < value.size()) {
        const char c = value[i];
        const char next = i + 1 < value.size() ? value[i + 1] : '\0';
        if (c == '"' || c == '\'') {
            size_t end = value.find(c, i + 1);
            end = end == std::string::npos ? value.size() : end + 1;
            out.append(value, i, end - i);
            i = end;
            continue;
        }
        if (isAlpha(c) || c == '_' || (c == '-' && (isAlpha(next) || next == '-'))) {
            size_t end = i + 1;
            while (end < value.size() &&
                   (isAlpha(value[end]) || isDigit(value[end]) || value[end] == '-' || value[end] == '_'))
                ++end;
            out.append(value, i, end - i);
            i = end;
            continue;
        }
        const char afterSign = c == '-' || c == '+' ? next : c;
        if (!isDigit(afterSign) && !(afterSign == '.' && value.find_first_of("0123456789", i) <= i + 2)) {
            out += c;
            ++i;
            continue;
        }
        char* stop = nullptr;
        std::strtod(value.c_str() + i, &stop);
        const size_t unitAt = std::max(static_cast<size_t>(stop - value.c_str()), i + 1);
        size_t end = unitAt;
        while (end < value.size() && isAlpha(value[end])) ++end;
        const std::string_view unit = std::string_view(value).substr(unitAt, end - unitAt);
        const bool kept = unit.empty() || unit == "px" || unit == "fr" || unit == "deg" || unit == "rad" ||
                          unit == "grad" || unit == "turn" || unit == "s" || unit == "ms";
        if (kept) out.append(value, i, end - i);
        else out += px(resolveLength(value.substr(i, end - i), 0.0f, fontSize));
        i = end;
    }
    if (!out.empty() && isMath(out) && out.find('%') == std::string::npos) return px(resolveLength(out, 0.0f, fontSize));
    return out;
}

bool generatesBox(const dom::Element* el, const char* pseudo) {
    const bool ownBox = pseudo && dom::Element::partOf(pseudo) == 0;
    if (ownBox && (!el->hasPseudo(pseudo) || boxless(styleOf(el->pseudoStyle(pseudo), "display")))) return false;
    if (!ownBox && boxless(styleOf(el->computedStyle(), "display"))) return false;
    for (const dom::Element* p = el; p; p = p->layoutParent())
        if (styleOf(p->computedStyle(), "display") == "none") return false;
    return true;
}

std::string computedInset(const dom::Element* el, std::string_view side, const std::string& value,
                          const ComputedStyle& style, const htmlayout::layout::LayoutBox& box, const char* pseudo,
                          float fontSize) {
    const std::string& position = styleOf(style, "position");
    const bool horizontal = side == "left" || side == "right";
    const bool isAuto = value.empty() || value == "auto";
    if (position.empty() || position == "static" || !generatesBox(el, pseudo))
        return isAuto ? "auto" : absoluteLengths(value, fontSize);

    if (position == "absolute" || position == "fixed") {
        if (box.placed.width < 0.0f) return isAuto ? "auto" : absoluteLengths(value, fontSize);
        const float size = horizontal ? box.placed.width : box.placed.height;
        // What an anchor gives is where the box was put.
        if (!isAuto && value.find("anchor") == std::string::npos) return px(resolveLength(value, size, fontSize));
        const float start = horizontal ? box.placed.x : box.placed.y;
        if (side == "left" || side == "top") return px(start);
        const auto margin = box.marginBox();
        return px(size - start - (horizontal ? margin.width : margin.height));
    }

    if (position == "sticky") {
        if (isAuto) return "auto";
        return px(resolveLength(value, dom::stickyScrollportSize(el, horizontal), fontSize));
    }

    const dom::Element* block = blockAround(el, pseudo);
    float size = 0.0f;
    if (block) {
        const auto& r = block->layoutBox().contentRect;
        size = horizontal ? r.width : r.height;
    }
    if (!isAuto) return px(resolveLength(value, size, fontSize));
    // An auto side goes the other way from the side across.
    const char* across = side == "left" ? "right" : side == "right" ? "left" : side == "top" ? "bottom" : "top";
    const std::string& other = styleOf(style, across);
    if (other.empty() || other == "auto") return "0px";
    return px(-resolveLength(other, size, fontSize));
}

std::string computedAutoMinimum(const dom::Element* el, const ComputedStyle& style, const char* pseudo) {
    if (!generatesBox(el, pseudo)) return "0px";
    const std::string& ratio = styleOf(style, "aspect-ratio");
    if (!ratio.empty() && ratio != "auto") return "auto";
    const dom::Element* p = pseudo ? el : el->layoutParent();
    while (p && styleOf(p->computedStyle(), "display") == "contents") p = p->layoutParent();
    if (!p) return "0px";
    const std::string& display = styleOf(p->computedStyle(), "display");
    const bool item = display == "flex" || display == "inline-flex" || display == "grid" || display == "inline-grid";
    return item ? "auto" : "0px";
}

std::string physicalLonghand(std::string_view prop, const ComputedStyle& style) {
    static constexpr std::pair<std::string_view, std::string_view> kSizes[] = {
        {"inline-size", "width"},          {"block-size", "height"},
        {"min-inline-size", "min-width"},  {"min-block-size", "min-height"},
        {"max-inline-size", "max-width"},  {"max-block-size", "max-height"},
    };
    for (const auto& [logical, physical] : kSizes)
        if (prop == logical) return std::string(physical);

    if (!prop.starts_with("margin-") && !prop.starts_with("padding-") && !prop.starts_with("border-") &&
        !prop.starts_with("inset-"))
        return {};
    // The computed style is laid out horizontally: only `direction` turns a side.
    const bool rtl = styleOf(style, "direction") == "rtl";
    const std::pair<std::string_view, std::string_view> sides[] = {
        {"block-start", "top"},
        {"block-end", "bottom"},
        {"inline-start", rtl ? "right" : "left"},
        {"inline-end", rtl ? "left" : "right"},
    };
    for (const auto& [logical, physical] : sides) {
        const size_t at = prop.find(logical);
        if (at == std::string_view::npos) continue;
        const std::string_view before = prop.substr(0, at), after = prop.substr(at + logical.size());
        // border-inline-start is a shorthand.
        if (before == "border-" && after.empty()) return {};
        std::string out = before == "inset-" ? std::string() : std::string(before);
        out += physical;
        out += after;
        return out;
    }
    return {};
}

}  // namespace bro::layout
