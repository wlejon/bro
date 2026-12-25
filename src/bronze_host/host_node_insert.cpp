// Nodes going into the tree and out of it, as a script asks for it: the four
// mutators of Node, ParentNode's append / prepend / replaceChildren and
// ChildNode's before / after / replaceWith / remove (DOM §4.2.3 and on).
//
// One set of members serves elements, fragments, character data, doctypes and
// documents: each reads its receiver, a document being its documentNode().
// What may go where is dom::checkInsertion's to say, before anything moves.
//
// A mutation observer hears of each call once: a fragment's children are one
// record on the parent, and a replacement is one with both sides. Custom
// element callbacks and inserted scripts run when the tree is as it will be.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_inserted_scripts.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/insertion.h"
#include "dom/node_handle.h"
#include "dom/shadow_root.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

dom::Element* asElement(dom::Node* n) {
    return n && n->nodeType() == dom::NodeType::Element ? static_cast<dom::Element*>(n) : nullptr;
}

struct MutedNotices {
    explicit MutedNotices(dom::Document* d) : doc(d) { if (doc) doc->muteMutations(true); }
    ~MutedNotices() { if (doc) doc->muteMutations(false); }
    MutedNotices(const MutedNotices&) = delete;
    MutedNotices& operator=(const MutedNotices&) = delete;
    dom::Document* doc;
};

void removeNode(dom::Node* n) {
    if (!dom::treeParent(n)) return;
    dom::Element* el = customElementsInUse() ? asElement(n) : nullptr;
    const bool connected = el && dom::isConnected(el);
    dom::detachNode(n);
    dom::controlRemoved(n);
    if (el) onCustomElementRemoved(el, connected);
}

void notifyChildren(dom::Document* doc, dom::Node* target, const std::vector<dom::Node*>& added,
                    const std::vector<dom::Node*>& removed, dom::Node* prev, dom::Node* next) {
    dom::Document::MutationNotice notice;
    notice.target = target;
    notice.addedList = &added;
    notice.removedList = &removed;
    notice.previousSibling = prev;
    notice.nextSibling = next;
    doc->notifyMutation(notice);
}

// The callbacks and scripts of nodes just put in, which came from the document
// `from`, each still where it was put.
void entered(const std::vector<dom::Node*>& nodes, dom::Node* parent, dom::Document* from,
             JoinedCustomReactions& reactions) {
    std::vector<dom::ElementHandle> els;
    for (dom::Node* n : nodes)
        if (dom::Element* el = asElement(n)) els.emplace_back(el->document(), el);
    for (auto& h : els) {
        dom::Element* el = h.get();
        if (!el) continue;
        onCustomElementAdopted(el, from, el->document());
        onCustomElementConnected(el);
    }
    reactions.finish();
    for (auto& h : els)
        if (dom::Element* el = h.get(); el && dom::treeParent(el) == parent) runInsertedScripts(el);
}

// `node`, or a fragment's children, before `ref`; `old`, a child, goes out in
// the same change.
void insertAll(dom::Node* parent, dom::Node* node, dom::Node* ref, dom::Node* old) {
    JoinedCustomReactions reactions;
    dom::Document* doc = parent->document();
    dom::Document* from = node->document();
    const bool fragment = node->nodeType() == dom::NodeType::DocumentFragment;
    if (!fragment) removeNode(node);
    dom::Element* goes = customElementsInUse() ? asElement(old) : nullptr;
    const bool wasConnected = goes && dom::isConnected(goes);
    const std::vector<dom::Node*> kids = fragment ? node->childNodes() : std::vector<dom::Node*>{node};
    const bool observed = doc && doc->hasMutationObservers();
    dom::Node* prev = nullptr;
    if (observed) {
        if (fragment && !kids.empty()) notifyChildren(doc, node, {}, kids, nullptr, nullptr);
        const auto& now = parent->childNodes();
        prev = old ? dom::siblingBefore(old) : ref ? dom::siblingBefore(ref) : now.empty() ? nullptr : now.back();
    }
    {
        const MutedNotices muted(observed ? doc : nullptr);
        if (old) dom::detachNode(old);
        for (dom::Node* k : kids) dom::insertUnder(parent, k, ref);
    }
    if (observed && (old || !kids.empty())) {
        notifyChildren(doc, parent, kids, old ? std::vector<dom::Node*>{old} : std::vector<dom::Node*>{}, prev, ref);
    }
    if (goes) onCustomElementRemoved(goes, wasConnected);
    entered(kids, parent, from, reactions);
}

