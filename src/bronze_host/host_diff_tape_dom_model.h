#pragma once
// The layout replay behind `tape.solveDomLayout` (host_diff_tape_dom.cpp).
//
// It recomputes what htmlayout computes for a flex or grid container. For flex:
// base and hypothetical sizes, the grow/shrink freeze loop
// (resolveFlexibleLineLengths), justify-content, and align-items/align-self.
// For grid: the track pass for `fr` and `px` tracks with min-content floors,
// content distribution, and self alignment. It reads the engine's resolved
// style and laid-out box for every value that is not a bound parameter. Each
// arithmetic step goes onto a scalar reverse-mode tape (STape). Branches are
// decided on values, so the recorded gradient is the exact derivative of the
// piecewise function the engine evaluates.
//
// An axis whose layout uses something the replay does not cover throws
// ModelError for that axis. A structural feature it never covers throws
// LayoutError.
#include "bronze_host/host_diff_tape_internal.h"
#include "bronze_host/host_runtime.h"
#include "css/properties.h"
#include "dom/element.h"
#include "dom/text_node.h"
#include "engine/engine.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail::dom_layout {

// ---------------------------------------------------------------------------
// Scalar reverse-mode tape
// ---------------------------------------------------------------------------
struct STape {
    struct Node { int a = -1, b = -1; double da = 0.0, db = 0.0; };
    struct Leaf { int node = -1; int slot = -1; int index = 0; int cols = 1; };
    std::vector<Node> nodes;
    std::vector<Leaf> leaves;
};
inline thread_local STape* gTape = nullptr;

struct SV {
    double v = 0.0;
    int id = -1;
    SV() = default;
    SV(double x) : v(x) {}  // NOLINT: constants convert implicitly
};
inline SV mk(double v, int a, double da, int b = -1, double db = 0.0) {
    SV r(v);
    if (a < 0 && b < 0) return r;
    r.id = static_cast<int>(gTape->nodes.size());
    gTape->nodes.push_back({a, b, da, db});
    return r;
}
inline SV operator+(SV x, SV y) { return mk(x.v + y.v, x.id, 1.0, y.id, 1.0); }
inline SV operator-(SV x, SV y) { return mk(x.v - y.v, x.id, 1.0, y.id, -1.0); }
inline SV operator-(SV x) { return mk(-x.v, x.id, -1.0); }
inline SV operator*(SV x, SV y) { return mk(x.v * y.v, x.id, y.v, y.id, x.v); }
inline SV operator/(SV x, SV y) { return mk(x.v / y.v, x.id, 1.0 / y.v, y.id, -x.v / (y.v * y.v)); }
inline SV& operator+=(SV& x, SV y) { x = x + y; return x; }
inline SV& operator-=(SV& x, SV y) { x = x - y; return x; }
inline SV smax(SV a, SV b) { return a.v >= b.v ? a : b; }
inline SV smin(SV a, SV b) { return a.v <= b.v ? a : b; }

// A layout feature on one axis that the replay does not cover.
struct ModelError : std::runtime_error {
    int axis;
    ModelError(int ax, const std::string& m) : std::runtime_error(m), axis(ax) {}
};
// A feature the replay never covers, on either axis.
struct LayoutError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

enum Axis { kX = 0, kY = 1 };

// ---------------------------------------------------------------------------
// Reading the engine's resolved style and layout
// ---------------------------------------------------------------------------
inline void flushLayout(const dom::Element* el) {
    if (auto* eng = hostEngine()) eng->flushLayoutForRead(el->document());
}

// The cascaded value (htmlayout's initial value when the cascade holds none),
// which is what htmlayout's layout reads.
inline std::string cs(const dom::Element* el, const char* prop) {
    const auto& m = el->computedStyle();
    auto it = m.find(prop);
    if (it != m.end()) return it->second;
    return htmlayout::css::initialValueRef(prop);
}
inline bool isDefaultKw(const std::string& s) { return s.empty() || s == "auto" || s == "normal" || s == "none"; }

enum class LK { Auto, Px, Pct, Other };
struct Len { LK k = LK::Auto; double v = 0.0; };
inline Len parseLen(const std::string& raw) {
    if (isDefaultKw(raw)) return {LK::Auto, 0.0};
    char* end = nullptr;
    const double v = std::strtod(raw.c_str(), &end);
    if (end == raw.c_str() || !std::isfinite(v)) return {LK::Other, 0.0};
    const std::string unit(end);
    if (unit == "px" || (unit.empty() && v == 0.0)) return {LK::Px, v};
    if (unit == "%") return {LK::Pct, v};
    return {LK::Other, v};
}
inline bool parseNumber(const std::string& raw, double& out) {
    char* end = nullptr;
    out = std::strtod(raw.c_str(), &end);
    return end != raw.c_str() && *end == '\0' && std::isfinite(out);
}

