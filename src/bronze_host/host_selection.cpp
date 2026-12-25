// DOM Selection implementation for bronze_host.
//
// What a script may ask of the selection is checked here (Selection API §3):
// a node outside the document is passed over in silence, a point that is none
// throws. dom::Selection takes what it is given, from the engine too.

#include "bronze_host/host_selection.h"
#include "bronze_host/host_range.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"

#include "dom/selection.h"
#include "dom/range.h"
#include "dom/document.h"
#include "dom/document_type.h"
#include "dom/node.h"
#include "dom/shadow_root.h"
#include "dom/text_offsets.h"

#include <string>
#include <unordered_map>

namespace bro::bronze_host {

HostClass g_selectionClass;

namespace {

struct HostSelectionCell {
    bro::dom::Selection* selection = nullptr;
};

void hostSelectionDtor(void* p) {
    delete static_cast<HostSelectionCell*>(p);
}

HostSelectionCell* hostSelectionCellOf(Value v) {
    return static_cast<HostSelectionCell*>(g_selectionClass.unwrap(v));
}

std::unordered_map<bro::dom::Selection*, ev::Persistent>& selectionWrappers() {
    static auto* m = new std::unordered_map<bro::dom::Selection*, ev::Persistent>();
    return *m;
}

// The JS object for each selection's live range, so getRangeAt(0) is the same
// object every call and the one addRange() was given. An entry is only reused
// while its cell still holds the selection's current range; the cached cell
// keeps that Range alive, so a stale entry can never alias a new range.
std::unordered_map<bro::dom::Selection*, ev::Persistent>& rangeWrappers() {
    static auto* m = new std::unordered_map<bro::dom::Selection*, ev::Persistent>();
    return *m;
}

Value liveRangeWrapper(bro::dom::Selection* s, std::shared_ptr<bro::dom::Range> r) {
    auto& rw = rangeWrappers();
    auto it = rw.find(s);
    if (it != rw.end()) {
        Value cached = it->second.get();
        if (!cached.isUndefined() && hostSharedRangeOf(cached) == r) return cached;
    }
    Value v = wrapSharedRange(std::move(r));
    rw[s].set(v);
    return v;
}

[[noreturn]] void refuse(const char* name, const char* member, const std::string& why) {
    ev::throwValue(hostMakeDomError(name, std::string("Failed to execute '") + member + "' on 'Selection': " + why));
}

[[noreturn]] void refuseType(const char* member, const std::string& why) {
    ev::throwTypeError(std::string("Failed to execute '") + member + "' on 'Selection': " + why);
}

dom::Node* nodeArg(std::span<const Value> a, size_t i, const char* member) {
    dom::Node* n = hostAnyNodeOf(argAt(a, i));
    if (!n) refuseType(member, "parameter " + std::to_string(i + 1) + " is not of type 'Node'.");
    return n;
}

// Whether `n` is in the selection's document, its shadow trees included.
bool inDocument(const dom::Selection* s, dom::Node* n) {
    if (!s->document()) return false;
    const dom::Node* root = s->document()->documentNode();
    while (n && n != root) {
        dom::Node* up = dom::treeParent(n);
        if (!up)
            if (auto* sr = dynamic_cast<dom::ShadowRoot*>(n)) up = sr->host();
        n = up;
    }
    return n != nullptr;
}

// The offset in argument `i` on `n`, in bytes for character data.
int offsetArg(std::span<const Value> a, size_t i, dom::Node* n, const char* member) {
    const uint32_t offset = hasArg(a, i) ? u32At(a, i) : 0;
    const std::string* data = dom::characterDataOf(n);
    const uint32_t length = data ? static_cast<uint32_t>(dom::utf16Length(*data))
                                 : static_cast<uint32_t>(n->childNodes().size());
    if (offset > length) {
        refuse("IndexSizeError", member, "the offset " + std::to_string(offset) + " is larger than the node's length (" +
                                             std::to_string(length) + ").");
    }
    return dom::nodeOffsetToBytes(n, static_cast<int>(offset));
}

void refuseDoctype(const dom::Node* n, const char* member) {
    if (n->nodeType() == dom::NodeType::DocumentType)
        refuse("InvalidNodeTypeError", member, "a doctype holds no boundary.");
}

void defineCollapse(ObjectBuilder& b, const char* name) {
    b.def(name, 1, [name](Value self_, std::span<const Value> a) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::undefined();
        if (a.empty() || ev::isUndefined(a[0]) || ev::isNull(a[0])) {
            s->removeAllRanges();
            return ev::undefined();
        }
        dom::Node* n = nodeArg(a, 0, name);
        refuseDoctype(n, name);
        const int offset = offsetArg(a, 1, n, name);
        if (inDocument(s, n)) s->collapse(n, offset);
        return ev::undefined();
    });
}

void decorateSelectionProto(ObjectBuilder& b) {
    b.accessor("anchorNode", [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        if (!s || !s->anchorNode()) return ev::null();
        return hostNodeValue(s->anchorNode());
    }, nullptr);

    b.accessor("anchorOffset", [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::fromDouble(0.0);
        return ev::fromDouble(bro::dom::nodeOffsetToUtf16(s->anchorNode(), s->anchorOffset()));
    }, nullptr);

    b.accessor("focusNode", [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        if (!s || !s->focusNode()) return ev::null();
        return hostNodeValue(s->focusNode());
    }, nullptr);

    b.accessor("focusOffset", [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::fromDouble(0.0);
        return ev::fromDouble(bro::dom::nodeOffsetToUtf16(s->focusNode(), s->focusOffset()));
    }, nullptr);

    b.accessor("isCollapsed", [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        return ev::fromBool(s ? s->isCollapsed() : true);
    }, nullptr);

    b.accessor("rangeCount", [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        return ev::fromDouble(s ? s->rangeCount() : 0.0);
    }, nullptr);

    b.accessor("type", [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        return ev::fromUtf8(s ? s->type() : "None");
    }, nullptr);

    b.accessor("direction", [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        const auto dir = s ? s->direction() : dom::Selection::None;
        return ev::fromUtf8(dir == dom::Selection::Forward    ? "forward"
                            : dir == dom::Selection::Backward ? "backward"
                                                              : "none");
    }, nullptr);

    b.def("getRangeAt", 1, [](Value self_, std::span<const Value> a) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::null();
        if (!hasArg(a, 0)) refuseType("getRangeAt", "1 argument required.");
        const uint32_t idx = u32At(a, 0);
        // The live range, not a copy: moving its boundaries (or running
        // surroundContents on it) moves the selection, as on the web.
        auto src = idx == 0 ? s->sharedRangeAt(0) : nullptr;
        if (!src) refuse("IndexSizeError", "getRangeAt", std::to_string(idx) + " is not a valid index.");
        return liveRangeWrapper(s, std::move(src));
    });