void replaceNode(dom::Node* parent, dom::Node* fresh, dom::Node* old) {
    dom::Node* ref = dom::siblingAfter(old);
    if (ref == fresh) ref = dom::siblingAfter(fresh);
    insertAll(parent, fresh, ref, fresh == old ? nullptr : old);
}

// DOM "replace all": out with every child, in with `node` (or nothing), as
// one change.
void replaceAll(dom::Node* parent, dom::Node* node) {
    dom::Document* doc = parent->document();
    if (!doc) return;
    JoinedCustomReactions reactions;
    dom::Document* from = node ? node->document() : doc;
    if (node && node->nodeType() != dom::NodeType::DocumentFragment && dom::treeParent(node) != parent) removeNode(node);
    const bool connected = customElementsInUse() && dom::isConnected(parent);
    std::vector<dom::ElementHandle> gone;
    for (dom::Node* k : parent->childNodes())
        if (dom::Element* el = asElement(k)) gone.emplace_back(doc, el);
    std::vector<dom::Node*> kids;
    if (node && node->nodeType() == dom::NodeType::DocumentFragment) kids = node->childNodes();
    else if (node) kids.push_back(node);
    if (parent->nodeType() == dom::NodeType::Document) {
        const std::vector<dom::Node*> old = parent->childNodes();
        for (dom::Node* k : old) dom::detachNode(k);
        for (dom::Node* k : kids) dom::insertUnder(parent, k, nullptr);
    } else {
        doc->replaceAllChildren(parent, [&] {
            for (dom::Node* k : kids) dom::insertUnder(parent, k, nullptr);
        });
        if (dom::Element* el = asElement(parent)) {
            el->markStructureDirty();
        } else if (auto* sr = dynamic_cast<dom::ShadowRoot*>(parent)) {
            sr->invalidateSlots();
            if (sr->host()) sr->host()->markStructureDirty();
        }
    }
    for (auto& h : gone)
        if (dom::Element* el = h.get()) onCustomElementRemoved(el, connected);
    entered(kids, parent, from, reactions);
}

// ---------------------------------------------------------------------------
// Arguments and errors
// ---------------------------------------------------------------------------

dom::Node* receiver(Value self) {
    dom::Node* n = hostAnyNodeOf(self);
    if (!n) ev::throwTypeError("Illegal invocation");
    return n;
}

dom::Node* nodeArg(std::span<const Value> a, size_t i, const char* member) {
    dom::Node* n = hostAnyNodeOf(argAt(a, i));
    if (!n) {
        ev::throwTypeError(std::string("Failed to execute '") + member + "' on 'Node': parameter " +
                           std::to_string(i + 1) + " is not of type 'Node'.");
    }
    return n;
}

// The second parameter of insertBefore: null and undefined are "last".
dom::Node* optionalNodeArg(std::span<const Value> a, size_t i, const char* member) {
    const Value v = argAt(a, i);
    return ev::isNull(v) || ev::isUndefined(v) ? nullptr : nodeArg(a, i, member);
}

void requireInsertable(dom::Node* parent, dom::Node* node, dom::Node* child, bool replacing, const char* member) {
    const dom::InsertError e = dom::checkInsertion(parent, node, child, replacing);
    if (e == dom::InsertError::None) return;
    const std::string who = std::string("Failed to execute '") + member + "' on 'Node': ";
    if (e == dom::InsertError::NotFound)
        ev::throwValue(hostMakeDomError("NotFoundError", who + "The reference node is not a child of this node."));
    ev::throwValue(hostMakeDomError("HierarchyRequestError", who + "The new child is '" + node->nodeName() +
                                                                 "', which may not be there under '" +
                                                                 parent->nodeName() + "'."));
}

