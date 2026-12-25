// Resolved values of SVG's properties: strokes and geometry in px, opacities as
// numbers from 0 to 1, paint-order at its shortest, and the geometry and
// transforms that attributes give.

#include "layout/computed_lengths.h"

#include "dom/element.h"
#include "layout/formatting_context.h"
#include "layout/svg_common.h"

#include <css/math_functions.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace bro::layout {
namespace {

bool isOneOf(std::string_view s, std::initializer_list<std::string_view> names) {
    return std::find(names.begin(), names.end(), s) != names.end();
}

// The words of a value, parted by spaces and commas outside parentheses.
std::vector<std::string> wordsOf(const std::string& value) {
    std::vector<std::string> out(1);
    int depth = 0;
    for (const char c : value) {
        if (depth == 0 && (c == ' ' || c == ',')) {
            if (!out.back().empty()) out.emplace_back();
            continue;
        }
        depth += c == '(' ? 1 : c == ')' ? -1 : 0;
        out.back() += c;
    }
    if (out.back().empty()) out.pop_back();
    return out;
}

// A length or percentage, or a number, which is of px.
std::string lengthText(const std::string& word, float fontSize, bool negative) {
    char* end = nullptr;
    std::strtod(word.c_str(), &end);
    if (end != word.c_str() && *end == '\0') {
        const double v = std::strtod(word.c_str(), nullptr);
        return htmlayout::css::cssNumber(negative ? v : std::max(0.0, v)) + "px";
    }
    const std::string out = absoluteLengths(word, fontSize);
    return !negative && out.starts_with('-') && out.ends_with("px") ? "0px" : out;
}

std::string orderText(const std::string& value) {
    std::vector<std::string> order = wordsOf(value);
    for (const char* part : {"fill", "stroke", "markers"})
        if (std::find(order.begin(), order.end(), part) == order.end()) order.emplace_back(part);
    // The second is said only where it is not the one that comes next anyway.
    const std::string next = order[0] == "fill" ? "stroke" : "fill";
    return order[1] == next ? order[0] : order[0] + " " + order[1];
}

// The attribute that gives this element the geometry property, empty for none.
std::string geometryAttribute(const dom::Element* el, const std::string& prop) {
    const std::string tag = svgcommon::lower(el->tagName());
    const bool has = tag == "circle"    ? isOneOf(prop, {"cx", "cy", "r"})
                     : tag == "ellipse" ? isOneOf(prop, {"cx", "cy", "rx", "ry"})
                     : tag == "rect"    ? isOneOf(prop, {"x", "y", "rx", "ry"})
                                        : isOneOf(tag, {"image", "foreignobject", "use", "svg"}) && isOneOf(prop, {"x", "y"});
    if (!has) return {};
    const std::string& given = svgcommon::attrOf(el, prop.c_str());
    char* end = nullptr;
    const double v = std::strtod(given.c_str(), &end);
    if (end == given.c_str() || (v < 0 && isOneOf(prop, {"r", "rx", "ry"}))) return {};
    return given.substr(0, given.find_last_not_of(" \t\r\n") + 1);
}

std::string attributeTransform(const dom::Element* el) {
    const std::string tag = svgcommon::lower(el->tagName());
    const char* name = tag == "pattern" ? "patternTransform"
                       : isOneOf(tag, {"lineargradient", "radialgradient"}) ? "gradientTransform" : "transform";
    const std::string& given = svgcommon::attrOf(el, name);
    if (given.empty()) return {};
    const gfx::Matrix m = svgcommon::parseTransformList(given);
    std::string out = "matrix(";
    for (const float v : {m.a, m.b, m.c, m.d, m.e, m.f}) {
        char text[32];
        std::snprintf(text, sizeof text, "%g", std::fabs(v) < 1e-6f ? 0.0 : static_cast<double>(v));
        out += (out.ends_with('(') ? "" : ", ") + std::string(text);
    }
    return out + ")";
}

}  // namespace

bool computedSvgValue(const dom::Element* el, const std::string& prop, const std::string& value,
                      const htmlayout::css::ComputedStyle& style, const char* pseudo, std::string& out) {
    if (isOneOf(prop, {"fill-opacity", "stroke-opacity", "stop-opacity", "flood-opacity"})) {
        char* end = nullptr;
        double v = std::strtod(value.c_str(), &end);
        if (end == value.c_str()) return false;
        if (*end == '%') v /= 100;
        out = htmlayout::css::cssNumber(std::clamp(v, 0.0, 1.0));
        return true;
    }
    if (prop == "paint-order") {
        if (value.empty() || value == "normal") return false;
        out = orderText(value);
        return true;
    }
    const bool svg = !pseudo && el->ns() == dom::Element::Namespace::SVG;
    if (prop == "transform") {
        if (!svg || style.find(prop) != style.end()) return false;
        out = attributeTransform(el);
        return !out.empty();
    }
    const bool geometry = isOneOf(prop, {"cx", "cy", "r", "rx", "ry", "x", "y"});
    if (!geometry && !isOneOf(prop, {"stroke-width", "stroke-dashoffset", "stroke-dasharray"})) return false;

    const auto size = style.find("font-size");
    float fontSize = htmlayout::layout::resolveLength(size != style.end() ? size->second : "16px", 16.0f, 16.0f);
    if (!(fontSize > 0)) fontSize = 16.0f;
    if (prop == "stroke-dasharray") {
        if (value.empty() || value == "none") return false;
        out.clear();
        for (const std::string& word : wordsOf(value)) out += (out.empty() ? "" : ", ") + lengthText(word, fontSize, false);
        return true;
    }
    std::string given = geometry && svg && style.find(prop) == style.end() ? geometryAttribute(el, prop) : std::string();
    if (given.empty()) given = value;
    if (given.empty() || given == "auto") return false;
    out = lengthText(given, fontSize, prop != "stroke-width" && prop != "r" && prop != "rx" && prop != "ry");
    return true;
}

}  // namespace bro::layout