    b.def("addRange", 1, [](Value self_, std::span<const Value> a) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::undefined();
        auto r = hostSharedRangeOf(argAt(a, 0));
        if (!r) refuseType("addRange", "parameter 1 is not of type 'Range'.");
        // One range at most: with one there, another is passed over.
        if (s->rangeCount() != 0 || !r->startContainer() || !inDocument(s, r->startContainer())) return ev::undefined();
        // By reference: later changes to `r` are changes to the selection.
        s->addSharedRange(r);
        if (s->sharedRangeAt(0) == r) rangeWrappers()[s].set(a[0]);
        return ev::undefined();
    });

    b.def("removeRange", 1, [](Value self_, std::span<const Value> a) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::undefined();
        auto r = hostSharedRangeOf(argAt(a, 0));
        if (!r) refuseType("removeRange", "parameter 1 is not of type 'Range'.");
        if (s->sharedRangeAt(0) != r) refuse("NotFoundError", "removeRange", "the range is not the selection's.");
        s->removeAllRanges();
        return ev::undefined();
    });

    b.def("removeAllRanges", 0, [](Value self_, std::span<const Value>) {
        if (auto* s = hostSelectionOf(self_)) s->removeAllRanges();
        return ev::undefined();
    });

    b.def("empty", 0, [](Value self_, std::span<const Value>) {
        if (auto* s = hostSelectionOf(self_)) s->empty();
        return ev::undefined();
    });

    defineCollapse(b, "collapse");
    defineCollapse(b, "setPosition");

    b.def("collapseToStart", 0, [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::undefined();
        if (s->rangeCount() == 0) refuse("InvalidStateError", "collapseToStart", "there is no selection.");
        s->collapseToStart();
        return ev::undefined();
    });

    b.def("collapseToEnd", 0, [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::undefined();
        if (s->rangeCount() == 0) refuse("InvalidStateError", "collapseToEnd", "there is no selection.");
        s->collapseToEnd();
        return ev::undefined();
    });

    b.def("extend", 1, [](Value self_, std::span<const Value> a) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::undefined();
        dom::Node* n = nodeArg(a, 0, "extend");
        if (!inDocument(s, n)) return ev::undefined();
        if (s->rangeCount() == 0) refuse("InvalidStateError", "extend", "there is no selection to extend.");
        refuseDoctype(n, "extend");
        const int offset = offsetArg(a, 1, n, "extend");
        // From one tree into another (a shadow tree's) there is no range.
        if (s->getRangeAt(0)->sameTree(n)) s->extend(n, offset);
        else s->collapse(n, offset);
        return ev::undefined();
    });

    b.def("modify", 3, [](Value self_, std::span<const Value> a) {
        auto* s = hostSelectionOf(self_);
        auto* eng = hostEngine();
        if (!s || !eng || a.size() < 3 || !s->document()) return ev::undefined();
        eng->modifySelection(s->document(), ev::toUtf8(a[0]), ev::toUtf8(a[1]), ev::toUtf8(a[2]));
        return ev::undefined();
    });

    b.def("selectAllChildren", 1, [](Value self_, std::span<const Value> a) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::undefined();
        dom::Node* n = nodeArg(a, 0, "selectAllChildren");
        refuseDoctype(n, "selectAllChildren");
        // (Of a text node, which has none, nothing.)
        if (inDocument(s, n)) s->setRange(n, 0, n, static_cast<int>(n->childNodes().size()));
        return ev::undefined();
    });

    b.def("setBaseAndExtent", 4, [](Value self_, std::span<const Value> a) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::undefined();
        if (!hasArg(a, 1) || !hasArg(a, 3)) refuseType("setBaseAndExtent", "4 arguments required.");
        dom::Node* anchor = nodeArg(a, 0, "setBaseAndExtent");
        dom::Node* focus = nodeArg(a, 2, "setBaseAndExtent");
        refuseDoctype(anchor, "setBaseAndExtent");
        refuseDoctype(focus, "setBaseAndExtent");
        const int anchorOff = offsetArg(a, 1, anchor, "setBaseAndExtent");
        const int focusOff = offsetArg(a, 3, focus, "setBaseAndExtent");
        if (!inDocument(s, anchor) || !inDocument(s, focus)) return ev::undefined();

        bro::dom::Range probe;
        probe.setStart(anchor, anchorOff);
        probe.setEnd(anchor, anchorOff);
        const bool backward = probe.comparePoint(focus, focusOff) < 0;
        if (backward) {
            s->setRange(focus, focusOff, anchor, anchorOff, bro::dom::Selection::Backward);
        } else {
            s->setRange(anchor, anchorOff, focus, focusOff, bro::dom::Selection::Forward);
        }
        return ev::undefined();
    });

    // The range's own deleteContents, which tells custom elements and the
    // selection.
    b.def("deleteFromDocument", 0, [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        if (!s || s->rangeCount() == 0) return ev::undefined();
        const ev::Persistent range(liveRangeWrapper(s, s->sharedRangeAt(0)));
        const ev::Persistent del(ev::getProperty(range.get(), "deleteContents"));
        if (!ev::isFunction(del.get())) return ev::undefined();
        ev::CallResult r = ev::call(del.get(), range.get(), {});
        if (r.thrown) ev::throwValue(r.value);
        return ev::undefined();
    });

    b.def("containsNode", 1, [](Value self_, std::span<const Value> a) {
        auto* s = hostSelectionOf(self_);
        if (!s) return ev::fromBool(false);
        dom::Node* n = nodeArg(a, 0, "containsNode");
        const bool partial = a.size() > 1 && ev::toBool(a[1]);
        return ev::fromBool(inDocument(s, n) && s->containsNode(n, partial));
    });

    b.def("toString", 0, [](Value self_, std::span<const Value>) {
        auto* s = hostSelectionOf(self_);
        return ev::fromUtf8(s ? s->toString() : "");
    });
}

} // namespace

bro::dom::Selection* hostSelectionOf(Value v) {
    auto* cell = hostSelectionCellOf(v);
    return cell ? cell->selection : nullptr;
}

Value wrapSelection(bro::dom::Selection* s) {
    if (!s) return ev::null();
    auto& sw = selectionWrappers();
    auto it = sw.find(s);
    if (it != sw.end() && !it->second.get().isUndefined()) {
        return it->second.get();
    }
    auto* cell = new HostSelectionCell{s};
    Value v = g_selectionClass.make(cell, hostSelectionDtor);
    sw[s].set(v);
    return v;
}

void clearHostSelection(bro::dom::Selection* s) {
    if (!s) return;
    auto& sw = selectionWrappers();
    if (auto it = sw.find(s); it != sw.end()) {
        if (auto* cell = hostSelectionCellOf(it->second.get())) {
            cell->selection = nullptr;
        }
        sw.erase(it);
    }
    rangeWrappers().erase(s);
}

void installSelectionGlobals() {
    g_selectionClass.install(
        "Selection", 0,
        [](Value, std::span<const Value>) {
            return ev::throwTypeError("Illegal constructor");
        },
        decorateSelectionProto);
}

} // namespace bro::bronze_host
