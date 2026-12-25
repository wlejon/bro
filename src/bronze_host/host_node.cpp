// The tree surface every node shares, and DocumentFragment's own.
//
// Node.prototype reads the tree here: the edges, childNodes, cloneNode,
// ownerDocument. What changes the tree is host_node_insert.cpp, what asks
// about it (contains, isEqualNode, compareDocumentPosition...) is
// host_node_query.cpp, and the text of text and comment nodes is
// host_character_data.cpp.
//
// Every member reads its RECEIVER rather than closing over a node, so one
// copy serves every node of the realm.
//
// A FRAGMENT IS A PARENT THAT DISAPPEARS. `createDocumentFragment` exists to
// batch: build ten rows off-tree, insert once, lay out once. Insertion spills
// the fragment's children in its place, which is why everything that inserts
// goes through hostInsertNode rather than dom::Node::appendChild.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_node_sweep.h"

#include "engine/engine.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/node.h"
#include "dom/text_node.h"

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

// The node `offset` places along from `n` among its siblings, a document's
// children included.
dom::Node* siblingOf(dom::Node* n, int offset) {
    const dom::Node* parent = dom::treeParent(n);
    if (!parent) return nullptr;
    const std::vector<dom::Node*>& kids = parent->childNodes();
    const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(childIndexOf(kids, n)) + offset;
    return at >= 0 && at < static_cast<std::ptrdiff_t>(kids.size()) ? kids[static_cast<size_t>(at)] : nullptr;
}

std::string selectorArg(std::span<const Value> a, const char* member) {
    if (a.empty()) ev::throwTypeError(std::string("Failed to execute '") + member + "': 1 argument required.");
    std::string sel = hostDomString(a[0]);
    if (!dom::Element::isValidSelector(sel))
        ev::throwValue(hostMakeDomError("SyntaxError", "'" + sel + "' is not a valid selector"));
    return sel;
}

dom::Element* findById(const dom::Node* under, const std::string& id) {
    for (dom::Node* kid : under->childNodes()) {
        if (kid->nodeType() != dom::NodeType::Element) continue;
        auto* el = static_cast<dom::Element*>(kid);
        if (el->id() == id) return el;
        if (dom::Element* sub = findById(el, id)) return sub;
    }
    return nullptr;
}

void collectText(const dom::Node* n, std::string& out) {
    for (const dom::Node* kid : n->childNodes()) {
        if (kid->nodeType() == dom::NodeType::Text) out += static_cast<const dom::TextNode*>(kid)->data();
        else if (kid->nodeType() == dom::NodeType::Element) collectText(kid, out);
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// The tree surface every node gets
// ---------------------------------------------------------------------------

void installNodeTree(ObjectBuilder& b) {
    installNodeMutators(b);
    installNodeQueries(b);

    // cloneNode goes through the DOCUMENT's clone, not a rebuild from this
    // layer: dom::Document::cloneNode is the spec algorithm over the real node
    // storage, so a cloned <canvas> keeps its backing store and a cloned
    // <select> its live selection — neither of which survives the obvious
    // implementation of walking the tree and re-creating elements from their
    // tag names and attributes.
    b.def("cloneNode", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st) return ev::undefined();
        if (!st->node) return ev::null();
        if (st->shadowRoot) {
            return ev::throwValue(hostMakeDomError("NotSupportedError", "Failed to execute 'cloneNode' on 'Node': "
                                                                        "ShadowRoot nodes are not clonable."));
        }
        dom::Document* doc = st->node->document();
        if (!doc) return ev::null();
        bool deep = ev::toBool(argAt(a, 0));
        // What a <template> holds is no window's: a copy of it is made custom
        // when it comes into one.
        const auto* root = dynamic_cast<const dom::Element*>(dom::treeRootOf(st->node));
        const bool inert = root && root->isTemplateContent();
        dom::Node* clone = doc->cloneNode(st->node, deep);
        const ev::Persistent made(hostNodeValue(clone));
        if (!inert) onCustomElementCloned(clone);
        return made.get();
    });

    b.accessor("childNodes",
               [](Value self_, std::span<const Value>) {
                   return hostChildNodesList(hostNodeStateOfValue(self_));
               },
               nullptr);

    b.accessorDirect("parentNode",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            return (st->node ? hostNodeValue(dom::treeParent(st->node)) : ev::null()).rawBits();
        });

    b.accessorDirect("parentElement",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st || !st->node) return ev::null().rawBits();
            dom::Element* p = st->node->parentElement();
            return (p ? hostElementValue(p) : ev::null()).rawBits();
        });

    // The document's base URL (its <base href>, else its URL), for every node.
    b.accessorDirect("baseURI",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            dom::Document* doc = st && st->node ? st->node->document() : nullptr;
            return ev::fromUtf8(documentBaseUrl(doc ? doc : currentHostDocument())).rawBits();
        });

    b.accessorDirect("ownerDocument",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st || !st->node) return ev::null().rawBits();
            if (dom::Document* doc = st->node->document()) return hostDocumentObject(doc).rawBits();
            ev::GlobalValue g = ev::globalValue("document");
            return (g.found ? g.value : ev::null()).rawBits();
        });

    b.accessorDirect("firstChild",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st || !st->node) return ev::null().rawBits();
            const std::vector<dom::Node*>& kids = st->node->childNodes();
            return (kids.empty() ? ev::null() : hostNodeValue(kids.front())).rawBits();
        });
    b.accessorDirect("lastChild",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            if (!st || !st->node) return ev::null().rawBits();
            const std::vector<dom::Node*>& kids = st->node->childNodes();
            return (kids.empty() ? ev::null() : hostNodeValue(kids.back())).rawBits();
        });

    b.accessorDirect("nextSibling",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            return (st && st->node ? hostNodeValue(siblingOf(st->node, 1)) : ev::null()).rawBits();
        });
    b.accessorDirect("previousSibling",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = hostNodeStateOfValue(Value::fromRawBits(selfBits));
            return (st && st->node ? hostNodeValue(siblingOf(st->node, -1)) : ev::null()).rawBits();
        });
}

