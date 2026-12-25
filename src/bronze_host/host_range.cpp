// DOM Range implementation for bronze_host.

#include "bronze_host/host_range.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_inserted_scripts.h"
#include "bronze_host/host_trusted_types.h"

#include "dom/control_state.h"
#include "dom/node_handle.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/highlight_registry.h"
#include "dom/text_offsets.h"
#include "dom/text_node.h"
#include "dom/xml_nodes.h"
#include "layout/selection_geometry.h"
#include "layout/shaped_text_metrics.h"
#include "engine/engine.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

HostClass g_rangeClass;

namespace {

// Shared, not owned outright: the object a script holds may also be the
// document Selection's live range (getRangeAt / addRange share it), and
// either side can outlive the other.
struct HostRangeCell {
    std::shared_ptr<bro::dom::Range> range;
};

void hostRangeDtor(void* p) {
    delete static_cast<HostRangeCell*>(p);
}

// A Range method moved this range's boundaries. If it is the selection's live
// range, the selection moved: report it (and repaint).
void noteRangeMutated(bro::dom::Range* r) {
    if (!r || !r->document()) return;
    dom::HighlightRegistry::noteRangeMoved(r);
    auto* doc = r->document();
    if (auto* sel = doc->selection(); sel && sel->getRangeAt(0) == r)
        doc->fireSelectionChange();
}

HostRangeCell* hostRangeCellOf(Value v) {
    return static_cast<HostRangeCell*>(g_rangeClass.unwrap(v));
}

bro::dom::Element* nearestElementAncestor(dom::Node* node) {
    for (dom::Node* n = node; n; n = n->parentNode()) {
        if (n->nodeType() == bro::dom::NodeType::Element)
            return static_cast<bro::dom::Element*>(n);
    }
    return nullptr;
}

bool fetchGeometryDeps(const bro::dom::Range& range, bro::dom::Document*& outDoc,
                       htmlayout::layout::TextMetrics*& outMetrics,
                       float& outOffsetY) {
    auto* engine = hostEngine();
    if (!engine) return false;
    // The document of what is selected: a frame's is laid out by itself.
    outDoc = range.document() ? range.document() : engine->document();
    if (!outDoc) return false;
    outMetrics = engine->textMetrics();
    if (!outMetrics) return false;
    // A geometry read lays the document out first, as an element's does.
    engine->flushLayoutForRead(outDoc);
    // Viewport space: the document scroll comes off, the menu bar's inset
    // does NOT go on. Client coordinates start below the menu bar — that is
    // where element rects and mouse clientY already start — so adding
    // contentTop() put every range rect one menu bar too low.
    outOffsetY = outDoc == engine->document() ? -engine->viewportScrollY() : 0.0f;
    return true;
}

// The DOMException a Range mutation reports, or undefined when it succeeded.
Value throwRangeError(bro::dom::Range::Error e, const char* who) {
    using E = bro::dom::Range::Error;
    switch (e) {
    case E::None: return ev::undefined();
    case E::InvalidState:
        return ev::throwValue(hostMakeDomError("InvalidStateError",
            std::string(who) + ": the range partially selects a non-Text node"));
    case E::HierarchyRequest:
        return ev::throwValue(hostMakeDomError("HierarchyRequestError",
            std::string(who) + ": the node cannot be inserted at the range's start"));
    case E::InvalidNodeType:
        return ev::throwValue(hostMakeDomError("InvalidNodeTypeError",
            std::string(who) + ": the new parent cannot be a document, a doctype or a fragment"));
    }
    return ev::undefined();
}

Value js_range_ctor(Value, std::span<const Value>) {
    auto* r = new bro::dom::Range();
    if (auto* doc = currentHostDocument()) {  // the caller's own
        r->setDocument(doc);
        r->setStart(doc->documentNode(), 0);
    }
    return wrapOwnedRange(r);
}

[[noreturn]] void refuse(const char* name, const char* member, const std::string& why) {
    ev::throwValue(hostMakeDomError(name, std::string("Failed to execute '") + member + "' on 'Range': " + why));
}

bro::dom::Range* receiver(Value self) {
    auto* r = hostRangeOf(self);
    if (!r) ev::throwTypeError("Illegal invocation");
    return r;
}

// The node standing in for an Attr (js/attr.js), or null for anything else.
// The two hold each other, so either is there as long as the other.
dom::Node* attrStandIn(Value v) {
    if (!ev::isObject(v) || !ev::isString(ev::getProperty(v, "_local")) ||
        ev::toDouble(ev::getProperty(v, "nodeType")) != dom::kAttributeType)
        return nullptr;
    const ev::Persistent attr(v);
    if (dom::Node* made = hostNodeOf(ev::getProperty(v, "_standIn"))) return made;
    dom::Document* doc = currentHostDocument();
    if (!doc) return nullptr;
    dom::Node* n = doc->createAttrStandIn();
    const ev::Persistent wrapper(hostNodeValue(n));
    ObjectBuilder(wrapper.get()).set("_attr", attr.get());
    ObjectBuilder(attr.get()).set("_standIn", wrapper.get());
    return n;
}

// A boundary's container as the script sees it.
Value containerValue(dom::Node* n) {
    const Value v = hostNodeValue(n);
    return dom::isAttrStandIn(n) ? ev::getProperty(v, "_attr") : v;
}

dom::Node* nodeArg(std::span<const Value> a, const char* member) {
    dom::Node* n = hostAnyNodeOf(argAt(a, 0));
    if (!n) n = attrStandIn(argAt(a, 0));
    if (!n) {
        ev::throwTypeError(std::string("Failed to execute '") + member +
                           "' on 'Range': parameter 1 is not of type 'Node'.");
    }
    return n;
}

struct BoundaryArg { dom::Node* node; int offset; };

// (node, offset), the offset in bytes for character data. One past the end is
// refused, after a doctype, which holds no boundary, and after `inOtherTree`
// had its say.
BoundaryArg boundaryArg(std::span<const Value> a, const char* member, const bro::dom::Range* within = nullptr) {
    dom::Node* n = nodeArg(a, member);
    if (!hasArg(a, 1)) {
        ev::throwTypeError(std::string("Failed to execute '") + member + "' on 'Range': 2 arguments required.");
    }
    const uint32_t offset = u32At(a, 1);
    if (within && !within->sameTree(n)) refuse("WrongDocumentError", member, "the node is in another tree than the range.");
    if (n->nodeType() == dom::NodeType::DocumentType) refuse("InvalidNodeTypeError", member, "a doctype holds no boundary.");
    const std::string* data = dom::characterDataOf(n);
    const uint32_t length = data ? static_cast<uint32_t>(dom::utf16Length(*data))
                                 : static_cast<uint32_t>(n->childNodes().size());
    if (offset > length) {
        refuse("IndexSizeError", member, "the offset " + std::to_string(offset) + " is larger than the node's length (" +
                                             std::to_string(length) + ").");
    }
    return {n, dom::nodeOffsetToBytes(n, static_cast<int>(offset))};
}

// setStartBefore and the others of a node's place in its parent.
void defineBySibling(ObjectBuilder& b, const char* name, void (bro::dom::Range::*set)(dom::Node*)) {
    b.def(name, 1, [name, set](Value self_, std::span<const Value> a) -> Value {
        auto* r = receiver(self_);
        dom::Node* n = nodeArg(a, name);
        if (!dom::treeParent(n)) refuse("InvalidNodeTypeError", name, "the given node has no parent.");
        (r->*set)(n);
        noteRangeMutated(r);
        return ev::undefined();
    });
}

void refuseDoctype(const bro::dom::Range* r, const char* member) {
    if (r->containsDoctype()) refuse("HierarchyRequestError", member, "the range contains a doctype.");
}

// What a node just put in the tree owes: its elements' callbacks, for the
// place it left when that was in a document too, then their scripts.
void announceInserted(const std::vector<dom::NodeHandle<dom::Element>>& elements, bool wasConnected) {
    JoinedCustomReactions reactions;
    for (const auto& h : elements) {
        dom::Element* el = h.get();
        if (!el) continue;
        if (wasConnected) onCustomElementRemoved(el, true);
        onCustomElementConnected(el);
    }
    reactions.finish();
    for (const auto& h : elements)
        if (dom::Element* el = h.get()) runInsertedScripts(el);
}

// extractContents, its custom elements told: those that left, and the copies
// of the ones the range only partly holds.
Value extractTelling(dom::Range* r) {
    const bool connected = customElementsInUse() && dom::isConnected(r->startContainer());
    dom::Node* frag = r->extractContents();
    noteRangeMutated(r);
    const ev::Persistent made(hostNodeValue(frag));
    if (frag && customElementsInUse()) {
        JoinedCustomReactions reactions;
        for (dom::Node* kid : frag->childNodes())
            if (kid->nodeType() == dom::NodeType::Element) onCustomElementRemoved(static_cast<dom::Element*>(kid), connected);
        onCustomElementCloned(frag);
        reactions.finish();
    }
    return made.get();
}

std::vector<dom::NodeHandle<dom::Element>> elementsToInsert(dom::Node* n) {
    std::vector<dom::NodeHandle<dom::Element>> out;
    const auto add = [&out](dom::Node* k) {
        if (k->nodeType() == dom::NodeType::Element) out.emplace_back(k->document(), static_cast<dom::Element*>(k));
    };
    if (n->nodeType() == dom::NodeType::DocumentFragment) {
        for (dom::Node* k : n->childNodes()) add(k);
    } else {
        add(n);
    }
    return out;
}

bool computeCollapsedCaret(bro::dom::Document* doc,
                           bro::dom::Range* r,
                           htmlayout::layout::TextMetrics* metrics,
                           float offY,
                           double& outX, double& outY, double& outW, double& outH) {
    if (!r || !doc) return false;

    // 1. Try text boundary resolution via toTextBoundary / getCaretRect
    dom::TextNode* tn = nullptr;
    int tOff = 0;
    bro::layout::toTextBoundary(r->startContainer(), r->startOffset(), /*preferLeading=*/true, tn, tOff);
    if (!tn) {
        bro::layout::toTextBoundary(r->startContainer(), r->startOffset(), /*preferLeading=*/false, tn, tOff);
    }
    if (tn && metrics) {
        float cx = 0.0f, cy = 0.0f, ch = 0.0f;
        if (bro::layout::getCaretRect(doc, tn, tOff, *metrics, cx, cy, ch)) {
            auto* el = nearestElementAncestor(tn);
            auto pr = el ? bro::dom::projectRectThroughAncestors(el, cx, cy, 0.0f, ch)
                         : bro::dom::AbsoluteRect{cx, cy, 0.0f, ch};
            outX = pr.x;
            outY = pr.y + offY;
            outW = 0.0;
            outH = pr.height;
            return true;
        }
    }

    // 2. Fall back to nearest element layout box for non-text / empty element containers
    auto* el = nearestElementAncestor(r->startContainer());
    if (el) {
        if (auto* eng = hostEngine()) {
            eng->flushLayoutForRead(doc);
        }
        const auto& box = el->layoutBox();
        auto bbox = bro::dom::absoluteBorderBox(el);
        float ch = box.contentRect.height > 0.0f ? box.contentRect.height
                 : (bbox.height > 0.0f ? bbox.height : 16.0f);
        float cx = bbox.x + box.border.left + box.padding.left;
        float cy = bbox.y + box.border.top + box.padding.top;
        outX = cx;
        outY = cy + offY;
        outW = 0.0;
        outH = ch;
        return true;
    }

    return false;
}

// The topmost elements the range selects whole, in tree order — the ones
// whose own boxes CSSOM puts in the range's client rects.
void collectContainedElements(bro::dom::Range* r, dom::Node* n,
                              std::vector<dom::Element*>& out) {
    const auto& kids = n->childNodes();
    for (size_t i = 0; i < kids.size(); ++i) {
        dom::Node* c = kids[i];
        const int idx = static_cast<int>(i);
        if (r->comparePoint(n, idx) == 0 && r->comparePoint(n, idx + 1) == 0) {
            if (c->nodeType() == dom::NodeType::Element)
                out.push_back(static_cast<dom::Element*>(c));
            continue;
        }
        if (r->intersectsNode(c)) collectContainedElements(r, c, out);
    }
}

// Range.getClientRects() in viewport space: the border boxes of the elements
// the range selects whole (per line fragment for an inline), then the
// selected text, band per line. Not clipped to scrollers — CSSOM reports text
// scrolled out of view where it is. A range selecting no box answers its
// caret, so a collapsed or empty range still has a position.
std::vector<bro::dom::AbsoluteRect> rangeClientRects(bro::dom::Range* r) {
    std::vector<bro::dom::AbsoluteRect> out;
    bro::dom::Document* doc = nullptr;
    htmlayout::layout::TextMetrics* metrics = nullptr;
    float offY = 0.0f;
    if (!r || !r->startContainer() || !fetchGeometryDeps(*r, doc, metrics, offY)) return out;

    if (!r->collapsed()) {
        std::vector<dom::Element*> whole;
        if (dom::Node* common = r->commonAncestorContainer())
            collectContainedElements(r, common, whole);
        for (dom::Element* el : whole) {
            for (auto pr : clientRectsOf(el)) {
                pr.y += offY;
                out.push_back(pr);
            }
        }
        auto rects = bro::layout::getSelectionRects(
            doc, r->startContainer(), r->startOffset(),
            r->endContainer(), r->endOffset(), *metrics, /*clipToOverflow=*/false);
        auto* ctxEl = nearestElementAncestor(r->startContainer());
        for (const auto& rect : rects) {
            auto pr = ctxEl
                ? bro::dom::projectRectThroughAncestors(ctxEl, rect.x, rect.y, rect.width, rect.height)
                : bro::dom::AbsoluteRect{rect.x, rect.y, rect.width, rect.height};
            pr.y += offY;
            out.push_back(pr);
        }
        if (!out.empty()) return out;
    }

    double cx = 0, cy = 0, cw = 0, ch = 0;
    if (computeCollapsedCaret(doc, r, metrics, offY, cx, cy, cw, ch))
        out.push_back({static_cast<float>(cx), static_cast<float>(cy),
                       static_cast<float>(cw), static_cast<float>(ch)});
    return out;
}

void decorateRangeProto(ObjectBuilder& b) {
    // Spec constants on prototype
    b.set("START_TO_START", ev::fromDouble(0));
    b.set("START_TO_END",   ev::fromDouble(1));
    b.set("END_TO_END",     ev::fromDouble(2));
    b.set("END_TO_START",   ev::fromDouble(3));

    b.accessor("startContainer", [](Value self_, std::span<const Value>) {
        auto* r = hostRangeOf(self_);
        if (!r || !r->startContainer()) return ev::null();
        return containerValue(r->startContainer());
    }, nullptr);

    b.accessor("endContainer", [](Value self_, std::span<const Value>) {
        auto* r = hostRangeOf(self_);
        if (!r || !r->endContainer()) return ev::null();
        return containerValue(r->endContainer());
    }, nullptr);

    b.accessor("startOffset", [](Value self_, std::span<const Value>) {
        auto* r = hostRangeOf(self_);
        if (!r) return ev::fromDouble(0.0);
        return ev::fromDouble(bro::dom::nodeOffsetToUtf16(r->startContainer(), r->startOffset()));
    }, nullptr);

    b.accessor("endOffset", [](Value self_, std::span<const Value>) {
        auto* r = hostRangeOf(self_);
        if (!r) return ev::fromDouble(0.0);
        return ev::fromDouble(bro::dom::nodeOffsetToUtf16(r->endContainer(), r->endOffset()));
    }, nullptr);

    b.accessor("collapsed", [](Value self_, std::span<const Value>) {
        auto* r = hostRangeOf(self_);
        return ev::fromBool(r ? r->collapsed() : true);
    }, nullptr);

    b.accessor("commonAncestorContainer", [](Value self_, std::span<const Value>) {
        auto* r = hostRangeOf(self_);
        if (!r || !r->commonAncestorContainer()) return ev::null();
        return containerValue(r->commonAncestorContainer());
    }, nullptr);

    b.def("setStart", 2, [](Value self_, std::span<const Value> a) {
        auto* r = receiver(self_);
        const BoundaryArg at = boundaryArg(a, "setStart");
        r->setStart(at.node, at.offset);
        noteRangeMutated(r);
        return ev::undefined();
    });

    b.def("setEnd", 2, [](Value self_, std::span<const Value> a) {
        auto* r = receiver(self_);
        const BoundaryArg at = boundaryArg(a, "setEnd");
        r->setEnd(at.node, at.offset);
        noteRangeMutated(r);
        return ev::undefined();
    });

    defineBySibling(b, "setStartBefore", &bro::dom::Range::setStartBefore);
    defineBySibling(b, "setStartAfter", &bro::dom::Range::setStartAfter);
    defineBySibling(b, "setEndBefore", &bro::dom::Range::setEndBefore);
    defineBySibling(b, "setEndAfter", &bro::dom::Range::setEndAfter);
    defineBySibling(b, "selectNode", &bro::dom::Range::selectNode);

    b.def("collapse", 0, [](Value self_, std::span<const Value> a) {
        auto* r = receiver(self_);
        r->collapse(ev::toBool(argAt(a, 0)));
        noteRangeMutated(r);
        return ev::undefined();
    });

    b.def("selectNodeContents", 1, [](Value self_, std::span<const Value> a) {
        auto* r = receiver(self_);
        auto* n = nodeArg(a, "selectNodeContents");
        if (n->nodeType() == dom::NodeType::DocumentType)
            refuse("InvalidNodeTypeError", "selectNodeContents", "a doctype has no contents.");
        r->selectNodeContents(n);
        noteRangeMutated(r);
        return ev::undefined();
    });

    b.def("comparePoint", 2, [](Value self_, std::span<const Value> a) {
        auto* r = receiver(self_);
        const BoundaryArg at = boundaryArg(a, "comparePoint", r);
        return ev::fromDouble(r->comparePoint(at.node, at.offset));
    });

    b.def("isPointInRange", 2, [](Value self_, std::span<const Value> a) {
        auto* r = receiver(self_);
        if (!r->sameTree(nodeArg(a, "isPointInRange"))) return ev::fromBool(false);
        const BoundaryArg at = boundaryArg(a, "isPointInRange");
        return ev::fromBool(r->isPointInRange(at.node, at.offset));
    });

    b.def("compareBoundaryPoints", 2, [](Value self_, std::span<const Value> a) {
        auto* r = receiver(self_);
        auto* other = hostRangeOf(argAt(a, 1));
        if (!other) {
            return ev::throwTypeError("Failed to execute 'compareBoundaryPoints' on 'Range': parameter 2 is not of "
                                      "type 'Range'.");
        }
        const uint32_t how = u32At(a, 0) & 0xFFFFu;  // unsigned short
        if (how > 3) refuse("NotSupportedError", "compareBoundaryPoints", "the comparison method is not one of the four.");
        if (!r->sameTree(other->startContainer()))
            refuse("WrongDocumentError", "compareBoundaryPoints", "the two ranges are in different trees.");
        return ev::fromDouble(r->compareBoundaryPoints(static_cast<int>(how), *other));
    });

    b.def("intersectsNode", 1, [](Value self_, std::span<const Value> a) {
        auto* r = receiver(self_);
        return ev::fromBool(r->intersectsNode(nodeArg(a, "intersectsNode")));
    });

    b.def("deleteContents", 0, [](Value self_, std::span<const Value>) {
        auto* r = receiver(self_);
        if (customElementsInUse()) {
            // What goes has to be there still to be told of it.
            extractTelling(r);
        } else {
            r->deleteContents();
            noteRangeMutated(r);
        }
        return ev::undefined();
    });

    b.def("cloneContents", 0, [](Value self_, std::span<const Value>) {
        auto* r = receiver(self_);
        refuseDoctype(r, "cloneContents");
        dom::Node* clone = r->cloneContents();
        const ev::Persistent made(hostNodeValue(clone));
        onCustomElementCloned(clone);
        return made.get();
    });

    b.def("extractContents", 0, [](Value self_, std::span<const Value>) {
        auto* r = receiver(self_);
        refuseDoctype(r, "extractContents");
        return extractTelling(r);
    });

    b.def("insertNode", 1, [](Value self_, std::span<const Value> a) {
        auto* r = receiver(self_);
        auto* n = nodeArg(a, "insertNode");
        if (dom::isAttrStandIn(n)) refuse("HierarchyRequestError", "insertNode", "an attribute is no child.");
        const auto elements = elementsToInsert(n);
        const bool wasConnected = customElementsInUse() && dom::isConnected(n);
        const auto err = r->insertNode(n);
        noteRangeMutated(r);
        if (err != bro::dom::Range::Error::None) return throwRangeError(err, "insertNode");
        announceInserted(elements, wasConnected);
        return ev::undefined();
    });

    b.def("surroundContents", 1, [](Value self_, std::span<const Value> a) {
        auto* r = receiver(self_);
        auto* n = nodeArg(a, "surroundContents");
        if (dom::isAttrStandIn(n)) refuse("HierarchyRequestError", "surroundContents", "an attribute is no parent.");
        const auto elements = elementsToInsert(n);
        const bool wasConnected = customElementsInUse() && dom::isConnected(n);
        const auto err = r->surroundContents(n);
        noteRangeMutated(r);
        if (err != bro::dom::Range::Error::None) return throwRangeError(err, "surroundContents");
        announceInserted(elements, wasConnected);
        return ev::undefined();
    });

    b.def("createContextualFragment", 1, [](Value self_, std::span<const Value> a) {
        const ev::Persistent held(self_);
        const std::string html = a.empty() || ev::isUndefined(a[0])
                                     ? std::string()
                                     : trustedSinkText(a[0], TrustedKind::Html, "Range createContextualFragment");
        auto* r = hostRangeOf(held.get());
        if (!r) return ev::null();
        dom::Node* frag = r->createContextualFragment(html);
        return hostNodeValue(frag);
    });

    b.def("cloneRange", 0, [](Value self_, std::span<const Value>) {
        auto* r = hostRangeOf(self_);
        if (!r) return ev::null();
        return wrapOwnedRange(r->cloneRange());
    });

    b.def("toString", 0, [](Value self_, std::span<const Value>) {
        auto* r = hostRangeOf(self_);
        return ev::fromUtf8(r ? r->toString() : "");
    });

    b.def("detach", 0, [](Value, std::span<const Value>) {
        // Spec: no-op
        return ev::undefined();
    });

    b.def("getClientRects", 0, [](Value self_, std::span<const Value>) {
        auto* r = hostRangeOf(self_);
        if (!r) return makeHostRectListValue(makeEmptyArray());

        std::vector<bro::dom::AbsoluteRect> rects = rangeClientRects(r);
        return makeHostRectListValue(hostArrayOf(rects.size(), [&](size_t i) {
            const auto& pr = rects[i];
            return makeHostRectValue(pr.x, pr.y, pr.width, pr.height);
        }));
    });

    b.def("getBoundingClientRect", 0, [](Value self_, std::span<const Value>) {
        auto* r = hostRangeOf(self_);
        if (!r) return makeHostRectValue(0, 0, 0, 0);

        std::vector<bro::dom::AbsoluteRect> rects = rangeClientRects(r);
        if (rects.empty()) return makeHostRectValue(0, 0, 0, 0);
        // The union of the client rects (CSSOM), skipping empty ones unless
        // every one is empty — a collapsed caret is all-empty and still has a
        // position.
        bool any = false;
        float left = 0, top = 0, right = 0, bottom = 0;
        for (const auto& pr : rects) {
            if (any && (pr.width <= 0 && pr.height <= 0)) continue;
            if (!any) {
                left = pr.x; top = pr.y; right = pr.x + pr.width; bottom = pr.y + pr.height;
                any = true;
                continue;
            }
            left   = std::min(left,   pr.x);
            top    = std::min(top,    pr.y);
            right  = std::max(right,  pr.x + pr.width);
            bottom = std::max(bottom, pr.y + pr.height);
        }
        return makeHostRectValue(left, top, right - left, bottom - top);
    });
}

} // namespace

