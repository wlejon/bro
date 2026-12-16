#include "dom/element_geometry.h"
#include "dom/element.h"
#include "dom/element_scroll.h"
#include "dom/document.h"
#include "layout/formatting_context.h"
#include <algorithm>
#include <vector>

namespace bro::dom {

using htmlayout::css::Matrix3D;

bool hasAnyTransform(const htmlayout::css::ComputedStyle& style) {
    auto has = [&style](const char* prop) {
        auto it = style.find(prop);
        return it != style.end() && !it->second.empty() && it->second != "none";
    };
    return has("transform") || has("translate") || has("rotate") || has("scale");
}

std::string combinedTransformString(const htmlayout::css::ComputedStyle& style) {
    auto propVal = [&style](const char* prop) -> std::string_view {
        auto it = style.find(prop);
        if (it == style.end() || it->second.empty() || it->second == "none") return {};
        return it->second;
    };
    const std::string_view trV = propVal("translate");
    const std::string_view roV = propVal("rotate");
    const std::string_view scV = propVal("scale");
    const std::string_view tfV = propVal("transform");
    if (trV.empty() && roV.empty() && scV.empty()) return std::string(tfV);

    auto splitWs = [](std::string_view sv) {
        std::vector<std::string_view> out;
        for (size_t i = 0; i < sv.size(); ) {
            while (i < sv.size() && (sv[i] == ' ' || sv[i] == '\t' || sv[i] == '\n' || sv[i] == '\r' || sv[i] == '\f')) ++i;
            size_t j = i;
            while (j < sv.size() && sv[j] != ' ' && sv[j] != '\t' && sv[j] != '\n' && sv[j] != '\r' && sv[j] != '\f') ++j;
            if (j > i) out.push_back(sv.substr(i, j - i));
            i = j;
        }
        return out;
    };
    std::string combined;
    auto appendFn = [&](const std::string& fn) {
        if (!combined.empty()) combined += ' ';
        combined += fn;
    };
    if (!trV.empty()) {
        auto t = splitWs(trV);
        if (t.size() == 1) appendFn("translateX(" + std::string(t[0]) + ")");
        else if (t.size() == 2) appendFn("translate(" + std::string(t[0]) + "," + std::string(t[1]) + ")");
        else if (t.size() >= 3) appendFn("translate3d(" + std::string(t[0]) + "," + std::string(t[1]) + "," + std::string(t[2]) + ")");
    }
    if (!roV.empty()) {
        auto r = splitWs(roV);
        if (r.size() == 1) appendFn("rotate(" + std::string(r[0]) + ")");
        else if (r.size() == 2 && (r[0] == "x" || r[0] == "X")) appendFn("rotateX(" + std::string(r[1]) + ")");
        else if (r.size() == 2 && (r[0] == "y" || r[0] == "Y")) appendFn("rotateY(" + std::string(r[1]) + ")");
        else if (r.size() == 2 && (r[0] == "z" || r[0] == "Z")) appendFn("rotateZ(" + std::string(r[1]) + ")");
        else if (r.size() >= 4) appendFn("rotate3d(" + std::string(r[0]) + "," + std::string(r[1]) + "," + std::string(r[2]) + "," + std::string(r[3]) + ")");
    }
    if (!scV.empty()) {
        auto s = splitWs(scV);
        if (s.size() == 1) appendFn("scale(" + std::string(s[0]) + ")");
        else if (s.size() == 2) appendFn("scale(" + std::string(s[0]) + "," + std::string(s[1]) + ")");
        else if (s.size() >= 3) appendFn("scale3d(" + std::string(s[0]) + "," + std::string(s[1]) + "," + std::string(s[2]) + ")");
    }
    if (!tfV.empty()) {
        if (!combined.empty()) combined += ' ';
        combined += tfV;
    }
    return combined;
}

bool establishesFixedContainingBlock(const Element* elem) {
    if (!elem) return false;
    auto& s = elem->computedStyle();
    if (hasAnyTransform(s)) return true;
    auto has = [&s](const char* prop) {
        auto it = s.find(prop);
        return it != s.end() && !it->second.empty() && it->second != "none";
    };
    if (has("filter") || has("backdrop-filter") || has("perspective"))
        return true;
    auto wc = s.find("will-change");
    if (wc != s.end() && (wc->second.find("transform") != std::string::npos ||
                          wc->second.find("filter") != std::string::npos ||
                          wc->second.find("perspective") != std::string::npos))
        return true;
    auto ct = s.find("contain");
    if (ct != s.end() && (ct->second.find("paint") != std::string::npos ||
                          ct->second.find("layout") != std::string::npos ||
                          ct->second.find("strict") != std::string::npos ||
                          ct->second.find("content") != std::string::npos))
        return true;
    return false;
}

namespace {

struct Raw {
    const Element* el;
    float cx, cy;         // contentRect origin in parent's content-area coords
    float padL, padT, borL, borT;
    float fullW, fullH;
    float scrollX;         // scrollLeft this element applies to its children
    float scrollY;         // scrollTop this element applies to its children
    bool fixed;            // position: fixed
    bool fixedCB;          // takes the containing-block job from the viewport
};

bool isFixedPosition(const Element* el) {
    auto& s = el->computedStyle();
    auto it = s.find("position");
    return it != s.end() && it->second == "fixed";
}

struct Frame {
    const Element* el;
    float bx, by, bw, bh; // absolute border-box top-left + size (pre-transform)
};

// A sticky threshold: unset for auto, else the length (percentages of the
// scrollport's size on that axis).
bool stickyInset(const Element* el, const char* prop, float basis, float& out) {
    auto& s = el->computedStyle();
    auto it = s.find(prop);
    if (it == s.end() || it->second.empty() || it->second == "auto") return false;
    float fontSize = 16.0f;
    auto fs = s.find("font-size");
    if (fs != s.end()) fontSize = htmlayout::layout::resolveLength(fs->second, 16.0f, 16.0f);
    out = htmlayout::layout::resolveLength(it->second, basis, fontSize);
    return true;
}

// One axis of the clamp: the box at [pos, pos + size) in a containing block
// [cbStart, cbEnd), shown through [viewStart, viewEnd). The start threshold
// pushes it on until the containing block's end stops it; the end threshold
// pulls it back until the block's start does; the start one wins a conflict.
float stickyAxis(float pos, float size, float cbStart, float cbEnd, float viewStart, float viewEnd,
                 bool hasStart, float start, bool hasEnd, float end) {
    float d = 0.0f;
    if (hasStart && pos < viewStart + start)
        d = std::max(0.0f, std::min(viewStart + start - pos, cbEnd - (pos + size)));
    if (d == 0.0f && hasEnd && pos + size > viewEnd - end)
        d = std::min(0.0f, std::max(viewEnd - end - (pos + size), cbStart - pos));
    return d;
}

} // namespace

bool isStickyPosition(const Element* el) {
    if (!el) return false;
    auto& s = el->computedStyle();
    auto it = s.find("position");
    return it != s.end() && it->second == "sticky";
}

AbsolutePoint stickyOffset(const Element* el) {
    if (!isStickyPosition(el)) return {};
    const Element* parent = el->layoutParent();
    if (!parent) return {};
    // The parent's content-area origin in the scroll container's content-area
    // coordinates (the page's, for the viewport): each box between adds its
    // content origin.
    float ax = 0.0f, ay = 0.0f;
    const Element* scroller = nullptr;
    for (const Element* p = parent; p; p = p->layoutParent()) {
        if (elementClipsOverflow(p) || elementClipsOverflowX(p)) {
            scroller = p;
            break;
        }
        ax += p->layoutBox().contentRect.x;
        ay += p->layoutBox().contentRect.y;
    }
    float viewX, viewY, viewW, viewH;
    if (scroller) {
        auto& sb = scroller->layoutBox();
        viewX = clampedScrollLeftOf(scroller) - sb.padding.left;
        viewY = clampedScrollTopOf(scroller) - sb.padding.top;
        viewW = sb.contentRect.width + sb.padding.left + sb.padding.right;
        viewH = sb.contentRect.height + sb.padding.top + sb.padding.bottom;
    } else {
        const Document* doc = el->document();
        if (!doc) return {};
        viewX = doc->viewportScrollX();
        viewY = doc->viewportScrollY();
        viewW = doc->layoutViewportWidth();
        viewH = doc->layoutViewportHeight();
        if (viewW <= 0.0f || viewH <= 0.0f) return {};
    }
    auto& b = el->layoutBox();
    auto& pb = parent->layoutBox();
    const float bx = ax + b.contentRect.x - b.padding.left - b.border.left;
    const float by = ay + b.contentRect.y - b.padding.top - b.border.top;
    float top = 0, bottom = 0, left = 0, right = 0;
    const bool hasTop = stickyInset(el, "top", viewH, top);
    const bool hasBottom = stickyInset(el, "bottom", viewH, bottom);
    const bool hasLeft = stickyInset(el, "left", viewW, left);
    const bool hasRight = stickyInset(el, "right", viewW, right);
    AbsolutePoint d;
    d.y = stickyAxis(by, b.fullHeight(), ay, ay + pb.contentRect.height, viewY, viewY + viewH,
                     hasTop, top, hasBottom, bottom);
    d.x = stickyAxis(bx, b.fullWidth(), ax, ax + pb.contentRect.width, viewX, viewX + viewW,
                     hasLeft, left, hasRight, right);
    return d;
}

AbsoluteFrame computeAbsoluteFrame(const Element* el) {
    AbsoluteFrame result;
    if (!el) return result;

    // Walk up collecting raw layout-box info (composed/layoutParent() chain,
    // so shadow-DOM slot wrappers are handled correctly), then convert to
    // absolute coords root-down.
    std::vector<Raw> raws;
    for (const Element* lp = el; lp; lp = lp->layoutParent()) {
        auto& lb = lp->layoutBox();
        const AbsolutePoint stick = stickyOffset(lp);
        // Clamp the scroll offsets to the current layout's scrollable extent,
        // the same clamp the draw traversal applies when painting HTML. A
        // stored offset can outrun the max after content shrinks (e.g. a fold
        // collapses) with no scroll interaction to re-clamp it; using the raw
        // value here would shift separately-composited canvas/WebGL/iframe
        // quads by more scroll than the HTML flow moved, leaving them stuck out
        // of place until the next scroll. Clamping keeps quad geometry
        // consistent with the paint.
        raws.push_back({lp, lb.contentRect.x + stick.x, lb.contentRect.y + stick.y,
                        lb.padding.left, lb.padding.top,
                        lb.border.left, lb.border.top,
                        lb.fullWidth(), lb.fullHeight(),
                        clampedScrollLeftOf(lp), clampedScrollTopOf(lp),
                        isFixedPosition(lp),
                        establishesFixedContainingBlock(lp)});
    }

    // Accumulate root-down: parent's content-area origin in absolute coords is
    // (accX, accY); element border-box = (accX + cx - padL - borL, ...).
    //
    // A fixed box whose containing block is the viewport does not scroll: not
    // with its scrolling ancestors and not with the viewport. Layout placed
    // it against the plain sum of its ancestors' content origins (plainX/Y,
    // no scroll in it), which is viewport space; document space is that plus
    // the viewport's scroll.
    std::vector<Frame> chain(raws.size());
    {
        const Document* doc = el->document();
        const float vsx = doc ? doc->viewportScrollX() : 0.0f;
        const float vsy = doc ? doc->viewportScrollY() : 0.0f;
        float accX = 0.0f, accY = 0.0f;
        float plainX = 0.0f, plainY = 0.0f;
        bool underFixedCB = false;
        for (int i = static_cast<int>(raws.size()) - 1; i >= 0; --i) {
            const Raw& r = raws[i];
            if (r.fixed && !underFixedCB) {
                accX = plainX + vsx;
                accY = plainY + vsy;
            }
            float bx = accX + r.cx - r.padL - r.borL;
            float by = accY + r.cy - r.padT - r.borT;
            chain[i] = {r.el, bx, by, r.fullW, r.fullH};
            accX += r.cx - r.scrollX;
            accY += r.cy - r.scrollY;
            plainX += r.cx;
            plainY += r.cy;
            underFixedCB = underFixedCB || r.fixedCB;
        }
    }

    // el's own untransformed content-box origin = its border-box origin
    // (chain[0]) plus its own border + padding.
    const Raw& self = raws[0];
    result.ox = chain[0].bx + self.borL + self.padL;
    result.oy = chain[0].by + self.borT + self.padT;

    // Apply transforms inside-out: combined = T_root * T_parent * ... * T_self.
    // For each element with a transform, the matrix acts about its own border
    // box in absolute coords: full = T(bx+ox, by+oy) * M * T(-(bx+ox), -(by+oy)).
    // Compose by multiplying each ancestor's full transform on the LEFT (since
    // ancestor transforms apply to the already-transformed descendant point).
    // Compose ancestor transforms as a 4x4 (covers 3D + perspective). For the
    // common all-2D case the result reduces to a 2D affine and we still take
    // a fast path below.
    for (int i = static_cast<int>(chain.size()) - 1; i >= 0; --i) {
        const Frame& f = chain[i];
        if (!f.el) continue;
        auto& cs = f.el->computedStyle();

        // Ancestor perspective on this element's parent.
        float persp = 0.0f;
        const htmlayout::css::ComputedStyle* perspStyle = nullptr;
        float pbx = 0, pby = 0, pbw = 0, pbh = 0;
        if (auto* parent = f.el->layoutParent()) {
            auto& pcs = parent->computedStyle();
            auto pit = pcs.find("perspective");
            if (pit != pcs.end()) persp = htmlayout::css::parsePerspective(pit->second);
            if (persp > 0) {
                perspStyle = &pcs;
                // Find parent's frame in the chain to get its bx/by/bw/bh.
                for (int j = i + 1; j < static_cast<int>(chain.size()); ++j) {
                    if (chain[j].el == parent) {
                        pbx = chain[j].bx; pby = chain[j].by;
                        pbw = chain[j].bw; pbh = chain[j].bh;
                        break;
                    }
                }
            }
        }

        const std::string trStr = combinedTransformString(cs);
        if (trStr.empty() && persp <= 0) continue;

        Matrix3D mat = trStr.empty() ? Matrix3D{} : htmlayout::css::parseTransform3D(trStr, f.bw, f.bh);
        if (mat.isIdentity() && persp <= 0) continue;

        float ox = f.bw * 0.5f, oy = f.bh * 0.5f, oz = 0.0f;
        auto toIt = cs.find("transform-origin");
        std::string_view originVal = (toIt != cs.end())
            ? std::string_view(toIt->second) : std::string_view();
        htmlayout::css::parseTransformOrigin3D(originVal, f.bw, f.bh, ox, oy, oz);

        Matrix3D toOrigin;
        toOrigin.m[12] = f.bx + ox; toOrigin.m[13] = f.by + oy; toOrigin.m[14] = oz;
        Matrix3D fromOrigin;
        fromOrigin.m[12] = -(f.bx + ox); fromOrigin.m[13] = -(f.by + oy); fromOrigin.m[14] = -oz;
        Matrix3D full = toOrigin * mat * fromOrigin;

        if (persp > 0 && perspStyle) {
            float pox = pbw * 0.5f, poy = pbh * 0.5f;
            auto poIt = perspStyle->find("perspective-origin");
            std::string_view poVal = (poIt != perspStyle->end())
                ? std::string_view(poIt->second) : std::string_view();
            htmlayout::css::parseTransformOrigin(poVal, pbw, pbh, pox, poy);
            float ax = pbx + pox, ay = pby + poy;
            Matrix3D persp_m = htmlayout::css::makePerspectiveMatrix(persp);
            Matrix3D toPO;     toPO.m[12] = ax; toPO.m[13] = ay;
            Matrix3D fromPO;   fromPO.m[12] = -ax; fromPO.m[13] = -ay;
            Matrix3D P = toPO * persp_m * fromPO;
            full = P * full;
        }

        result.transform = result.transform * full;
        result.hasTransform = true;
    }

    return result;
}

AbsolutePoint absoluteContentOrigin(const Element* el) {
    AbsoluteFrame frame = computeAbsoluteFrame(el);
    if (!frame.hasTransform) return {frame.ox, frame.oy};
    AbsolutePoint out;
    frame.transform.project2D(frame.ox, frame.oy, 0.0f, out.x, out.y);
    return out;
}

namespace {

// Project the four corners of a pre-transform rect through `frame` and
// return their axis-aligned bounding box (identity fast path when the
// ancestor chain has no transform).
AbsoluteRect projectAABB(const AbsoluteFrame& frame, float x, float y, float w, float h) {
    if (!frame.hasTransform) return {x, y, w, h};
    float cx[4], cy[4];
    frame.transform.project2D(x,     y,     0.0f, cx[0], cy[0]);
    frame.transform.project2D(x + w, y,     0.0f, cx[1], cy[1]);
    frame.transform.project2D(x + w, y + h, 0.0f, cx[2], cy[2]);
    frame.transform.project2D(x,     y + h, 0.0f, cx[3], cy[3]);
    float minX = cx[0], maxX = cx[0], minY = cy[0], maxY = cy[0];
    for (int i = 1; i < 4; ++i) {
        minX = std::min(minX, cx[i]); maxX = std::max(maxX, cx[i]);
        minY = std::min(minY, cy[i]); maxY = std::max(maxY, cy[i]);
    }
    return {minX, minY, maxX - minX, maxY - minY};
}

} // namespace

AbsoluteRect absoluteBorderBox(const Element* el) {
    if (!el) return {};
    auto& cs = el->computedStyle();
    auto dIt = cs.find("display");
    // none and contents generate no box: empty rect (CSSOM; Chromium agrees).
    if (dIt != cs.end() && (dIt->second == "none" || dIt->second == "contents"))
        return {};
    // Descendants of widget-replaced <select> (<option>, <optgroup>) live in
    // the popup rather than document flow and generate no document box.
    for (const Element* p = el->parentElement(); p; p = p->parentElement()) {
        const std::string& pt = p->tagName();
        if (pt == "select" || pt == "SELECT") return {};
    }

    AbsoluteFrame frame = computeAbsoluteFrame(el);
    auto& box = el->layoutBox();
    float bx = frame.ox - box.padding.left - box.border.left;
    float by = frame.oy - box.padding.top - box.border.top;
    return projectAABB(frame, bx, by, box.fullWidth(), box.fullHeight());
}

AbsoluteRect absoluteContentBox(const Element* el) {
    if (!el) return {};
    AbsoluteFrame frame = computeAbsoluteFrame(el);
    auto& box = el->layoutBox();
    return projectAABB(frame, frame.ox, frame.oy, box.contentRect.width, box.contentRect.height);
}

AbsoluteRect projectRectThroughAncestors(const Element* el, float x, float y, float w, float h) {
    if (!el) return {x, y, w, h};
    return projectAABB(computeAbsoluteFrame(el), x, y, w, h);
}

} // namespace bro::dom