size_t childIndexOf(const std::vector<dom::Node*>& kids, const dom::Node* node) {
    static thread_local size_t last = 0;
    for (size_t i = last > 0 ? last - 1 : 0; i < kids.size() && i <= last + 1; ++i)
        if (kids[i] == node) return last = i;
    const size_t at = static_cast<size_t>(std::find(kids.begin(), kids.end(), node) - kids.begin());
    if (at < kids.size()) last = at;
    return at;
}

// ---------------------------------------------------------------------------
// DocumentFragment
// ---------------------------------------------------------------------------

// A fragment's children may be elements, so it has the element-flavoured
// views too: a UI builds rows into a fragment and then reads
// `frag.children.length` back before inserting it.
void decorateFragmentProto(ObjectBuilder& b) {
    b.accessor("nodeType", [](Value, std::span<const Value>) { return ev::fromDouble(11); }, nullptr);
    b.accessor("nodeName", [](Value, std::span<const Value>) { return ev::fromUtf8("#document-fragment"); }, nullptr);
    b.accessor("children",
               [](Value self_, std::span<const Value>) {
                   return hostChildrenCollection(hostNodeStateOfValue(self_));
               },
               nullptr);

    b.accessor("firstElementChild", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->node) return ev::null();
        for (dom::Node* n : st->node->childNodes())
            if (n->nodeType() == dom::NodeType::Element) return hostElementValue(static_cast<dom::Element*>(n));
        return ev::null();
    }, nullptr);

    b.accessor("lastElementChild", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->node) return ev::null();
        const auto& kids = st->node->childNodes();
        for (auto it = kids.rbegin(); it != kids.rend(); ++it)
            if ((*it)->nodeType() == dom::NodeType::Element) return hostElementValue(static_cast<dom::Element*>(*it));
        return ev::null();
    }, nullptr);

    b.accessor("childElementCount", [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->node) return ev::fromDouble(0);
        const auto& kids = st->node->childNodes();
        return ev::fromDouble(static_cast<double>(std::count_if(
            kids.begin(), kids.end(), [](const dom::Node* n) { return n->nodeType() == dom::NodeType::Element; })));
    }, nullptr);

    b.accessor("textContent",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   std::string out;
                   if (st && st->node) collectText(st->node, out);
                   return ev::fromUtf8(out);
               },
               // Setting it replaces the children with one text node (none
               // for ""): jQuery's buildFragment clears its fragment so, in
               // strict mode, where a missing setter throws. The children
               // are removed, not freed: script may still hold them.
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = hostNodeStateOfValue(self_);
                   const Value v = argAt(a, 0);
                   const std::string text = ev::isNull(v) || ev::isUndefined(v) ? std::string() : hostDomString(v);
                   if (!st || !st->node) return ev::undefined();
                   while (st->node && !st->node->childNodes().empty()) hostRemoveNode(st->node->childNodes().back());
                   dom::Document* doc = st->node ? st->node->document() : nullptr;
                   if (doc && !text.empty()) st->node->appendChild(doc->createTextNode(text));
                   return ev::undefined();
               });

    b.def("querySelector", 1, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        const std::string sel = selectorArg(a, "querySelector");
        if (!st || !st->node) return ev::null();
        std::vector<dom::Element*> out;
        dom::Element::querySelectorAllUnder(st->node, sel, out, /*firstOnly=*/true);
        return out.empty() ? ev::null() : hostElementValue(out[0]);
    });

    b.def("querySelectorAll", 1, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        const std::string sel = selectorArg(a, "querySelectorAll");
        std::vector<dom::Element*> out;
        if (st && st->node) dom::Element::querySelectorAllUnder(st->node, sel, out);
        return makeStaticNodeList(out);
    });

    b.def("getElementById", 1, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        const std::string id = hostDomString(argAt(a, 0));
        if (!st || !st->node || id.empty()) return ev::null();
        return hostElementValue(findById(st->node, id));
    });

    installParentNodeMethods(b);
    installMoveBefore(b);
}

Value makeFragmentValue(dom::Node* frag) {
    if (!frag) return ev::null();
    HostNodeState* st = hostNodeStateFor(frag);
    return documentFragmentHostClass().make(st, stateHandleDtor(st));
}

}  // namespace bro::bronze_host
