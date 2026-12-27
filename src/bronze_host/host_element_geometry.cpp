// The measurable element: box metrics, scrolling, and outerHTML.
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
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_trusted_types.h"

#include "css/zoom.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "dom/offset_geometry.h"
#include "dom/shadow_root.h"
#include "dom/text_node.h"
#include "engine/engine.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/selection_geometry.h"
#include "layout/shaped_text_metrics.h"
#include "layout/svg_common.h"
#include "layout/svg_geometry.h"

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
    if (display == "none" || display == "contents" || !hostIsConnected(el)) return out;
    for (const dom::Element* p = el->layoutParent(); p; p = p->layoutParent()) {
        const auto& around = p->computedStyle();
        if (const auto d = around.find("display"); d != around.end() && d->second == "none") return out;
    }
    if (el->ns() == dom::Element::Namespace::SVG && layout::svgcommon::notRendered(el)) return out;
    // (A style without a display is an inline box's: `inline` is initial.)
    if ((display.empty() || display == "inline" || display == "ruby") && el->document() && eng->textMetrics()) {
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
    if (dom::elementClipsOverflow(html) && dom::scrollRangeOf(html, false).any()) return html;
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
        doc->scrollMotion()->start(el, dom::scrollRangeOf(el, true).clamp(static_cast<float>(left)),
                                   dom::scrollRangeOf(el, false).clamp(static_cast<float>(top)));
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
    return it != style.end() && (it->second == "inline" || it->second == "ruby");
}

// offsetWidth / offsetHeight: the border box as laid out — CSSOM's layout
// size, which no transform (its own or an ancestor's: a scaled panel)
// changes, where getBoundingClientRect shows the transformed extent. An inline
// box's is the union of its fragments; display:none's is 0.
double offsetSize(dom::Element* el, bool width) {
    if (isInlineDisplay(el)) {
        const auto inlineBox = borderBoxOf(el);
        return width ? inlineBox.width : inlineBox.height;
    }
    const auto r = borderBoxOf(el);   // 0 for display:none (no box)
    if (r.width <= 0.0f && r.height <= 0.0f) return 0.0;
    const auto& b = laidOutBox(el);
    return width ? b.fullWidth() : b.fullHeight();
}

// CSS `zoom`: the client*, offset* and scroll* numbers are in the element's
// own px, as its style sheets are, and layout's are zoomed (css/zoom.h).
// getBoundingClientRect stays in the page's px.
double zoomOf(const dom::Element* el) { return el ? htmlayout::css::totalZoom(&el->computedStyle()) : 1.0; }

// CSSOM's client*/offset*/scroll* properties are `long`, so the value a page
// reads back is truncated, not rounded. A layout that lands on 33.8 answers 33
// in every browser, and code that compares two of them (`a.clientWidth ===
// b.clientWidth`) depends on it.
Value fromCssPixels(double v, double zoom = 1.0) {
    // (Unzooming 33 * 1.1 may land a hair under 33.)
    return ev::fromDouble(static_cast<double>(satCast<int32_t>(zoom == 1.0 ? v : v / zoom + 1e-3)));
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

}  // namespace

ObservedBox observedBoxOf(dom::Element* el) {
    ObservedBox out;
    if (!el->document() || !hostEngine()) return out;
    hostEngine()->flushLayoutForRead(el->document());
    if (el->ns() == dom::Element::Namespace::SVG) {
        dom::AbsoluteRect r;
        if (layout::svgChildBoundingClientRect(el, r, hostEngine()->renderer())) {
            out.contentW = out.borderW = r.width;
            out.contentH = out.borderH = r.height;
            return out;
        }
    }
    const auto display = [](const dom::Element* e) -> std::string_view {
        const auto it = e->computedStyle().find("display");
        return it == e->computedStyle().end() ? std::string_view() : std::string_view(it->second);
    };
    const std::string_view own = display(el);
    // An inline box has no size to observe, but what is replaced has one inline too.
    static constexpr const char* kReplaced[] = {"CANVAS", "IMG", "VIDEO", "AUDIO", "IFRAME", "APPVIEW", "OBJECT", "EMBED",
                                                "SVG", "svg", "INPUT", "TEXTAREA", "SELECT", "BUTTON", "METER", "PROGRESS",
                                                "TERMINAL", "REMOTEVIEW"};
    if (own == "contents") return out;
    if ((own.empty() || own == "inline" || own == "ruby") && !el->replacedControl() &&
        std::none_of(std::begin(kReplaced), std::end(kReplaced), [&](const char* t) { return el->tagName() == t; }))
        return out;
    const dom::Element* top = el;
    for (const dom::Element* e = el; e; top = e, e = e->layoutParent())
        if (display(e) == "none") return out;
    if (top != el->document()->documentElement()) return out;
    const auto& box = el->layoutBox();
    const double zoom = zoomOf(el);
    out.contentW = box.contentRect.width / zoom;
    out.contentH = box.contentRect.height / zoom;
    out.borderW = box.fullWidth() / zoom;
    out.borderH = box.fullHeight() / zoom;
    out.padLeft = box.padding.left / zoom;
    out.padTop = box.padding.top / zoom;
    return out;
}