using Edges = htmlayout::layout::Edges;
// Sides in CSS order: 0 top, 1 right, 2 bottom, 3 left.
inline float sideOf(const Edges& e, int s) { return s == 0 ? e.top : s == 1 ? e.right : s == 2 ? e.bottom : e.left; }
inline const char* sideName(int s) { return s == 0 ? "top" : s == 1 ? "right" : s == 2 ? "bottom" : "left"; }
inline int startSide(int axis) { return axis == kX ? 3 : 0; }
inline int endSide(int axis) { return axis == kX ? 1 : 2; }
inline const char* dimName(int axis) { return axis == kX ? "width" : "height"; }

inline double pbOf(const dom::Element* el, int axis) {
    const auto& b = el->layoutBox();
    return sideOf(b.padding, startSide(axis)) + sideOf(b.padding, endSide(axis)) +
           sideOf(b.border, startSide(axis)) + sideOf(b.border, endSide(axis));
}
inline bool isBorderBox(const dom::Element* el) { return cs(el, "box-sizing") == "border-box"; }

inline bool hasText(const dom::Node* n) {
    if (n->nodeType() != dom::NodeType::Text) return false;
    for (char c : static_cast<const dom::TextNode*>(n)->data()) {
        if (!std::isspace(static_cast<unsigned char>(c))) return true;
    }
    return false;
}
// In-flow content that gives an element a non-zero intrinsic size.
inline bool hasContent(const dom::Element* el) {
    for (const dom::Node* n : el->childNodes()) {
        if (n->nodeType() == dom::NodeType::Element || hasText(n)) return true;
    }
    return false;
}

inline std::string gapString(const dom::Element* el, int axis) {
    const char* lh = axis == kX ? "column-gap" : "row-gap";
    const auto& m = el->computedStyle();
    if (auto it = m.find(lh); it != m.end()) return it->second;
    if (auto it = m.find("gap"); it != m.end()) {
        std::istringstream iss(it->second);
        std::string row, col;
        iss >> row >> col;
        return axis == kY || col.empty() ? row : col;
    }
    return htmlayout::css::initialValueRef(lh);
}

inline bool parseTracks(const std::string& spec, std::vector<double>& vals, std::vector<bool>& isFr) {
    std::istringstream iss(spec);
    std::string tok;
    while (iss >> tok) {
        const bool fr = tok.size() > 2 && tok.compare(tok.size() - 2, 2, "fr") == 0;
        const bool px = tok.size() > 2 && tok.compare(tok.size() - 2, 2, "px") == 0;
        if (!fr && !px) return false;
        double v = 0.0;
        if (!parseNumber(tok.substr(0, tok.size() - 2), v) || v < 0.0) return false;
        vals.push_back(v);
        isFr.push_back(fr);
    }
    return !vals.empty();
}

