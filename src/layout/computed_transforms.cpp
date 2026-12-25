// Resolved values of the transform properties: transform as the matrix it
// comes to, transform-origin and perspective-origin as places in the box, and
// translate, rotate, scale and perspective with their lengths in px.

#include "layout/computed_style.h"

#include "dom/element.h"
#include "dom/length_sum.h"
#include "dom/motion_path.h"
#include "layout/formatting_context.h"
#include "layout/svg_common.h"

#include <css/math_functions.h>
#include <css/properties.h>
#include <css/transform.h>
#include <css/value_functions.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace bro::layout {
namespace {

struct Reference {
    float w = 0, h = 0;
    bool exists = true;       // there is a box
    bool transforms = true;   // and transforms apply to it
    bool svg = false;         // an element inside an <svg>
};

std::string styled(const htmlayout::css::ComputedStyle& style, const char* prop) {
    const auto it = style.find(prop);
    return it != style.end() ? it->second : std::string();
}

bool isReplaced(const std::string& tag) {
    for (const char* t : {"img", "video", "canvas", "svg", "input", "embed", "object", "iframe", "select", "textarea", "button"})
        if (tag == t) return true;
    return false;
}

Reference referenceOf(const dom::Element* el, const htmlayout::css::ComputedStyle& style,
                      const htmlayout::layout::LayoutBox& box, const char* pseudo) {
    Reference r;
    const std::string tag = svgcommon::lower(el->tagName());
    const std::string display = styled(style, "display");
    const dom::Element* parent = el->parentElement();
    const bool inSvg = !pseudo && el->ns() == dom::Element::Namespace::SVG && parent &&
                       parent->ns() == dom::Element::Namespace::SVG && svgcommon::lower(parent->tagName()) != "foreignobject";
    if (inSvg) {
        r.svg = true;
        r.transforms = tag != "tspan" && tag != "textpath" && tag != "filter" && tag != "marker" && tag != "mask" &&
                       !tag.starts_with("fe");
        if (r.transforms) {
            float b[4];
            svgcommon::transformBox(el, b);
            r.w = b[2];
            r.h = b[3];
        }
        return r;
    }
    r.exists = display != "none" && display != "contents";
    if ((display.empty() || display == "inline") && (pseudo || !isReplaced(tag))) {
        // An inline box does not transform, unless it is taken out of the line
        // or is an item of a flex or grid container, and so a block after all.
        const std::string position = styled(style, "position"), floated = styled(style, "float");
        const dom::Element* holder = pseudo ? el : el->layoutParent();
        const std::string around = holder ? styled(holder->computedStyle(), "display") : std::string();
        r.transforms = position == "absolute" || position == "fixed" || (!floated.empty() && floated != "none") ||
                       around.ends_with("flex") || around.ends_with("grid");
    }
    r.w = box.fullWidth();
    r.h = box.fullHeight();
    return r;
}

float fontSizeOf(const htmlayout::css::ComputedStyle& style) {
    const float px = htmlayout::layout::resolveLength(styled(style, "font-size"), 16.0f, 16.0f);
    return px > 0 ? px : 16.0f;
}

std::string px(double v) { return htmlayout::css::cssNumber(std::round(v * 1e4) / 1e4) + "px"; }

// A length with its em, vw and calc() resolved; a percentage stays one.
std::string absolute(const std::string& word, float fontSize) {
    if (word.find('%') != std::string::npos) {
        const auto sum = dom::parseLengthSum(word);
        return sum ? sum->text() : word;
    }
    if (const auto sum = dom::parseLengthSum(word)) return sum->text();
    return px(htmlayout::layout::resolveLength(word, 0.0f, fontSize));
}

// The matrix is float: cos(90deg) comes out -4.37114e-08 where Chromium's
// double gives 6.12323e-17. Both are rounding noise; it prints as 0.
std::string matrixNumber(float v) {
    if (std::fabs(v) < 1e-6f) v = 0.0f;  // and no "-0"
    char buf[32];
    std::snprintf(buf, sizeof buf, "%g", static_cast<double>(v));
    return buf;
}

// matrix() for a 2D transform, matrix3d() otherwise; percentages are of the
// box, and numbers as Chromium prints them.
std::string matrixText(const std::string& value, float w, float h) {
    const htmlayout::css::Matrix3D m = htmlayout::css::parseTransform3D(value, w, h);
    const float* a = m.m;
    // (sin(360deg) is not quite 0 in a float.)
    const auto is = [&](int i, float v) { return std::fabs(a[i] - v) < 1e-6f; };
    const bool flat = is(2, 0) && is(3, 0) && is(6, 0) && is(7, 0) && is(8, 0) && is(9, 0) && is(10, 1) && is(11, 0) &&
                      is(14, 0) && is(15, 1);
    std::string out;
    if (flat) {
        const float six[6] = {a[0], a[1], a[4], a[5], a[12], a[13]};
        out = "matrix(";
        for (int i = 0; i < 6; ++i) out += (i ? ", " : "") + matrixNumber(six[i]);
    } else {
        out = "matrix3d(";
        for (int i = 0; i < 16; ++i) out += (i ? ", " : "") + matrixNumber(a[i]);
    }
    return out + ")";
}

}  // namespace

bool computedTransform(const dom::Element* el, const std::string& prop, const std::string& value,
                       const htmlayout::css::ComputedStyle& style, const htmlayout::layout::LayoutBox& box,
                       const char* pseudo, std::string& out) {
    if (value.empty()) return false;
    if (prop == "transform") {
        if (value == "none") return false;
        const Reference r = referenceOf(el, style, box, pseudo);
        out = matrixText(value, r.w, r.h);
        return true;
    }
    if (prop == "perspective") {
        if (value == "none") return false;
        out = px(std::max(0.0f, htmlayout::layout::resolveLength(value, 0.0f, fontSizeOf(style))));
        return true;
    }
    if (prop == "translate") {
        if (value == "none") return false;
        const float fontSize = fontSizeOf(style);
        std::string words;
        for (const std::string& w : dom::splitValueWords(value)) words += (words.empty() ? "" : " ") + absolute(w, fontSize);
        out = dom::individualTransformText(prop, words);
        return true;
    }
    if (prop == "rotate" || prop == "scale") {
        out = dom::individualTransformText(prop, value);
        return true;
    }
    if (prop != "transform-origin" && prop != "perspective-origin") return false;

    const Reference r = referenceOf(el, style, box, pseudo);
    if (!r.exists) return false;
    if (!r.transforms) {
        out = "0px 0px";
        return true;
    }
    // Inside an <svg> the initial origin is the top left.
    const bool given = style.find(prop) != style.end();
    std::string parts[3];
    if (r.svg && !given && prop == "transform-origin") {
        out = "0px 0px";
        return true;
    }
    if (!dom::originParts(prop, value, parts)) return false;
    const float fontSize = fontSizeOf(style);
    const float side[3] = {r.w, r.h, 0.0f};
    for (int i = 0; i < 3; ++i) parts[i] = px(htmlayout::layout::resolveLength(parts[i], side[i], fontSize));
    out = dom::originText(parts);
    return true;
}

}  // namespace bro::layout