// What `append(...nodes)` was given as one node (DOM "convert nodes into a
// node"): itself, a text node for a string, or a fragment of them all.
struct Converted {
    dom::Document* doc;
    dom::Node* node = nullptr;
    dom::Node* scratch = nullptr;
    // Several nodes are one call to their custom elements: finish() ends it.
    std::optional<JoinedCustomReactions> reactions;

    Converted(dom::Document* d, std::span<const Value> a) : doc(d) {
        if (a.size() == 1) {
            node = one(a[0]);
            return;
        }
        reactions.emplace();
        node = scratch = doc->createDocumentFragment();
        for (const Value& v : a) {
            dom::Node* n = one(v);
            requireInsertable(scratch, n, nullptr, false, "append");
            hostInsertNode(scratch, n, nullptr);
        }
    }
    ~Converted() {
        if (scratch && scratch->childNodes().empty()) doc->freeUnlessRetained(scratch);
    }
    void finish() { if (reactions) reactions->finish(); }
    Converted(const Converted&) = delete;
    Converted& operator=(const Converted&) = delete;

    dom::Node* one(Value v) {
        if (dom::Node* n = hostAnyNodeOf(v)) return n;
        return doc->createTextNode(hostDomString(v));
    }
};

// The nearest sibling of `n`, that way, which is not itself an argument.
dom::Node* viableSibling(dom::Node* n, std::span<const Value> a, bool after) {
    std::vector<dom::Node*> given;
    for (const Value& v : a)
        if (dom::Node* g = hostAnyNodeOf(v)) given.push_back(g);
    do {
        n = after ? dom::siblingAfter(n) : dom::siblingBefore(n);
    } while (n && std::find(given.begin(), given.end(), n) != given.end());
    return n;
}

// What passed dom::checkInsertion.
void insertValid(dom::Node* parent, dom::Node* node, dom::Node* ref) {
    if (ref == node) ref = dom::siblingAfter(node);
    if (node->nodeType() == dom::NodeType::DocumentFragment || parent->nodeType() == dom::NodeType::Document) {
        insertAll(parent, node, ref, nullptr);
        return;
    }
    if (customElementsInUse()) {
        JoinedCustomReactions reactions;
        dom::Document* from = node->document();
        removeNode(node);
        parent->insertBefore(node, ref);
        entered({node}, parent, from, reactions);
        return;
    }
    dom::detachNode(node);
    parent->insertBefore(node, ref);
    if (dom::Element* el = asElement(node)) runInsertedScripts(el);
}

void insertChecked(dom::Node* parent, dom::Node* node, dom::Node* ref, const char* member) {
    requireInsertable(parent, node, ref, false, member);
    insertValid(parent, node, ref);
}

dom::Node* firstChildOf(dom::Node* n) { return n->childNodes().empty() ? nullptr : n->childNodes().front(); }

}  // namespace

void hostInsertNode(dom::Node* parent, dom::Node* child, dom::Node* ref) {
    if (!parent || !child || dom::checkInsertion(parent, child, ref, false) != dom::InsertError::None) return;
    insertValid(parent, child, ref);
}

void hostRemoveNode(dom::Node* n) { if (n) removeNode(n); }

void hostReplaceChildren(dom::Node* parent, dom::Node* node) { if (parent) replaceAll(parent, node); }

