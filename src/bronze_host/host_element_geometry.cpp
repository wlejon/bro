// The measurable element: box metrics, scrolling, and the two serializations
// that read the rendered tree rather than the source one (innerText,
// outerHTML).
//
// Every number here is a CSSOM number, and CSSOM numbers are not the layout
// box's fields read back out. `clientWidth` is content PLUS padding and zero
// for a non-replaced inline; `scrollHeight` is the unclamped content height
// plus padding, never less than clientHeight; `scrollTop` clamps, defers, and
// fires an event. Answering `contentRect.width` and friends for all of them
// would look right on a plain <div> and be wrong for anything with padding,
// which is most of a real UI.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "dom/shadow_root.h"
#include "dom/text_node.h"
#include "engine/engine.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/selection_geometry.h"
#include "layout/shaped_text_metrics.h"

#include <algorithm>
#include <string>
#include <vector>

namespace bro::bronze_host {

std::vector<dom::AbsoluteRect> clientRectsOf(dom::Element* el) {
    std::vector<dom::AbsoluteRect> out;
    if (!el) return out;
    auto* eng = hostEngine();
    eng->flushLayoutForRead(el->document());
    const auto& style = el->computedStyle();
    auto it = style.find("display");
    const std::string display = it != style.end() ? it->second : std::string();
    // No box, no rects (CSSOM).
    if (display == "none" || display == "contents") return out;
    if (display == "inline" && el->document() && eng->textMetrics()) {
        for (const auto& f : layout::inlineFragmentRects(el->document(), el,
                                                         *eng->textMetrics())) {
            out.push_back(dom::projectRectThroughAncestors(el, f.x, f.y,
                                                           f.width, f.height));
        }
        if (!out.empty()) return out;
    }
    out.push_back(borderBoxOf(el));
    return out;
}

float viewportScrollOf(const dom::Element* el) {
    auto* eng = hostEngine();
    if (!eng || !el || !eng->document() || el->document() != eng->document()) return 0.0f;
    return eng->viewportScrollY();
}

dom::Element* rootScrollerElement() {
    auto* eng = hostEngine();
    if (!eng || !eng->document()) return nullptr;
    dom::Element* html = eng->document()->documentElement();
    if (!html) return nullptr;
    eng->flushLayoutForRead(eng->document());
    if (dom::elementClipsOverflow(html) && dom::maxScrollTopOf(html) > 0.0f) return html;
    return nullptr;
}

float rootScrollY() {
    auto* eng = hostEngine();
    if (!eng) return 0.0f;
    if (dom::Element* html = rootScrollerElement()) return html->scrollTopValue();
    return eng->viewportScrollY();
}

bool scrollIsSmooth(Value options, dom::Element* el) {
    auto* eng = hostEngine();
    if (!eng || !eng->document()) return false;
    bool smooth = false, said = false;
    if (ev::isObject(options)) {
        Value b = ev::getProperty(options, "behavior");
        if (!ev::isUndefined(b)) {
            const std::string how = ev::toUtf8(b);
            said = how == "smooth" || how == "instant";
            smooth = how == "smooth";
        }
    }
    if (!said) {
        const dom::Element* scroller = el ? el : eng->document()->documentElement();
        if (!scroller) return false;
        const auto& cs = scroller->computedStyle();
        const auto it = cs.find("scroll-behavior");
        smooth = it != cs.end() && it->second == "smooth";
    }
    return smooth && !eng->reducedMotion();
}

void scrollElementTo(dom::Element* el, double left, double top, bool smooth) {
    dom::Document* doc = el->document();
    if (smooth && doc && doc->scrollMotion()) {
        doc->scrollMotion()->start(el, std::clamp(static_cast<float>(left), 0.0f, dom::maxScrollLeftOf(el)),
                                   std::clamp(static_cast<float>(top), 0.0f, dom::maxScrollTopOf(el)));
        return;
    }
    if (top != static_cast<double>(el->scrollTopValue())) dom::setElementScrollTop(el, top);
    if (left != static_cast<double>(el->scrollLeftValue())) dom::setElementScrollLeft(el, left);
}

void scrollRootTo(float y, bool smooth) {
    auto* eng = hostEngine();
    if (!eng) return;
    if (dom::Element* html = rootScrollerElement()) {
        scrollElementTo(html, html->scrollLeftValue(), y, smooth);
        return;
    }
    if (smooth && eng->document() && eng->document()->scrollMotion()) {
        eng->flushLayoutForRead(eng->document());
        eng->document()->scrollMotion()->start(nullptr, 0.0f, std::clamp(y, 0.0f, eng->viewportMaxScrollY()));
        return;
    }
    eng->scrollViewportTo(y);
}

namespace {

// <html>'s scrollTop is the viewport's when the viewport is the root scroller
// (CSSOM View: the scrolling element of a standards-mode document).
bool scrollsViewport(dom::Element* el) {
    auto* eng = hostEngine();
    if (!eng || !el || !eng->document() || el != eng->document()->documentElement())
        return false;
    return rootScrollerElement() == nullptr;
}

const htmlayout::layout::LayoutBox& laidOutBox(dom::Element* el) {
    hostEngine()->flushLayoutForRead(el->document());
    return el->layoutBox();
}

// A non-replaced inline box has no client/scroll geometry at all — CSSOM says
// those properties are 0 for it. Reading the content rect instead reports the
// inline's text extent, so `span.clientWidth` came back non-zero and any code
// using it to decide "is this a box I can size?" got the wrong answer.
bool isInlineDisplay(dom::Element* el) {
    if (!el) return false;
    hostEngine()->flushLayoutForRead(el->document());
    const auto& style = el->computedStyle();
    auto it = style.find("display");
    return it != style.end() && it->second == "inline";
}

// offsetWidth / offsetHeight: the border box as laid out — CSSOM's layout
// size, which no transform (its own or an ancestor's: a scaled panel)
// changes, where getBoundingClientRect shows the transformed extent. An inline
// box's is the union of its fragments; display:none's is 0.
double offsetSize(dom::Element* el, bool width) {
    if (isInlineDisplay(el)) {
        const auto r = borderBoxOf(el);
        return width ? r.width : r.height;
    }
    const auto r = borderBoxOf(el);   // 0 for display:none (no box)
    if (r.width <= 0.0f && r.height <= 0.0f) return 0.0;
    const auto& b = laidOutBox(el);
    return width ? b.fullWidth() : b.fullHeight();
}

// The `width`/`height` CONTENT attributes, which <canvas> and <img> carry and
// which geometry falls back to when layout has produced no box yet —
// a canvas measured before its first frame still has to report its size.
double attrDimension(dom::Element* el, const char* name) {
    if (!el || !el->hasAttribute(name)) return 0.0;
    try { return std::stod(el->getAttribute(name)); } catch (...) { return 0.0; }
}

// CSSOM's client*/offset*/scroll* properties are `long`, so the value a page
// reads back is truncated, not rounded. A layout that lands on 33.8 answers 33
// in every browser, and code that compares two of them (`a.clientWidth ===
// b.clientWidth`) depends on it.
Value fromCssPixels(double v) {
    return ev::fromDouble(static_cast<double>(satCast<int32_t>(v)));
}

// ---------------------------------------------------------------------------
// innerText — the RENDERED text, which is the point of it
// ---------------------------------------------------------------------------
void collectInnerText(const dom::Element* el, std::string& out) {
    for (const dom::Node* child : el->childNodes()) {
        if (child->nodeType() == dom::NodeType::Text) {
            out += static_cast<const dom::TextNode*>(child)->data();
            continue;
        }
        if (child->nodeType() != dom::NodeType::Element) continue;
        const auto* childEl = static_cast<const dom::Element*>(child);
        const std::string& tag = childEl->tagName();
        if (tag == "SCRIPT" || tag == "STYLE" || tag == "script" || tag == "style")
            continue;
        const auto& style = childEl->computedStyle();
        auto dIt = style.find("display");
        std::string display = (dIt != style.end()) ? dIt->second : "inline";
        if (display == "none") continue;
        // Flow-collapsed content (a closed <details>'s body) is not rendered,
        // so it does not contribute — matching Chromium.
        auto fcIt = style.find("-x-flow-collapse");
        if (fcIt != style.end() && fcIt->second == "collapse") continue;
        const bool isBlock =
            (display == "block" || display == "list-item" || display == "table");
        if (isBlock && !out.empty() && out.back() != '\n') out += '\n';
        collectInnerText(childEl, out);
        if (isBlock && !out.empty() && out.back() != '\n') out += '\n';
    }
}

// scrollTo / scrollBy take either (x, y) or a {top, left} options object.
bool readScrollTopArg(std::span<const Value> a, double& top) {
    if (!a.empty() && ev::isObject(a[0])) {
        Value t = ev::getProperty(a[0], "top");
        if (ev::isUndefined(t)) return false;
        top = ev::toDouble(t);
        return true;
    }
    if (a.size() > 1 && !ev::isUndefined(a[1])) {
        top = ev::toDouble(a[1]);
        return true;
    }
    return false;
}

bool readScrollLeftArg(std::span<const Value> a, double& left) {
    if (!a.empty() && ev::isObject(a[0])) {
        Value l = ev::getProperty(a[0], "left");
        if (ev::isUndefined(l)) return false;
        left = ev::toDouble(l);
        return true;
    }
    if (!a.empty() && !ev::isObject(a[0]) && !ev::isUndefined(a[0])) {
        left = ev::toDouble(a[0]);
        return true;
    }
    return false;
}

bool isNodeConnected(dom::Node* node) {
    if (!node) return false;
    dom::Document* doc = node->document();
    if (!doc) return false;
    dom::Node* docEl = doc->documentElement();
    if (!docEl) return false;
    for (dom::Node* n = node; n; ) {
        if (n == docEl) return true;
        dom::Node* parent = n->parentNode();
        if (!parent) {
            if (auto* sr = dynamic_cast<dom::ShadowRoot*>(n)) {
                n = sr->host();
                continue;
            }
            return false;
        }
        n = parent;
    }
    return false;
}

dom::Element* computeOffsetParent(dom::Element* el) {
    if (!el || !isNodeConnected(el)) return nullptr;
    const std::string& tag = el->tagName();
    if (tag == "BODY" || tag == "HTML" || tag == "body" || tag == "html") return nullptr;
    if (isInlineDisplay(el)) return nullptr;

    const auto& style = el->computedStyle();
    auto posIt = style.find("position");
    if (posIt != style.end() && posIt->second == "fixed") return nullptr;

    dom::Document* doc = el->document();
    if (!doc) return nullptr;
    dom::Element* body = doc->body();

    for (dom::Element* p = el->parentElement(); p; p = p->parentElement()) {
        if (p == body) return p;
        const std::string& pTag = p->tagName();
        if (pTag == "BODY" || pTag == "body") return p;
        if (pTag == "HTML" || pTag == "html") return body ? body : nullptr;

        const auto& pStyle = p->computedStyle();
        auto dIt = pStyle.find("display");
        if (dIt != pStyle.end() && dIt->second == "none") return nullptr;

        auto pPosIt = pStyle.find("position");
        if (pPosIt != pStyle.end() && pPosIt->second != "static" && !pPosIt->second.empty()) {
            return p;
        }
        if (pTag == "TABLE" || pTag == "TH" || pTag == "TD" ||
            pTag == "table" || pTag == "th" || pTag == "td") {
            return p;
        }
    }
    return body ? body : nullptr;
}

}  // namespace

void decorateElementGeometry(ObjectBuilder& b) {
    b.def("getBoundingClientRect", 0, [](Value self_, std::span<const Value>) {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st) return ev::undefined();
        if (!st->el) return makeHostRectValue(0, 0, 0, 0);
        // Client coordinates: the root scroller's offset comes off, as it
        // does for a Range's rects and an event's clientY.
        dom::AbsoluteRect r = borderBoxOf(st->el);
        const float sy = viewportScrollOf(st->el);
        return makeHostRectValue(r.x, r.y - sy, r.width, r.height);
    });
    // One rect per box fragment: a wrapped inline answers one per line it
    // occupies (clientRectsOf), everything else its border box.
    b.def("getClientRects", 0, [](Value self_, std::span<const Value>) {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->el) return makeHostRectListValue(makeEmptyArray());
        std::vector<dom::AbsoluteRect> rects = clientRectsOf(st->el);
        const float sy = viewportScrollOf(st->el);
        return makeHostRectListValue(hostArrayOf(rects.size(), [&rects, sy](size_t i) {
            const auto& r = rects[i];
            return makeHostRectValue(r.x, r.y - sy, r.width, r.height);
        }));
    });

    b.accessorDirect("clientWidth",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            if (!st->el || isInlineDisplay(st->el)) return ev::fromDouble(0.0).rawBits();
            const auto& box = laidOutBox(st->el);
            double cw = box.contentRect.width + box.padding.left + box.padding.right;
            if (cw > 0) return fromCssPixels(cw).rawBits();
            return fromCssPixels(attrDimension(st->el, "width")).rawBits();
        });
    b.accessorDirect("clientHeight",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            if (!st->el || isInlineDisplay(st->el)) return ev::fromDouble(0.0).rawBits();
            if (dom::Document* doc = st->el->document(); doc && st->el == doc->documentElement()) {
                if (auto* eng = hostEngine()) {
                    if (auto* wh = eng->windowHosts().forDocument(doc)) return fromCssPixels(wh->boxH).rawBits();
                    if (auto* ifr = eng->iframes().forDocument(doc)) return fromCssPixels(ifr->boxH).rawBits();
                    return fromCssPixels(eng->contentHeight()).rawBits();
                }
            }
            const auto& box = laidOutBox(st->el);
            double ch = box.contentRect.height + box.padding.top + box.padding.bottom;
            if (ch > 0) return fromCssPixels(ch).rawBits();
            return fromCssPixels(attrDimension(st->el, "height")).rawBits();
        });
    // The border widths, which is all clientLeft/clientTop are — and 0 on an
    // inline, like everything else in this family.
    b.accessorDirect("clientLeft",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st || !st->el || isInlineDisplay(st->el)) return ev::fromDouble(0.0).rawBits();
            return fromCssPixels(laidOutBox(st->el).border.left).rawBits();
        });
    b.accessorDirect("clientTop",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st || !st->el || isInlineDisplay(st->el)) return ev::fromDouble(0.0).rawBits();
            return fromCssPixels(laidOutBox(st->el).border.top).rawBits();
        });

    b.accessorDirect("offsetWidth",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            return ev::fromDouble(st->el ? offsetSize(st->el, true) : 0.0).rawBits();
        });
    b.accessorDirect("offsetHeight",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            return ev::fromDouble(st->el ? offsetSize(st->el, false) : 0.0).rawBits();
        });
    b.accessorDirect("offsetParent",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st || !st->el) return ev::null().rawBits();
            dom::Element* op = computeOffsetParent(st->el);
            return (op ? hostElementValue(op) : ev::null()).rawBits();
        });
    b.accessorDirect("offsetLeft",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            if (!st->el) return ev::fromDouble(0.0).rawBits();
            dom::AbsoluteRect r = borderBoxOf(st->el);
            dom::Element* op = computeOffsetParent(st->el);
            if (!op) return ev::fromDouble(r.x).rawBits();
            dom::AbsoluteRect opRect = borderBoxOf(op);
            const auto& opBox = laidOutBox(op);
            return ev::fromDouble(r.x - opRect.x - opBox.border.left).rawBits();
        });
    b.accessorDirect("offsetTop",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            if (!st->el) return ev::fromDouble(0.0).rawBits();
            dom::AbsoluteRect r = borderBoxOf(st->el);
            dom::Element* op = computeOffsetParent(st->el);
            if (!op) return ev::fromDouble(r.y).rawBits();
            dom::AbsoluteRect opRect = borderBoxOf(op);
            const auto& opBox = laidOutBox(op);
            return ev::fromDouble(r.y - opRect.y - opBox.border.top).rawBits();
        });

    b.accessorDirect("scrollWidth",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            if (!st->el || isInlineDisplay(st->el)) return ev::fromDouble(0.0).rawBits();
            const auto& box = laidOutBox(st->el);
            double clientW = box.contentRect.width + box.padding.left + box.padding.right;
            double contentW = box.naturalWidth;
            if (auto* inp = st->el->inputControl()) {
                contentW = std::max<double>(contentW, inp->contentScrollWidth());
            }
            double scrollW = contentW + box.padding.left + box.padding.right;
            double w = std::max(scrollW, clientW);
            if (w > 0) return fromCssPixels(w).rawBits();
            return fromCssPixels(borderBoxOf(st->el).width).rawBits();
        });
    b.accessorDirect("scrollHeight",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            if (!st->el || isInlineDisplay(st->el)) return ev::fromDouble(0.0).rawBits();
            const auto& box = laidOutBox(st->el);
            double clientH = box.contentRect.height + box.padding.top + box.padding.bottom;
            double contentH = box.naturalHeight;
            if (auto* ta = st->el->textareaControl()) {
                contentH = std::max<double>(contentH, ta->contentScrollHeight());
            }
            double scrollH = contentH + box.padding.top + box.padding.bottom;
            double h = std::max(scrollH, clientH);
            if (h > 0) return fromCssPixels(h).rawBits();
            return fromCssPixels(borderBoxOf(st->el).height).rawBits();
        });

    b.accessor("scrollTop",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   if (scrollsViewport(st->el))
                       return ev::fromDouble(hostEngine()->viewportScrollY());
                   if (st->el) {
                       if (auto* ta = st->el->textareaControl())
                           return ev::fromDouble(ta->scrollY());
                       return ev::fromDouble(st->el->scrollTopValue());
                   }
                   return ev::fromDouble(0.0);
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st || !st->el) return ev::undefined();
                   const double v = ev::toDouble(argAt(a, 0));
                   if (scrollsViewport(st->el)) {
                       scrollRootTo(static_cast<float>(v), scrollIsSmooth(ev::undefined(), nullptr));
                   } else if (scrollIsSmooth(ev::undefined(), st->el)) {
                       laidOutBox(st->el);
                       scrollElementTo(st->el, st->el->scrollLeftValue(), v, true);
                   } else {
                       if (st->el->textareaControl()) laidOutBox(st->el);
                       dom::setElementScrollTop(st->el, v);
                   }
                   return ev::undefined();
               });
    // The viewport does not scroll horizontally, so <html> as the viewport's
    // stand-in has no horizontal offset of its own to report.
    b.accessor("scrollLeft",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   if (st->el) {
                       if (auto* inp = st->el->inputControl())
                           return ev::fromDouble(inp->scrollX());
                       return ev::fromDouble(st->el->scrollLeftValue());
                   }
                   return ev::fromDouble(0.0);
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st || !st->el) return ev::undefined();
                   // Lay out first (as Chromium does): the clamp needs the
                   // content's real width, and content built in this same
                   // turn has none yet.
                   laidOutBox(st->el);
                   if (const double v = ev::toDouble(argAt(a, 0)); scrollIsSmooth(ev::undefined(), st->el))
                       scrollElementTo(st->el, v, st->el->scrollTopValue(), true);
                   else
                       dom::setElementScrollLeft(st->el, v);
                   return ev::undefined();
               });

    // Both axes in one scroll: a smooth one goes the straight way there.
    const auto scroll = [](Value self_, std::span<const Value> a, bool by) {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->el) return ev::undefined();
        laidOutBox(st->el);   // the horizontal clamp needs a current width
        const bool viewport = scrollsViewport(st->el);
        const bool smooth = scrollIsSmooth(argAt(a, 0), viewport ? nullptr : st->el);
        double top = 0, left = 0;
        const bool hasTop = readScrollTopArg(a, top), hasLeft = readScrollLeftArg(a, left);
        const double atTop = viewport ? hostEngine()->viewportScrollY() : st->el->scrollTopValue();
        const double atLeft = st->el->scrollLeftValue();
        top = hasTop ? (by ? atTop + top : top) : atTop;
        left = hasLeft ? (by ? atLeft + left : left) : atLeft;
        if (viewport) {
            if (hasTop) scrollRootTo(static_cast<float>(top), smooth);
        } else if (hasTop || hasLeft) {
            scrollElementTo(st->el, left, top, smooth);
        }
        return ev::undefined();
    };
    for (const char* name : {"scrollTo", "scroll"})
        b.def(name, 2, [scroll](Value self_, std::span<const Value> a) { return scroll(self_, a, false); });
    b.def("scrollBy", 2, [scroll](Value self_, std::span<const Value> a) { return scroll(self_, a, true); });

    // Whether it is rendered; with the options, seen as well (CSSOM View).
    b.def("checkVisibility", 0, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->el || !isNodeConnected(st->el)) return ev::fromBool(false);
        hostEngine()->flushLayoutForRead(st->el->document());
        const auto style = [](const dom::Element* el, const char* name) {
            const auto& cs = el->computedStyle();
            const auto it = cs.find(name);
            return it == cs.end() ? std::string() : it->second;
        };
        const auto asked = [&](const char* name) { return !a.empty() && ev::isObject(a[0]) && ev::toBool(ev::getProperty(a[0], name)); };
        const bool opacity = asked("opacityProperty") || asked("checkOpacity");
        const bool visibility = asked("visibilityProperty") || asked("checkVisibilityCSS");
        if (style(st->el, "display") == "contents") return ev::fromBool(false);
        if (visibility && !style(st->el, "visibility").empty() && style(st->el, "visibility") != "visible") return ev::fromBool(false);
        for (const dom::Element* el = st->el; el; el = el->parentElement()) {
            if (style(el, "display") == "none" || style(el, "-x-flow-collapse") == "collapse") return ev::fromBool(false);
            if (el != st->el && style(el, "content-visibility") == "hidden") return ev::fromBool(false);
            if (opacity && !style(el, "opacity").empty() && std::strtof(style(el, "opacity").c_str(), nullptr) == 0.0f) return ev::fromBool(false);
        }
        return ev::fromBool(true);
    });

    // ---- serializations ---------------------------------------------------
    b.accessor("innerText",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   if (!st->el) return ev::fromUtf8("");
                   std::string out;
                   collectInnerText(st->el, out);
                   while (!out.empty() && out.back() == '\n') out.pop_back();
                   return ev::fromUtf8(out);
               },
               // Writing innerText is textContent with newlines kept, which is
               // what this DOM's text nodes already do.
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st || !st->el) return ev::undefined();
                   Value v = argAt(a, 0);
                   if (!ev::isObject(v)) st->el->setTextContent(hostNullableString(v));
                   return ev::undefined();
               });

    b.accessor("outerHTML",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st) return ev::undefined();
                   if (!st->el) return ev::fromUtf8("");
                   return ev::fromUtf8(st->el->outerHTML());
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st || !st->el) return ev::undefined();
                   Value v = argAt(a, 0);
                   if (ev::isObject(v)) return ev::undefined();
                   dom::Element* parent = st->el->parentElement();
                   st->el->setOuterHTML(hostNullableString(v));
                   if (parent) upgradeCustomElementsInSubtree(parent);
                   return ev::undefined();
               });

    // ---- isConnected ------------------------------------------------------
    // bro's Document is not a Node, so "in the document" means "the walk up
    // reaches documentElement" — crossing a shadow boundary to the host on the
    // way, because a node inside an attached shadow tree IS connected.
    b.accessor("isConnected",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st || !st->node) return ev::fromBool(false);
                   return ev::fromBool(isNodeConnected(st->node));
               },
               nullptr);
}

}  // namespace bro::bronze_host
