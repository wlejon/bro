#pragma once

// Helpers shared by the DrawTraversal translation units (draw_traversal*.cpp).
// Internal to the painter: nothing outside src/layout/draw_traversal*.cpp
// includes this. The small ones are inline here; the rest are defined once in
// draw_traversal_css.cpp.

#include "layout/draw_traversal.h"
#include "layout/formatting_context.h"
#include "layout/css_shadow.h"
#include "css/depth.h"
#include "css/transform.h"
#include "dom/element.h"
#include "dom/element_geometry.h"

#include <cstdlib>
#include <string>
#include <vector>

namespace bro::layout {

using bromath::cfromColor8;

// True when the style's `opacity` makes its whole subtree invisible: the
// alpha it would composite at is 0. Such a subtree records no paint at all, so
// a closed, faded-out overlay leaves its layer empty instead of compositing a
// transparent surface over what is under it.
template <class Style>
inline bool opacityHidesAll(const Style& style) {
    auto it = style.find("opacity");
    if (it == style.end() || it->second.empty()) return false;
    const float opacity = std::strtof(it->second.c_str(), nullptr);
    return static_cast<int>(opacity * 255) <= 0;
}

// ---------------------------------------------------------------------------
// Transforms
// ---------------------------------------------------------------------------

// Return true if a CSS `transform` value uses any 3D function (rotateX/Y/3d,
// translateZ/3d, scaleZ/3d, perspective(), matrix3d). Cheap substring scan —
// false positives only mean we take the 4x4 path unnecessarily.
inline bool transformHas3D(const std::string& v) {
    if (v.empty() || v == "none") return false;
    // Quickly look for any of the 3D function tokens.
    static constexpr const char* kKeys[] = {
        "rotateX", "rotateY", "rotate3d", "rotateZ",
        "translateZ", "translate3d", "scaleZ", "scale3d",
        "matrix3d", "perspective("
    };
    for (auto* k : kKeys) {
        if (v.find(k) != std::string::npos) return true;
    }
    return false;
}

// Walk to the element's layout parent and read its `perspective` value (length
// or 0 for "none"). Returns 0 if no ancestor sets perspective or the element
// has no parent.
inline float parentPerspective(bro::dom::Element* elem) {
    if (!elem) return 0.0f;
    auto* p = elem->layoutParent();
    if (!p) return 0.0f;
    auto& cs = p->computedStyle();
    auto it = cs.find("perspective");
    if (it == cs.end()) return 0.0f;
    return htmlayout::css::parsePerspective(it->second);
}

// A ::before or ::after: its transform about its origin, then its element's
// perspective, and its border box. With a transform or a hidden back it is a
// plane of its own where its element keeps depth.
struct DrawTraversal::PseudoPlace {
    htmlayout::css::Matrix3D at;
    float x = 0, y = 0, w = 0, h = 0;
    bool own = false;
};

// Shared CSS Transforms Level 2 helpers live once in bro::dom (element_geometry.h).
using dom::hasAnyTransform;

// The element's full 4x4 transform including ancestor perspective (see the
// definition in draw_traversal_css.cpp for the argument conventions).
// `trStr` is its transform list (DrawTraversal::boxTransform).
htmlayout::css::Matrix3D buildElementTransform4x4(
        const htmlayout::css::ComputedStyle& style, const std::string& trStr,
        float bx, float by, float bw, float bh,
        float persp,
        float pbx, float pby, float pbw, float pbh,
        const htmlayout::css::ComputedStyle* perspStyle,
        bool& has3D);

// ---------------------------------------------------------------------------
// Colour, shadows, filters, blending, clip-path
// ---------------------------------------------------------------------------

// The element's `color`: what `currentcolor` (and a shadow that names no
// colour) paints with.
inline bromath::Color styleCurrentColor(const htmlayout::css::ComputedStyle& style) {
    bromath::Color c = cfromColor8({0, 0, 0, 255});
    auto it = style.find("color");
    if (it != style.end()) DrawTraversal::tryParseColor(it->second, c);
    return c;
}

// A gradient's text with `color` where it says currentcolor.
std::string withCurrentColor(std::string value, const htmlayout::css::ComputedStyle& style);

// CSS image-rendering: pixelated / crisp-edges sample nearest, the rest
// (auto, smooth, high-quality) smooth. Inherited, so the computed value is
// the element's own.
inline render::ImageSampling styleImageSampling(const htmlayout::css::ComputedStyle& style) {
    auto it = style.find("image-rendering");
    if (it != style.end() &&
        (it->second == "pixelated" || it->second == "crisp-edges" || it->second == "-webkit-optimize-contrast"))
        return render::ImageSampling::Pixelated;
    return render::ImageSampling::Smooth;
}

// CSS image-orientation: `none` draws a photo as stored; anything else
// (from-image, the initial value) turns it upright by its EXIF orientation.
inline bool styleImageOriented(const htmlayout::css::ComputedStyle& style) {
    auto it = style.find("image-orientation");
    return it == style.end() || it->second != "none";
}

// What a shadow's em/rem/vw lengths resolve against for `elem`.
CssLengthContext shadowLengthContext(dom::Element* elem,
                                     const htmlayout::css::ComputedStyle& style,
                                     int viewportW, int viewportH);

// CSS `filter:` value → list of CssFilterParams descriptors.
std::vector<render::CssFilterParams> parseCSSFilter(const std::string& val,
                                                    const bromath::Color& currentColor,
                                                    const CssLengthContext& lengths);

// CSS `mix-blend-mode` / `background-blend-mode` keyword → render::BlendMode.
render::BlendMode parseBlendMode(const std::string& v);

// save() and clip to the style's clip-path, its reference box at (x, y).
// False, and nothing saved, without one.
bool pushClipPath(render::Renderer& renderer, const htmlayout::css::ComputedStyle& style,
                  float x, float y, float w, float h);

// ---------------------------------------------------------------------------
// Overflow
// ---------------------------------------------------------------------------

/// Get the effective vertical overflow value, checking overflow-y then overflow.
inline std::string getOverflowY(const htmlayout::css::ComputedStyle& style) {
    auto oyIt = style.find("overflow-y");
    if (oyIt != style.end()) return oyIt->second;
    auto oIt = style.find("overflow");
    if (oIt != style.end()) return oIt->second;
    return "visible";
}

/// Get the effective horizontal overflow value, checking overflow-x then overflow.
inline std::string getOverflowX(const htmlayout::css::ComputedStyle& style) {
    auto oxIt = style.find("overflow-x");
    if (oxIt != style.end()) return oxIt->second;
    auto oIt = style.find("overflow");
    if (oIt != style.end()) return oIt->second;
    return "visible";
}

/// Does a value on either overflow axis clip the box?
///
/// Per CSS, when one axis is non-visible and the other is visible the visible
/// one is treated as `auto` — so if either axis clips, both effectively do.
inline bool overflowAxisClips(const std::string& v) {
    return v == "hidden" || v == "scroll" || v == "auto" || v == "clip";
}

// Whether `elem`'s overflow is propagated to the viewport (CSS 2.1 §11.1.1),
// so its own box does not clip.
bool overflowBelongsToViewport(dom::Element* elem);

// ---------------------------------------------------------------------------
// Lengths, radii, collapsed tables
// ---------------------------------------------------------------------------

// Parse a CSS length or percentage value into pixels. Percentage is relative to ref.
//
// Font-relative, viewport and calc() lengths resolve against the box being
// painted: a PaintFont in scope says its font size.
inline thread_local float paintFontSize = 16.0f;
struct PaintFont {
    explicit PaintFont(const htmlayout::css::ComputedStyle& style) : was(paintFontSize) {
        const auto it = style.find("font-size");
        const float v = it == style.end() ? 0.0f : std::strtof(it->second.c_str(), nullptr);
        paintFontSize = v > 0 ? v : 16.0f;
    }
    ~PaintFont() { paintFontSize = was; }
    PaintFont(const PaintFont&) = delete;
    PaintFont& operator=(const PaintFont&) = delete;
    float was;
};
inline float parseLengthPx(const std::string& val, float ref = 0) {
    if (val.empty()) return 0;
    char* end = nullptr;
    float v = std::strtof(val.c_str(), &end);
    if (end == val.c_str())
        return val.find('(') == std::string::npos ? 0 : htmlayout::layout::resolveLength(val, ref, paintFontSize);
    if (!end || *end == '\0') return v;
    if (*end == '%') return v * ref / 100.0f;
    std::string_view u(end);
    if (u == "px" || u == "PX") return v;
    if (u == "pt" || u == "PT") return v * (96.0f / 72.0f);
    if (u == "pc" || u == "PC") return v * 16.0f;
    if (u == "in" || u == "IN") return v * 96.0f;
    if (u == "cm" || u == "CM") return v * (96.0f / 2.54f);
    if (u == "mm" || u == "MM") return v * (96.0f / 25.4f);
    if (u == "q"  || u == "Q")  return v * (96.0f / 101.6f);
    return htmlayout::layout::resolveLength(val, ref, paintFontSize);
}

// Per-corner border radii for a box of (boxW, boxH), overlap-scaled.
// Those of the content box within it: what is left of each corner's beside the
// border and the padding.
render::Radii contentRadii(const htmlayout::css::ComputedStyle& style, const htmlayout::layout::LayoutBox& box);
render::Radii getRadii(const htmlayout::css::ComputedStyle& style,
                       float boxW, float boxH);

// Return true if `elem` is a table with `border-collapse: collapse`. The
// table's own borders are painted centered on its border-box outer edge to
// "win" against adjacent cell borders when the table border is thicker.
inline bool isCollapsedTable(dom::Element* elem) {
    if (!elem) return false;
    auto& cs = elem->computedStyle();
    auto dIt = cs.find("display");
    if (dIt == cs.end()) return false;
    const std::string& d = dIt->second;
    if (d != "table" && d != "inline-table") return false;
    auto bcIt = cs.find("border-collapse");
    return (bcIt != cs.end() && bcIt->second == "collapse");
}

// Read a length from the style map, treating empty/none as 0.
inline float styleLengthPx(const htmlayout::css::ComputedStyle& cs, const char* prop) {
    auto it = cs.find(prop);
    if (it == cs.end() || it->second.empty() || it->second == "none") return 0.0f;
    // Simple px parse — collapse-mode borders are always concrete lengths.
    char* end = nullptr;
    float v = std::strtof(it->second.c_str(), &end);
    return v;
}

// Stacking-context / containing-block helpers (draw_traversal.cpp).
dom::Element* absoluteContainingBlock(dom::Element* elem);
dom::Element* fixedContainingBlock(dom::Element* elem);
bool getZIndex(const htmlayout::css::ComputedStyle& s, int& outZ);
bool createsStackingContext(dom::Element* elem, bool isRoot);
// Whether a style masks its element by an image (mask-image or mask-border).
inline bool hasMaskImage(const htmlayout::css::ComputedStyle& s) {
    for (const char* name : {"mask-image", "mask-border-source"}) {
        auto it = s.find(name);
        if (it != s.end() && !it->second.empty() && it->second != "none") return true;
    }
    return false;
}

} // namespace bro::layout