bool hostIsConnected(dom::Node* node) {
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

namespace {

bool styleIs(const dom::Element* el, const char* property, std::string_view value) {
    const auto& style = el->computedStyle();
    const auto it = style.find(property);
    return it != style.end() && it->second == value;
}

bool isTransformed(const dom::Element* el) {
    const auto& style = el->computedStyle();
    const auto it = style.find("transform");
    return it != style.end() && !it->second.empty() && it->second != "none";
}

// Whether a fixed box here is placed in an ancestor rather than the viewport.
bool hasFixedContainingBlock(const dom::Element* el) {
    for (const dom::Element* p = el->layoutParent(); p; p = p->layoutParent())
        if (isTransformed(p)) return true;
    return false;
}

// Whether script at `el` may be handed `p`: it is in el's tree, or in the tree
// of a host around it.
bool inSightOf(const dom::Element* el, const dom::Element* p) {
    const dom::ShadowRoot* tree = p->containingShadowRoot();
    if (!tree) return true;
    for (const dom::ShadowRoot* r = el->containingShadowRoot(); r && r->host(); r = r->host()->containingShadowRoot())
        if (r == tree) return true;
    return false;
}

dom::Element* computeOffsetParent(dom::Element* el) {
    if (!el || !hostIsConnected(el)) return nullptr;
    const std::string& tag = el->tagName();
    if (tag == "BODY" || tag == "HTML" || tag == "body" || tag == "html") return nullptr;
    hostEngine()->flushLayoutForRead(el->document());

    const auto& style = el->computedStyle();
    auto ownDisplay = style.find("display");
    if (ownDisplay != style.end() && (ownDisplay->second == "none" || ownDisplay->second == "contents")) return nullptr;
    auto posIt = style.find("position");
    if (posIt != style.end() && posIt->second == "fixed" && !hasFixedContainingBlock(el)) return nullptr;

    dom::Document* doc = el->document();
    if (!doc) return nullptr;
    dom::Element* body = doc->body();

    // Up the boxes, through the slots things are shown in.
    dom::Element* from = el;
    for (dom::Element* p = el->layoutParent(); p; from = p, p = p->layoutParent()) {
        // A shadow host's child that no slot shows has no box.
        const dom::Element* host = from->parentElement();
        if (host && host->hasShadow() && !host->shadowRoot()->assignedSlot(from)) return nullptr;
        if (p == body) return p;
        if (!inSightOf(el, p)) {
            if (styleIs(p, "display", "none")) return nullptr;
            if (styleIs(p, "position", "fixed") && !hasFixedContainingBlock(p)) return nullptr;
            continue;
        }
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
        if (styleIs(p, "transform-style", "preserve-3d")) return p;
        if (pTag == "TABLE" || pTag == "TH" || pTag == "TD" ||
            pTag == "table" || pTag == "th" || pTag == "td") {
            return p;
        }
    }
    return body ? body : nullptr;
}

// The corner of an inline box's first fragment; false for any other box.
bool firstFragmentCorner(dom::Element* el, dom::AbsolutePoint& out) {
    auto* eng = hostEngine();
    // (No display is an inline box's too; one that is replaced has no fragments.)
    if (!isInlineDisplay(el) && el->computedStyle().find("display") != el->computedStyle().end()) return false;
    if (!el->document() || !eng->textMetrics()) return false;
    const auto fragments = layout::inlineFragmentRects(el->document(), el, *eng->textMetrics());
    if (fragments.empty()) return false;
    out = {fragments.front().x, fragments.front().y};
    return true;
}

// offsetLeft and offsetTop: where layout put the border box in the offset
// parent's padding box, whatever is scrolled or transformed. Browsers count
// from the page's origin when the offset parent is a <body> that is not
// positioned.
dom::AbsolutePoint offsetPosition(dom::Element* el) {
    const dom::AbsoluteRect r = borderBoxOf(el);   // (flushes layout)
    dom::Element* op = computeOffsetParent(el);
    if (!op) {
        const auto& style = el->computedStyle();
        const auto pos = style.find("position");
        const dom::Document* doc = el->document();
        // A fixed box stays where it is while the page moves.
        if (doc && pos != style.end() && pos->second == "fixed")
            return {r.x - doc->viewportScrollX(), r.y - doc->viewportScrollY()};
        return {r.x, r.y};
    }
    dom::AbsoluteRect svg;
    if (layout::svgChildBoundingClientRect(el, svg, hostEngine()->renderer())) {
        const dom::AbsoluteRect outer = borderBoxOf(op);
        return {r.x - outer.x - op->layoutBox().border.left, r.y - outer.y - op->layoutBox().border.top};
    }
    dom::AbsolutePoint corner;
    const dom::AbsolutePoint* start = firstFragmentCorner(el, corner) ? &corner : nullptr;
    dom::Element* html = el->document()->documentElement();
    const auto& opStyle = op->computedStyle();
    const auto opPos = opStyle.find("position");
    const bool placed = opPos != opStyle.end() && !opPos->second.empty() && opPos->second != "static";
    if (html && op == el->document()->body() && !placed) {
        const dom::AbsolutePoint at = dom::offsetWithin(el, html, start);
        const auto& root = html->layoutBox();
        return {at.x + root.contentRect.x - root.padding.left, at.y + root.contentRect.y - root.padding.top};
    }
    dom::AbsolutePoint at = dom::offsetWithin(el, op, start);
    dom::AbsolutePoint opCorner;
    if (firstFragmentCorner(op, opCorner)) {
        const auto& b = op->layoutBox();
        const dom::AbsoluteFrame frame = dom::computeAbsoluteFrame(op);
        at.x -= opCorner.x + b.border.left - (frame.ox - b.padding.left);
        at.y -= opCorner.y + b.border.top - (frame.oy - b.padding.top);
    }
    return at;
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
            return fromCssPixels(box.contentRect.width + box.padding.left + box.padding.right, zoomOf(st->el)).rawBits();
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
            return fromCssPixels(box.contentRect.height + box.padding.top + box.padding.bottom, zoomOf(st->el)).rawBits();
        });
    // The border widths, which is all clientLeft/clientTop are — and 0 on an
    // inline, like everything else in this family.
    b.accessorDirect("clientLeft",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st || !st->el || isInlineDisplay(st->el)) return ev::fromDouble(0.0).rawBits();
            return fromCssPixels(laidOutBox(st->el).border.left, zoomOf(st->el)).rawBits();
        });
    b.accessorDirect("clientTop",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st || !st->el || isInlineDisplay(st->el)) return ev::fromDouble(0.0).rawBits();
            return fromCssPixels(laidOutBox(st->el).border.top, zoomOf(st->el)).rawBits();
        });
    b.accessorDirect("currentCSSZoom",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            if (st->el) hostEngine()->flushLayoutForRead(st->el->document());
            return ev::fromDouble(zoomOf(st->el)).rawBits();
        });

    b.accessorDirect("offsetWidth",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            return ev::fromDouble(st->el ? offsetSize(st->el, true) / zoomOf(st->el) : 0.0).rawBits();
        });
    b.accessorDirect("offsetHeight",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            return ev::fromDouble(st->el ? offsetSize(st->el, false) / zoomOf(st->el) : 0.0).rawBits();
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
            return ev::fromDouble(offsetPosition(st->el).x / zoomOf(st->el)).rawBits();
        });
    b.accessorDirect("offsetTop",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            if (!st->el) return ev::fromDouble(0.0).rawBits();
            return ev::fromDouble(offsetPosition(st->el).y / zoomOf(st->el)).rawBits();
        });

    b.accessorDirect("scrollWidth",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            if (!st->el || isInlineDisplay(st->el)) return ev::fromDouble(0.0).rawBits();
            const auto& box = laidOutBox(st->el);
            double clientW = box.contentRect.width + box.padding.left + box.padding.right;
            double contentW = box.naturalWidth + box.naturalLeft;
            if (auto* inp = st->el->inputControl()) {
                contentW = std::max<double>(contentW, inp->contentScrollWidth());
            }
            double scrollW = contentW + box.padding.left + box.padding.right;
            double w = std::max(scrollW, clientW);
            if (w > 0) return fromCssPixels(w, zoomOf(st->el)).rawBits();
            return fromCssPixels(borderBoxOf(st->el).width, zoomOf(st->el)).rawBits();
        });
    b.accessorDirect("scrollHeight",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            if (!st->el || isInlineDisplay(st->el)) return ev::fromDouble(0.0).rawBits();
            const auto& box = laidOutBox(st->el);
            double clientH = box.contentRect.height + box.padding.top + box.padding.bottom;
            double contentH = std::max(box.naturalHeight + box.naturalTop, box.unclampedHeight);
            if (auto* ta = st->el->textareaControl()) {
                contentH = std::max<double>(contentH, ta->contentScrollHeight());
            }
            double scrollH = contentH + box.padding.top + box.padding.bottom;
            double h = std::max(scrollH, clientH);
            // The root's is the page's, no less than the viewport.
            if (scrollsViewport(st->el))
                h = std::max<double>(h, hostEngine()->viewportMaxScrollY() + hostEngine()->contentHeight());
            if (h > 0) return fromCssPixels(h, zoomOf(st->el)).rawBits();
            return fromCssPixels(borderBoxOf(st->el).height, zoomOf(st->el)).rawBits();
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
                       return ev::fromDouble(st->el->scrollTopValue() / zoomOf(st->el));
                   }
                   return ev::fromDouble(0.0);
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   if (!st || !st->el) return ev::undefined();
                   double v = ev::toDouble(argAt(a, 0));
                   if (!scrollsViewport(st->el)) v *= zoomOf(st->el);
                   if (scrollsViewport(st->el)) {
                       scrollRootTo(static_cast<float>(v), scrollIsSmooth(ev::undefined(), nullptr));
                   } else if (scrollIsSmooth(ev::undefined(), st->el)) {
                       laidOutBox(st->el);
                       scrollElementTo(st->el, st->el->scrollLeftValue(), v, true);
                   } else {
                       // Lay out first, as for scrollLeft below. The start is
                       // the start whatever the layout: a list that goes back
                       // to it on every change of view costs none.
                       if (v > 0.0 || st->el->textareaControl()) laidOutBox(st->el);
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
                       return ev::fromDouble(st->el->scrollLeftValue() / zoomOf(st->el));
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
                   if (const double v = ev::toDouble(argAt(a, 0)) * zoomOf(st->el); scrollIsSmooth(ev::undefined(), st->el))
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
        if (!viewport) {
            top *= zoomOf(st->el);
            left *= zoomOf(st->el);
        }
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
        if (!st || !st->el || !hostIsConnected(st->el)) return ev::fromBool(false);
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
        for (const dom::Element* el = st->el; el; el = el->layoutParent()) {
            if (style(el, "display") == "none" || style(el, "-x-flow-collapse") == "collapse") return ev::fromBool(false);
            if (el != st->el && style(el, "content-visibility") == "hidden") return ev::fromBool(false);
            if (opacity && !style(el, "opacity").empty() && std::strtof(style(el, "opacity").c_str(), nullptr) == 0.0f) return ev::fromBool(false);
        }
        return ev::fromBool(true);
    });

    // ---- serializations ---------------------------------------------------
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
                   const ev::Persistent receiver(self_);
                   const std::string html = trustedSinkTextOrEmpty(argAt(a, 0), TrustedKind::Html, "Element outerHTML");
                   if (!st->el) return ev::undefined();
                   CustomChildrenReplaced custom(st->el->parentNode());
                   st->el->setOuterHTML(html);
                   custom.finish();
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
                   return ev::fromBool(hostIsConnected(st->node));
               },
               nullptr);
}

}  // namespace bro::bronze_host
