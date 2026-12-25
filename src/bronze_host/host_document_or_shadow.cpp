// What a document and a shadow root both have (DOM's DocumentOrShadowRoot):
// the focused element and the elements at a point, as the tree they are asked
// of may see them.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_shadow_dom.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event_dispatch.h"
#include "dom/shadow_root.h"
#include "engine/engine.h"

#include <cmath>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

dom::Element* seenFrom(dom::Element* el, dom::ShadowRoot* root) {
    dom::Node* n = dom::retargetNode(el, root);
    return n && n->nodeType() == dom::NodeType::Element ? static_cast<dom::Element*>(n) : nullptr;
}

double coordinate(std::span<const Value> a, size_t i, const char* member) {
    if (!hasArg(a, i)) ev::throwTypeError(std::string("Failed to execute '") + member + "': 2 arguments required.");
    const double v = ev::toDouble(a[i]);
    if (!std::isfinite(v))
        ev::throwTypeError(std::string("Failed to execute '") + member + "': The provided double value is non-finite.");
    return v;
}

// The element a pointer at client (x, y) would target: the same hit test the
// input pipeline runs, so elementFromPoint and a click there always agree
// (stacking order, clips, pointer-events, fixed boxes against the viewport).
// Where no box is hit, the document element answers, as on the web.
dom::Element* hitTestClientPoint(dom::Document* doc, double x, double y) {
    engine::Engine* e = hostEngine();
    if (!e || !doc || doc != e->document()) return nullptr;
    if (x < 0 || y < 0 || x >= e->contentWidth() || y >= e->contentHeight()) return nullptr;
    e->flushLayoutForRead(doc);
    dom::Element* hit = e->hitTest(static_cast<float>(x), static_cast<float>(y) + e->viewportScrollY());
    return hit ? hit : doc->documentElement();
}

}  // namespace

Value activeElementIn(dom::Document* doc, dom::ShadowRoot* root) {
    dom::Element* active = doc ? seenFrom(doc->activeElement(), root) : nullptr;
    // One focused in another tree is no shadow root's.
    if (active && root && dom::treeRootOf(active) != root) return ev::null();
    return hostElementValue(active);
}

Value elementFromPointIn(dom::Document* doc, dom::ShadowRoot* root, std::span<const Value> a) {
    const double x = coordinate(a, 0, "elementFromPoint");
    const double y = coordinate(a, 1, "elementFromPoint");
    return hostElementValue(seenFrom(hitTestClientPoint(doc, x, y), root));
}

Value elementsFromPointIn(dom::Document* doc, dom::ShadowRoot* root, std::span<const Value> a) {
    const double x = coordinate(a, 0, "elementsFromPoint");
    const double y = coordinate(a, 1, "elementsFromPoint");
    std::vector<dom::Element*> chain;
    for (dom::Element* e = hitTestClientPoint(doc, x, y); e; e = e->layoutParent()) {
        dom::Element* seen = seenFrom(e, root);
        if (seen && (chain.empty() || chain.back() != seen)) chain.push_back(seen);
    }
    return hostArrayOf(chain.size(), [&chain](size_t i) { return hostElementValue(chain[i]); });
}

}  // namespace bro::bronze_host