inline DomPropBinding* findDomBinding(DiffTapeState& st, const dom::Element* el, const std::string& kebabProp) {
    for (auto& b : st.domBindings) {
        if (b.el == el && b.kebabProp == kebabProp) return &b;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Model inputs: a bound parameter (a tape leaf) or the engine's value (a constant)
// ---------------------------------------------------------------------------
struct Ctx {
    DiffTapeState& st;
    const dom::Element* container;
    std::vector<dom::Element*> kids;
    bool isGrid = false;
    bool isCol = false;
};

inline const DomPropBinding* bound(Ctx& c, const dom::Element* el, const std::string& k) {
    return findDomBinding(c.st, el, k);
}

inline SV leafOf(Ctx& c, const DomPropBinding& b, int index) {
    const int slot = c.st.ensureSlot(b.paramJs.get(), b.paramTensor);
    const std::vector<float> v = b.paramTensor->to_host_vector();
    SV r(static_cast<double>(v.at(static_cast<size_t>(index))));
    r.id = static_cast<int>(gTape->nodes.size());
    gTape->nodes.push_back({});
    gTape->leaves.push_back({r.id, slot, index, b.paramTensor->cols});
    return r;
}

// padding-*/margin-* on one side: the shorthand binding, the side's binding, or
// the laid-out px value.
inline SV edgeInput(Ctx& c, const dom::Element* el, const std::string& edge, int side, int axis) {
    const std::string lh = edge + "-" + sideName(side);
    if (auto* b = bound(c, el, edge)) return leafOf(c, *b, 0);
    if (auto* b = bound(c, el, lh)) return leafOf(c, *b, 0);
    const std::string raw = cs(el, lh.c_str());
    if (raw == "auto") throw ModelError(axis, lh + ": auto margins are not modelled");
    if (parseLen(raw).k == LK::Pct) throw ModelError(axis, lh + ": percentage " + edge + " is not modelled");
    const auto& box = el->layoutBox();
    return sideOf(edge == "padding" ? box.padding : box.margin, side);
}

inline SV gapInput(Ctx& c, int axis) {
    const char* lh = axis == kX ? "column-gap" : "row-gap";
    if (auto* b = bound(c, c.container, "gap")) return leafOf(c, *b, 0);
    if (auto* b = bound(c, c.container, lh)) return leafOf(c, *b, 0);
    const Len l = parseLen(gapString(c.container, axis));
    if (l.k == LK::Auto) return 0.0;
    if (l.k != LK::Px) throw ModelError(axis, std::string(lh) + " must be a px length");
    return l.v;
}

// width/height: a bound value, a px or % length, or auto.
struct Dim { LK k = LK::Auto; SV v; };
inline Dim dimInput(Ctx& c, const dom::Element* el, int axis) {
    if (auto* b = bound(c, el, dimName(axis))) return {LK::Px, leafOf(c, *b, 0)};
    const std::string raw = cs(el, dimName(axis));
    const Len l = parseLen(raw);
    if (l.k == LK::Other) throw ModelError(axis, std::string(dimName(axis)) + ": '" + raw + "' is not modelled");
    return {l.k, l.v};
}

inline void requireDefaultMinMax(const dom::Element* el, int axis, const std::string& who) {
    const std::string mn = cs(el, axis == kX ? "min-width" : "min-height");
    const std::string mx = cs(el, axis == kX ? "max-width" : "max-height");
    const bool mnOk = isDefaultKw(mn) || (parseLen(mn).k == LK::Px && parseLen(mn).v == 0.0);
    if (!mnOk || !isDefaultKw(mx)) {
        throw ModelError(axis, who + ": min/max-" + dimName(axis) + " is not modelled");
    }
}

// The container's content-box size on one axis. `definite` is false for an
// auto block size (height), which depends on the content.
inline SV containerContent(Ctx& c, int axis, SV padS, SV padE, bool& definite) {
    const dom::Element* el = c.container;
    requireDefaultMinMax(el, axis, "the container");
    const auto& box = el->layoutBox();
    const double real = axis == kX ? box.contentRect.width : box.contentRect.height;
    const double realPad = sideOf(box.padding, startSide(axis)) + sideOf(box.padding, endSide(axis));
    const double border = sideOf(box.border, startSide(axis)) + sideOf(box.border, endSide(axis));
    const bool bb = isBorderBox(el);
    const Dim d = dimInput(c, el, axis);
    definite = true;
    if (d.k == LK::Px) return smax(bb ? d.v - padS - padE - border : d.v, 0.0);
    // A percentage or auto inline size resolves against the parent, which is
    // not modelled: the border box is the engine's, the content box what the
    // (possibly bound) padding leaves of it.
    if (d.k == LK::Pct) return bb ? smax(SV(real + realPad) - padS - padE, 0.0) : SV(real);
    if (axis == kY) { definite = false; return real; }
    const std::string disp = cs(el, "display");
    if (disp == "inline-flex" || disp == "inline-grid") {
        throw ModelError(axis, "an auto-width " + disp + " container shrinks to its content");
    }
    const dom::Element* parent = el->parentElement();
    const std::string pd = parent ? cs(parent, "display") : std::string();
    if (pd.find("flex") != std::string::npos || pd.find("grid") != std::string::npos) return real;
    return smax(SV(real + realPad) - padS - padE, 0.0);
}

struct AxisOut { std::vector<SV> pos, size; };

// Self alignment keywords htmlayout distinguishes.
enum class Al { Start, Center, End, Stretch };
inline Al parseAlign(const std::string& v, int axis, const std::string& who) {
    if (v.empty() || v == "normal" || v == "stretch") return Al::Stretch;
    if (v == "start" || v == "flex-start" || v == "self-start" || (axis == kX && v == "left")) return Al::Start;
    if (v == "center") return Al::Center;
    if (v == "flex-end" || v == "end" || (axis == kX && v == "right")) return Al::End;
    throw ModelError(axis, who + ": alignment '" + v + "' is not modelled");
}

inline std::string childName(size_t i) { return "child " + std::to_string(i); }

// ---------------------------------------------------------------------------
// Flexbox: single line, row or column, as htmlayout's flex.cpp lays it out
// ---------------------------------------------------------------------------
inline AxisOut flexMain(Ctx& c) {
    const int ax = c.isCol ? kY : kX;
    const size_t n = c.kids.size();
    const auto& cb = c.container->layoutBox();
    const SV padS = edgeInput(c, c.container, "padding", startSide(ax), ax);
    const SV padE = edgeInput(c, c.container, "padding", endSide(ax), ax);
    bool definite = true;
    const SV mainAvail = containerContent(c, ax, padS, padE, definite);
    if (!definite) throw ModelError(ax, "a column flex container needs a definite height");
    const SV origin = SV(sideOf(cb.border, startSide(ax))) + padS;
    const SV gap = gapInput(c, ax);
    const std::string jc = cs(c.container, "justify-content");
    auto pct = [&](double p) { return mainAvail * (p / 100.0); };

    std::vector<SV> base(n), hyp(n), mn(n), mx(n), grow(n), shrink(n), mS(n), mE(n);
    std::vector<bool> hasMax(n, false);
    for (size_t i = 0; i < n; ++i) {
        const dom::Element* ch = c.kids[i];
        const std::string who = childName(i);
        double num = 0.0;
        if (auto* b = bound(c, ch, "flex-grow")) grow[i] = leafOf(c, *b, 0);
        else grow[i] = parseNumber(cs(ch, "flex-grow"), num) ? num : 0.0;
        if (auto* b = bound(c, ch, "flex-shrink")) shrink[i] = leafOf(c, *b, 0);
        else shrink[i] = parseNumber(cs(ch, "flex-shrink"), num) && num >= 0.0 ? num : 1.0;
        mS[i] = edgeInput(c, ch, "margin", startSide(ax), ax);
        mE[i] = edgeInput(c, ch, "margin", endSide(ax), ax);

        const double pb = pbOf(ch, ax);
        const bool bb = isBorderBox(ch);
        const double edges = bb ? 0.0 : pb;
        const bool content = hasContent(ch);
        const Dim spec = dimInput(c, ch, ax);
        bool definiteBasis = true;
        if (auto* b = bound(c, ch, "flex-basis")) {
            hyp[i] = leafOf(c, *b, 0) + edges;
        } else {
            const std::string raw = cs(ch, "flex-basis");
            const Len l = parseLen(raw);
            if (l.k == LK::Other) throw ModelError(ax, who + ": flex-basis '" + raw + "' is not modelled");
            if (l.k == LK::Px) hyp[i] = SV(l.v) + edges;
            else if (l.k == LK::Pct) hyp[i] = pct(l.v) + edges;
            else if (spec.k == LK::Px) hyp[i] = spec.v + edges;
            else if (spec.k == LK::Pct) hyp[i] = pct(spec.v.v) + edges;
            else {
                if (content) {
                    throw ModelError(ax, who + " has content and an auto flex-basis and " + dimName(ax) +
                                             "; its content size is not modelled");
                }
                definiteBasis = false;
                hyp[i] = pb;
                if (ax == kX && hyp[i].v > mainAvail.v) hyp[i] = mainAvail;
            }
        }
        if (definiteBasis && hyp[i].v == 0.0 && bb) hyp[i] = pb;
        base[i] = hyp[i];

        const std::string mxRaw = cs(ch, ax == kX ? "max-width" : "max-height");
        const Len mxl = parseLen(mxRaw);
        if (mxl.k == LK::Other) throw ModelError(ax, who + ": max-" + dimName(ax) + " '" + mxRaw + "' is not modelled");
        if (mxl.k != LK::Auto) {
            hasMax[i] = true;
            mx[i] = (mxl.k == LK::Px ? SV(mxl.v) : pct(mxl.v)) + edges;
        }
        const std::string mnRaw = cs(ch, ax == kX ? "min-width" : "min-height");
        const Len mnl = parseLen(mnRaw);
        if (mnl.k == LK::Other) throw ModelError(ax, who + ": min-" + dimName(ax) + " '" + mnRaw + "' is not modelled");
        mn[i] = 0.0;
        if (mnl.k != LK::Auto) {
            mn[i] = (mnl.k == LK::Px ? SV(mnl.v) : pct(mnl.v)) + edges;
        } else if (ax == kX) {
            const std::string ov = cs(ch, "overflow-x");
            if (ov.empty() || ov == "visible") {
                if (content) {
                    throw ModelError(ax, who + " has content and min-width:auto; its min-content size is not "
                                             "modelled (set min-width or overflow)");
                }
                mn[i] = pb;
                if (spec.k == LK::Px) mn[i] = smin(mn[i], spec.v + edges);
                else if (spec.k == LK::Pct) mn[i] = smin(mn[i], pct(spec.v.v) + edges);
                if (hasMax[i] && mn[i].v > mx[i].v) mn[i] = mx[i];
            }
        }
        if (mn[i].v < 0.0) mn[i] = 0.0;
        if (ax == kY && mnl.k == LK::Auto && !definiteBasis) {
            const std::string ov = cs(ch, "overflow-y");
            if ((ov.empty() || ov == "visible") && hyp[i].v > mn[i].v) {
                mn[i] = hyp[i];
                if (hasMax[i] && mn[i].v > mx[i].v) mn[i] = mx[i];
            }
        }
        if (hasMax[i] && hyp[i].v > mx[i].v) hyp[i] = mx[i];
        if (hyp[i].v < mn[i].v) hyp[i] = mn[i];
    }

    // resolveFlexibleLineLengths
    SV totalHyp = 0.0, totalMargins = 0.0;
    const SV totalGaps = n > 1 ? gap * static_cast<double>(n - 1) : SV(0.0);
    for (size_t i = 0; i < n; ++i) { totalHyp += hyp[i]; totalMargins += mS[i] + mE[i]; }
    const bool growing = (totalHyp + totalMargins + totalGaps).v < mainAvail.v;
    std::vector<SV> fin(n);
    std::vector<bool> frozen(n);
    for (size_t i = 0; i < n; ++i) {
        fin[i] = hyp[i];
        const double factor = growing ? grow[i].v : shrink[i].v;
        frozen[i] = factor == 0.0 || (growing && base[i].v > hyp[i].v) || (!growing && base[i].v < hyp[i].v);
    }
    for (size_t iter = 0; iter <= n; ++iter) {
        SV freeSpace = mainAvail - totalMargins - totalGaps;
        SV totalFactor = 0.0, totalScaled = 0.0;
        bool anyUnfrozen = false;
        for (size_t i = 0; i < n; ++i) {
            if (frozen[i]) { freeSpace -= fin[i]; continue; }
            freeSpace -= base[i];
            totalFactor += growing ? grow[i] : shrink[i];
            totalScaled += shrink[i] * base[i];
            anyUnfrozen = true;
        }
        if (!anyUnfrozen) break;
        SV used = freeSpace;
        if (totalFactor.v > 0.0 && totalFactor.v < 1.0) used = used * totalFactor;
        double violation = 0.0;
        for (size_t i = 0; i < n; ++i) {
            if (frozen[i]) continue;
            SV target = base[i];
            if (growing) {
                if (used.v > 0.0 && totalFactor.v > 0.0) target += used * (grow[i] / smax(totalFactor, 1.0));
            } else if (used.v < 0.0 && totalScaled.v > 0.0) {
                target += used * ((shrink[i] * base[i]) / totalScaled);
            }
            SV cl = target;
            if (hasMax[i] && cl.v > mx[i].v) cl = mx[i];
            if (cl.v < mn[i].v) cl = mn[i];
            if (cl.v < 0.0) cl = 0.0;
            fin[i] = cl;
            violation += cl.v - target.v;
        }
        if (violation > 1e-4) {
            for (size_t i = 0; i < n; ++i) {
                if (!frozen[i] && fin[i].v > mn[i].v - 1e-4 && fin[i].v <= mn[i].v + 1e-4) frozen[i] = true;
            }
        } else if (violation < -1e-4) {
            for (size_t i = 0; i < n; ++i) {
                if (!frozen[i] && hasMax[i] && fin[i].v >= mx[i].v - 1e-4) frozen[i] = true;
            }
        } else {
            break;
        }
    }

    // justify-content
    SV freeMain = mainAvail - totalGaps;
    for (size_t i = 0; i < n; ++i) freeMain -= fin[i] + mS[i] + mE[i];
    if (freeMain.v < 0.0) freeMain = 0.0;
    SV cursor = 0.0, g = gap;
    const double dn = static_cast<double>(n);
    if (jc == "center") cursor = freeMain * 0.5;
    else if (jc == "flex-end") cursor = freeMain;
    else if (jc == "space-between") { if (n > 1) g = gap + freeMain / (dn - 1.0); }
    else if (jc == "space-around") { const SV ig = freeMain / dn; cursor = ig * 0.5; g = gap + ig; }
    else if (jc == "space-evenly") { const SV ig = freeMain / (dn + 1.0); cursor = ig; g = gap + ig; }
    else if (!(isDefaultKw(jc) || jc == "flex-start" || jc == "start")) {
        throw ModelError(ax, "justify-content '" + jc + "' is not modelled");
    }
    AxisOut out;
    for (size_t i = 0; i < n; ++i) {
        out.pos.push_back(origin + cursor + mS[i]);
        out.size.push_back(fin[i]);
        cursor += fin[i] + mS[i] + mE[i];
        if (i + 1 < n) cursor += g;
    }
    return out;
}

inline AxisOut flexCross(Ctx& c) {
    const int ax = c.isCol ? kX : kY;
    const size_t n = c.kids.size();
    const auto& cb = c.container->layoutBox();
    const SV padS = edgeInput(c, c.container, "padding", startSide(ax), ax);
    const SV padE = edgeInput(c, c.container, "padding", endSide(ax), ax);
    bool definite = true;
    const SV contCross = containerContent(c, ax, padS, padE, definite);
    const SV origin = SV(sideOf(cb.border, startSide(ax))) + padS;
    const std::string ai = cs(c.container, "align-items");

    struct It { SV mS, mE, border; bool autoDim = false; double pb = 0; Al al = Al::Stretch; bool content = false; };
    std::vector<It> its(n);
    for (size_t i = 0; i < n; ++i) {
        const dom::Element* ch = c.kids[i];
        const std::string who = childName(i);
        It& it = its[i];
        it.mS = edgeInput(c, ch, "margin", startSide(ax), ax);
        it.mE = edgeInput(c, ch, "margin", endSide(ax), ax);
        it.pb = pbOf(ch, ax);
        it.content = hasContent(ch);
        requireDefaultMinMax(ch, ax, who);
        const std::string self = cs(ch, "align-self");
        it.al = parseAlign(self.empty() || self == "auto" ? ai : self, ax, who);
        const Dim d = dimInput(c, ch, ax);
        const double edges = isBorderBox(ch) ? 0.0 : it.pb;
        if (d.k == LK::Px) {
            it.border = d.v + edges;
        } else if (d.k == LK::Pct) {
            if (!definite) throw ModelError(ax, who + ": percentage " + dimName(ax) + " of an auto-sized container");
            it.border = contCross * (d.v.v / 100.0) + edges;
        } else {
            it.autoDim = true;
        }
        if (it.autoDim && (it.al != Al::Stretch || !definite) && it.content) {
            throw ModelError(ax, who + " has content and an auto " + dimName(ax) + "; its content size is not modelled");
        }
    }
    SV line = contCross;
    if (!definite) {
        line = 0.0;
        for (auto& it : its) line = smax(line, (it.autoDim ? SV(it.pb) : it.border) + it.mS + it.mE);
    }
    AxisOut out;
    for (size_t i = 0; i < n; ++i) {
        It& it = its[i];
        if (it.autoDim) {
            it.border = it.pb;
            if (it.al == Al::Stretch) {
                const SV s = line - it.mS - it.mE - it.pb;
                if (s.v > 0.0) it.border = s + it.pb;
                else if (it.content) throw ModelError(ax, childName(i) + " cannot stretch");
            }
        }
        const SV outer = it.border + it.mS + it.mE;
        SV p = 0.0;
        if (it.al == Al::Center) p = (line - outer) * 0.5;
        else if (it.al == Al::End) p = line - outer;
        out.pos.push_back(origin + p + it.mS);
        out.size.push_back(it.border);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Grid: fr/px tracks, row-major auto-placement, as htmlayout's grid.cpp lays it out
// ---------------------------------------------------------------------------
inline size_t gridColumnCount(Ctx& c) {
    if (auto* b = bound(c, c.container, "grid-template-columns")) return b->trackIsFr.size();
    std::vector<double> v;
    std::vector<bool> fr;
    return parseTracks(cs(c.container, "grid-template-columns"), v, fr) ? v.size() : 1;
}

inline AxisOut gridAxis(Ctx& c, int ax) {
    const size_t n = c.kids.size();
    const char* tprop = ax == kX ? "grid-template-columns" : "grid-template-rows";
    std::vector<SV> tv;
    std::vector<bool> isFr;
    if (auto* b = bound(c, c.container, tprop)) {
        isFr = b->trackIsFr;
        for (size_t t = 0; t < isFr.size(); ++t) tv.push_back(leafOf(c, *b, static_cast<int>(t)));
    } else {
        std::vector<double> vals;
        const std::string spec = cs(c.container, tprop);
        if (!parseTracks(spec, vals, isFr)) {
            throw ModelError(ax, std::string(tprop) + " '" + spec + "' is not modelled (only <n>fr / <n>px tracks)");
        }
        for (double v : vals) tv.push_back(v);
    }
    const size_t k = tv.size();
    const size_t nCols = gridColumnCount(c);

    const auto& cb = c.container->layoutBox();
    const SV padS = edgeInput(c, c.container, "padding", startSide(ax), ax);
    const SV padE = edgeInput(c, c.container, "padding", endSide(ax), ax);
    bool definite = true;
    const SV avail = containerContent(c, ax, padS, padE, definite);
    if (!definite) throw ModelError(ax, "grid rows need a definite container height");
    const SV origin = SV(sideOf(cb.border, startSide(ax))) + padS;
    SV gap = gapInput(c, ax);
    const SV gaps = k > 1 ? gap * static_cast<double>(k - 1) : SV(0.0);
    const std::string items = cs(c.container, ax == kX ? "justify-items" : "align-items");

    struct It {
        size_t track = 0; SV mS, mE; Dim dim; double pb = 0, edges = 0;
        bool content = false, doubleMargin = false; Al al = Al::Stretch;
    };
    std::vector<It> its(n);
    std::vector<SV> floors(k, 0.0);
    for (size_t i = 0; i < n; ++i) {
        const dom::Element* ch = c.kids[i];
        const std::string who = childName(i);
        It& it = its[i];
        it.track = ax == kX ? i % nCols : i / nCols;
        if (it.track >= k) throw ModelError(ax, who + " is placed in an implicit (auto) track");
        it.mS = edgeInput(c, ch, "margin", startSide(ax), ax);
        it.mE = edgeInput(c, ch, "margin", endSide(ax), ax);
        it.pb = pbOf(ch, ax);
        it.edges = isBorderBox(ch) ? 0.0 : it.pb;
        it.content = hasContent(ch);
        it.dim = dimInput(c, ch, ax);
        if (it.dim.k == LK::Pct) throw ModelError(ax, who + ": percentage " + dimName(ax) + " is not modelled");
        std::string self = cs(ch, ax == kX ? "justify-self" : "align-self");
        if (self.empty() || self == "auto" || self == "normal") self = items == "normal" ? std::string() : items;
        it.al = parseAlign(self, ax, who);
        if (ax == kY) requireDefaultMinMax(ch, ax, who);
        if (ax == kX && it.dim.k == LK::Auto && it.al == Al::Stretch) {
            // htmlayout lays an item whose height it stretches out again at its
            // border-box width without the margins, so a block-stretched item's
            // inline margins come off its width twice. The engine's stretched
            // content height decides whether that relayout ran.
            std::string aself = cs(ch, "align-self");
            const std::string aitems = cs(c.container, "align-items");
            if (aself.empty() || aself == "auto" || aself == "normal") aself = aitems == "normal" ? std::string() : aitems;
            const bool stretchesH = isDefaultKw(cs(ch, "height")) && (aself.empty() || aself == "stretch");
            const double ch0 = ch->layoutBox().contentRect.height;
            if (stretchesH && ch0 > 0.0 && ch0 <= 0.01) throw ModelError(ax, who + ": a near-zero stretched height is not modelled");
            it.doubleMargin = stretchesH && ch0 > 0.01;
        }
        if (!isFr[it.track]) continue;
        // The track's min-content floor: htmlayout's itemContentContribution for
        // columns, the item's natural outer height for rows.
        SV contrib;
        if (it.dim.k == LK::Px) contrib = it.dim.v + it.edges;
        else if (ax == kX && (cs(ch, "overflow") != "visible" || cs(ch, "overflow-x") != "visible")) contrib = it.pb;
        else if (it.content) throw ModelError(ax, who + " has content in an fr track; its min-content floor is not modelled");
        else contrib = it.pb;
        contrib = contrib + it.mS + it.mE;
        if (ax == kX) {
            const Len mnl = parseLen(cs(ch, "min-width")), mxl = parseLen(cs(ch, "max-width"));
            if (mnl.k == LK::Other || mxl.k == LK::Other) throw ModelError(ax, who + ": min/max-width is not modelled");
            if (mnl.k == LK::Px) contrib = smax(contrib, SV(mnl.v + it.edges) + it.mS + it.mE);
            if (mxl.k == LK::Px) contrib = smin(contrib, SV(mxl.v + it.edges) + it.mS + it.mE);
        }
        floors[it.track] = smax(floors[it.track], contrib);
    }

    // resolveTrackSizes for fixed and flexible tracks
    std::vector<SV> size(k, 0.0);
    SV used = gaps;
    SV totalFr = 0.0;
    for (size_t t = 0; t < k; ++t) {
        if (isFr[t]) { totalFr += tv[t]; continue; }
        size[t] = tv[t];
        used += size[t];
    }
    SV freeSpace = avail - used;
    if (freeSpace.v < 0.0) freeSpace = 0.0;
    if (totalFr.v > 0.0) {
        std::vector<bool> frozen(k, false);
        SV space = freeSpace, activeFr = totalFr;
        for (bool changed = true; changed;) {
            changed = false;
            const SV unit = activeFr.v > 0.0 ? space / activeFr : SV(0.0);
            for (size_t t = 0; t < k; ++t) {
                if (!isFr[t] || frozen[t] || (tv[t] * unit).v >= floors[t].v) continue;
                size[t] = floors[t];
                frozen[t] = true;
                space -= floors[t];
                if (space.v < 0.0) space = 0.0;
                activeFr -= tv[t];
                changed = true;
            }
        }
        const SV unit = activeFr.v > 0.0 ? space / activeFr : SV(0.0);
        for (size_t t = 0; t < k; ++t) if (isFr[t] && !frozen[t]) size[t] = tv[t] * unit;
    }

    // Content distribution (justify-content / align-content)
    const std::string dist = cs(c.container, ax == kX ? "justify-content" : "align-content");
    SV start = 0.0, between = 0.0;
    if (avail.v > 0.0) {
        SV fr = avail - gaps;
        for (const SV& s : size) fr -= s;
        const double dk = static_cast<double>(k);
        if (dist == "center") start = fr * 0.5;
        else if (dist == "end" || dist == "flex-end" || dist == "right") start = fr;
        else if (dist == "space-between" || dist == "space-around" || dist == "space-evenly") {
            if (fr.v > 0.0) {
                if (dist == "space-between") { if (k > 1) between = fr / (dk - 1.0); }
                else if (dist == "space-around") { between = fr / dk; start = between * 0.5; }
                else { between = fr / (dk + 1.0); start = between; }
            }
        } else if (!(isDefaultKw(dist) || dist == "stretch" || dist == "start" || dist == "flex-start" || dist == "left")) {
            throw ModelError(ax, std::string(ax == kX ? "justify-content '" : "align-content '") + dist + "' is not modelled");
        }
    }
    gap = gap + between;
    std::vector<SV> tpos(k + 1, start);
    for (size_t t = 0; t < k; ++t) tpos[t + 1] = tpos[t] + size[t] + (t + 1 < k ? gap : SV(0.0));

    AxisOut out;
    for (size_t i = 0; i < n; ++i) {
        It& it = its[i];
        const std::string who = childName(i);
        const SV area = size[it.track];
        SV border;
        if (it.dim.k == LK::Px) {
            border = it.dim.v + it.edges;
        } else if (it.al == Al::Stretch) {
            const SV s = area - it.mS - it.mE - it.pb;
            if (s.v > 0.0) border = s + it.pb;
            else if (it.content) throw ModelError(ax, who + " cannot stretch into its track");
            else border = it.pb;
            if (it.doubleMargin && s.v > 0.0) {
                const SV again = s - it.mS - it.mE;
                if (again.v <= 0.0) throw ModelError(ax, who + ": its margins exceed its stretched width");
                border = again + it.pb;
            }
        } else if (ax == kX || it.content) {
            throw ModelError(ax, who + ": the natural " + std::string(dimName(ax)) + " of an unstretched auto item is not modelled");
        } else {
            border = it.pb;
        }
        const SV freeA = area - border - it.mS - it.mE;
        SV off = 0.0;
        if (it.al == Al::Center) off = freeA * 0.5;
        else if (it.al == Al::End) off = freeA;
        out.pos.push_back(origin + tpos[it.track] + off + it.mS);
        out.size.push_back(border);
    }
    return out;
}

}  // namespace bro::bronze_host::diff_tape_detail::dom_layout