void installNodeMutators(ObjectBuilder& b) {
    b.def("appendChild", 1, [](Value self, std::span<const Value> a) {
        dom::Node* parent = receiver(self);
        insertChecked(parent, nodeArg(a, 0, "appendChild"), nullptr, "appendChild");
        return argAt(a, 0);
    });
    b.def("insertBefore", 2, [](Value self, std::span<const Value> a) {
        dom::Node* parent = receiver(self);
        dom::Node* node = nodeArg(a, 0, "insertBefore");
        insertChecked(parent, node, optionalNodeArg(a, 1, "insertBefore"), "insertBefore");
        return argAt(a, 0);
    });
    b.def("replaceChild", 2, [](Value self, std::span<const Value> a) {
        dom::Node* parent = receiver(self);
        dom::Node* fresh = nodeArg(a, 0, "replaceChild");
        dom::Node* old = nodeArg(a, 1, "replaceChild");
        requireInsertable(parent, fresh, old, true, "replaceChild");
        replaceNode(parent, fresh, old);
        return argAt(a, 1);
    });
    b.def("removeChild", 1, [](Value self, std::span<const Value> a) {
        dom::Node* parent = receiver(self);
        dom::Node* child = nodeArg(a, 0, "removeChild");
        if (dom::treeParent(child) != parent) {
            ev::throwValue(hostMakeDomError("NotFoundError", "Failed to execute 'removeChild' on 'Node': The node to "
                                                             "be removed is not a child of this node."));
        }
        removeNode(child);
        return argAt(a, 0);
    });
}

// Arity 0, as the variadic members of the web have: a declared parameter would
// be padded, and `append()` is not `append(undefined)`.
void installParentNodeMethods(ObjectBuilder& b) {
    b.def("append", 0, [](Value self, std::span<const Value> a) {
        dom::Node* parent = receiver(self);
        if (a.empty()) return ev::undefined();
        Converted given(parent->document(), a);
        insertChecked(parent, given.node, nullptr, "append");
        given.finish();
        return ev::undefined();
    });
    b.def("prepend", 0, [](Value self, std::span<const Value> a) {
        dom::Node* parent = receiver(self);
        if (a.empty()) return ev::undefined();
        Converted given(parent->document(), a);
        insertChecked(parent, given.node, firstChildOf(parent), "prepend");
        given.finish();
        return ev::undefined();
    });
    b.def("replaceChildren", 0, [](Value self, std::span<const Value> a) {
        dom::Node* parent = receiver(self);
        if (a.empty()) {
            replaceAll(parent, nullptr);
            return ev::undefined();
        }
        Converted given(parent->document(), a);
        requireInsertable(parent, given.node, nullptr, false, "replaceChildren");
        replaceAll(parent, given.node);
        given.finish();
        return ev::undefined();
    });
}

void installChildNodeMethods(ObjectBuilder& b) {
    b.def("before", 0, [](Value self, std::span<const Value> a) {
        dom::Node* n = receiver(self);
        dom::Node* parent = dom::treeParent(n);
        if (!parent || a.empty()) return ev::undefined();
        dom::Node* prev = viableSibling(n, a, false);
        Converted given(n->document(), a);
        insertChecked(parent, given.node, prev ? dom::siblingAfter(prev) : firstChildOf(parent), "before");
        given.finish();
        return ev::undefined();
    });
    b.def("after", 0, [](Value self, std::span<const Value> a) {
        dom::Node* n = receiver(self);
        dom::Node* parent = dom::treeParent(n);
        if (!parent || a.empty()) return ev::undefined();
        dom::Node* next = viableSibling(n, a, true);
        Converted given(n->document(), a);
        insertChecked(parent, given.node, next, "after");
        given.finish();
        return ev::undefined();
    });
    b.def("replaceWith", 0, [](Value self, std::span<const Value> a) {
        dom::Node* n = receiver(self);
        dom::Node* parent = dom::treeParent(n);
        if (!parent) return ev::undefined();
        if (a.empty()) {
            removeNode(n);
            return ev::undefined();
        }
        dom::Node* next = viableSibling(n, a, true);
        Converted given(n->document(), a);
        if (dom::treeParent(n) == parent) {
            requireInsertable(parent, given.node, n, true, "replaceWith");
            replaceNode(parent, given.node, n);
        } else {
            insertChecked(parent, given.node, next, "replaceWith");
        }
        given.finish();
        return ev::undefined();
    });
    b.def("remove", 0, [](Value self, std::span<const Value>) {
        removeNode(receiver(self));
        return ev::undefined();
    });
}

}  // namespace bro::bronze_host