bro::dom::Range* hostRangeOf(Value v) {
    auto* cell = hostRangeCellOf(v);
    return cell ? cell->range.get() : nullptr;
}

std::shared_ptr<bro::dom::Range> hostSharedRangeOf(Value v) {
    auto* cell = hostRangeCellOf(v);
    return cell ? cell->range : nullptr;
}

Value wrapOwnedRange(bro::dom::Range* r) {
    if (!r) return ev::null();
    // The deleter unregisters from the document first (~Range would too; this
    // keeps the order explicit when the document is already gone).
    std::shared_ptr<bro::dom::Range> sp(r, [](bro::dom::Range* p) {
        p->setDocument(nullptr);
        delete p;
    });
    return wrapSharedRange(std::move(sp));
}

Value wrapSharedRange(std::shared_ptr<bro::dom::Range> r) {
    if (!r) return ev::null();
    auto* cell = new HostRangeCell{std::move(r)};
    return g_rangeClass.make(cell, hostRangeDtor);
}

void installRangeGlobals() {
    g_rangeClass.install("Range", 0, js_range_ctor, decorateRangeProto);
    g_rangeClass.setStatic("START_TO_START", ev::fromDouble(0));
    g_rangeClass.setStatic("START_TO_END",   ev::fromDouble(1));
    g_rangeClass.setStatic("END_TO_END",     ev::fromDouble(2));
    g_rangeClass.setStatic("END_TO_START",   ev::fromDouble(3));
}

} // namespace bro::bronze_host
