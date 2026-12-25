// Where an SVG element is in its parent's user space: <animateMotion>, the CSS
// transform properties about transform-origin in the transform-box, the
// `transform` attribute, and a nested <svg>'s viewport.

#include "layout/svg_common.h"
#include "layout/svg_geometry.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/motion_path.h"
#include "dom/svg_animation.h"

#include "css/transform.h"

#include <string>
#include <vector>

namespace bro::layout::svgcommon {
namespace {

struct Pass {
    const dom::Element* root;
    float width, height;
    render::Renderer* renderer;
};
thread_local std::vector<Pass> tPasses;

const std::string* styled(const dom::Element* el, const char* prop) {
    const auto& cs = el->computedStyle();
    const auto it = cs.find(prop);
    return it != cs.end() && !it->second.empty() ? &it->second : nullptr;
}

bool set(const dom::Element* el, const char* prop) {
    const std::string* v = styled(el, prop);
    return v && *v != "none";
}

// The transform properties as a matrix in the parent's user space. False when
// none is set and the attribute alone applies, about 0 0.
bool cssTransform(const dom::Element* el, gfx::Matrix& out) {
    const dom::Document* doc = el->document();
    // An animated `transform` attribute is above the sheets.
    const bool animated = doc && doc->svgAnimations() && doc->svgAnimations()->attribute(el, "transform");
    const bool own = !animated && set(el, "transform");
    if (!own && !set(el, "translate") && !set(el, "rotate") && !set(el, "scale") && !set(el, "offset-path")) {
        // The attribute is a presentation attribute: an origin applies to it.
        const std::string* origin = styled(el, "transform-origin");
        if (!origin || *origin == "0 0" || *origin == "0px 0px" || *origin == "0px 0px 0px") return false;
        if (attrOf(el, "transform").empty()) return false;
    }

    float reference[4];
    transformBox(el, reference);
    const float left = reference[0], top = reference[1], w = reference[2], h = reference[3];

    float ox = 0, oy = 0;
    if (const std::string* origin = styled(el, "transform-origin"))
        htmlayout::css::parseTransformOrigin(*origin, w, h, ox, oy);
    const htmlayout::css::Matrix2D m =
        htmlayout::css::parseTransform3D(dom::elementTransformString(el, el->computedStyle(), w, h), w, h).to2D();
    gfx::Matrix at{float(m.a), float(m.b), float(m.c), float(m.d), float(m.e), float(m.f)};
    if (!own) at = at * parseTransformList(attrOf(el, "transform"));
    out = gfx::Matrix::translate(left + ox, top + oy) * at * gfx::Matrix::translate(-left - ox, -top - oy);
    return true;
}

}  // namespace

SvgPassScope::SvgPassScope(const dom::Element* root, float width, float height, render::Renderer* renderer) {
    tPasses.push_back({root, width, height, renderer});
}

SvgPassScope::~SvgPassScope() { tPasses.pop_back(); }

void transformBox(const dom::Element* el, float (&out)[4]) {
    out[0] = out[1] = out[2] = out[3] = 0;
    const std::string* box = styled(el, "transform-box");
    if (!box || (*box != "fill-box" && *box != "content-box" && *box != "stroke-box" && *box != "border-box")) {
        viewportOf(el, out[2], out[3]);
        return;
    }
    float b[4] = {0, 0, 0, 0};
    render::Renderer* measure = tPasses.empty() ? nullptr : tPasses.back().renderer;
    if (svgElementBBox(el, b, measure))
        for (int i = 0; i < 4; ++i) out[i] = b[i];
    if (*box == "stroke-box" || *box == "border-box") {
        const float sw = styleOr(el, "stroke", "none") == "none" ? 0.0f : styleFloat(el, "stroke-width", 1.0f);
        out[0] -= sw * 0.5f;
        out[1] -= sw * 0.5f;
        out[2] += sw;
        out[3] += sw;
    }
}

void viewportOf(const dom::Element* el, float& width, float& height) {
    width = height = 0;
    for (const dom::Element* p = el->parentElement(); p; p = p->parentElement()) {
        if (p->ns() != dom::Element::Namespace::SVG || lower(p->tagName()) != "svg") continue;
        const std::vector<float> vb = parseNumberList(attrOf(p, "viewBox"));
        if (vb.size() == 4 && vb[2] > 0 && vb[3] > 0) { width = vb[2]; height = vb[3]; return; }
        if (!tPasses.empty() && tPasses.back().root == p) {
            width = tPasses.back().width;
            height = tPasses.back().height;
            return;
        }
        const dom::Element* above = p->parentElement();
        if (above && above->ns() == dom::Element::Namespace::SVG && lower(above->tagName()) != "foreignobject") {
            innerViewport(p, width, height);
            return;
        }
        width = p->layoutBox().contentRect.width;
        height = p->layoutBox().contentRect.height;
        return;
    }
}

gfx::Matrix innerViewport(const dom::Element* svg, float& width, float& height) {
    float vpW = 0, vpH = 0;
    viewportOf(svg, vpW, vpH);
    width = attrLength(svg, "width", vpW, vpW);
    height = attrLength(svg, "height", vpH, vpH);
    if (const dom::Element* use = instancedBy(svg)) {   // whose size, when it has one, is the viewport's
        float useW = 0, useH = 0;
        viewportOf(use, useW, useH);
        width = attrLength(use, "width", useW, width);
        height = attrLength(use, "height", useH, height);
    }
    return gfx::Matrix::translate(attrLength(svg, "x", vpW), attrLength(svg, "y", vpH)) *
           viewportMatrix(width, height, attrOf(svg, "viewBox"), attrOf(svg, "preserveAspectRatio"));
}

gfx::Matrix ownTransform(const dom::Element* el, const std::string& tag) {
    gfx::Matrix m;
    if (!cssTransform(el, m)) m = parseTransformList(attrOf(el, "transform"));
    if (const dom::Document* doc = el->document(); doc && doc->svgAnimations()) {
        if (const double* a = doc->svgAnimations()->motion(el))
            m = gfx::Matrix{float(a[0]), float(a[1]), float(a[2]), float(a[3]), float(a[4]), float(a[5])} * m;
    }
    if (tag == "svg") {
        float w = 0, h = 0;
        m = m * innerViewport(el, w, h);
    }
    return m;
}

} // namespace bro::layout::svgcommon
