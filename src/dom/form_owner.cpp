// Which tree a control is in and which form it belongs to (control_state.h).

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/shadow_root.h"

namespace bro::dom {

namespace {

Element* asElement(Node* n) {
    return n && n->nodeType() == NodeType::Element ? static_cast<Element*>(n) : nullptr;
}

Element* firstOfId(const Node* under, const std::string& id) {
    for (Node* n : under->childNodes()) {
        Element* el = asElement(n);
        if (!el) continue;
        if (el->id() == id) return el;
        if (Element* found = firstOfId(el, id)) return found;
    }
    return nullptr;
}

}  // namespace

const Node* treeRootOf(const Node* node) {
    while (node && node->parentNode()) node = node->parentNode();
    return node;
}

bool isConnected(const Node* node) {
    const Document* doc = node ? node->document() : nullptr;
    if (!doc || !doc->documentElement()) return false;
    const Node* top = treeRootOf(doc->documentElement());
    for (const Node* n = treeRootOf(node); n;) {
        if (n == top) return true;
        const auto* shadow = dynamic_cast<const ShadowRoot*>(n);
        n = shadow ? treeRootOf(shadow->host()) : nullptr;
    }
    return false;
}

Element* elementByIdNear(const Element* beside, const std::string& id) {
    if (!beside || id.empty()) return nullptr;
    const Node* root = treeRootOf(beside);
    Document* doc = beside->document();
    if (doc && doc->documentElement() && root == treeRootOf(doc->documentElement())) return doc->getElementById(id);
    if (Element* top = asElement(const_cast<Node*>(root)); top && top->id() == id) return top;
    return firstOfId(root, id);
}

Element* formOwner(const Element* el) {
    if (!el) return nullptr;
    if (el->hasAttribute("form") && isConnected(el)) {
        Element* named = elementByIdNear(el, el->getAttribute("form"));
        return isHtmlTag(named, "FORM") ? named : nullptr;
    }
    for (Element* p = el->parentElement(); p; p = p->parentElement())
        if (isHtmlTag(p, "FORM")) return p;
    return nullptr;
}

}  // namespace bro::dom
