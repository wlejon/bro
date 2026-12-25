#include "dom/insertion.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/shadow_root.h"
#include "dom/text_node.h"
#include "dom/xml_nodes.h"

#include <algorithm>
#include <string>
#include <vector>

namespace bro::dom {

namespace {

// Up the tree, and out of a shadow tree or a template's contents to its host.
Node* hostIncludingParent(Node* n) {
    if (Node* p = n->parentNode()) return p;
    if (n->nodeType() == NodeType::Element || n->nodeType() == NodeType::DocumentFragment) {
        if (auto* sr = dynamic_cast<ShadowRoot*>(n)) return sr->host();
        if (auto* el = dynamic_cast<Element*>(n)) return el->templateHost();
    }
    return nullptr;
}

bool hasInside(const Node* n) {
    if (!n->childNodes().empty()) return true;
    if (n->nodeType() != NodeType::Element) return n->nodeType() == NodeType::DocumentFragment;
    const auto* el = static_cast<const Element*>(n);
    return el->templateContent() || el->shadowRoot();
}

bool anyOfType(const std::vector<Node*>& kids, NodeType type, const Node* except = nullptr) {
    return std::any_of(kids.begin(), kids.end(),
                       [&](const Node* k) { return k->nodeType() == type && k != except; });
}

InsertError checkDocumentInsertion(const std::vector<Node*>& kids, Node* node, Node* child, bool replacing) {
    const Node* except = replacing ? child : nullptr;
    const auto at = child ? std::find(kids.begin(), kids.end(), child) : kids.end();
    const auto precedes = [&](NodeType t) {
        return std::any_of(kids.begin(), at, [&](const Node* k) { return k->nodeType() == t; });
    };
    // From `child` on; what is being replaced does not count.
    const auto follows = [&](NodeType t) {
        return std::any_of(at, kids.end(), [&](const Node* k) { return k->nodeType() == t && k != except; });
    };
    const auto elementFits = [&] {
        return !anyOfType(kids, NodeType::Element, except) && !follows(NodeType::DocumentType);
    };
    bool ok = true;
    switch (node->nodeType()) {
        case NodeType::DocumentFragment: {
            const auto& parts = node->childNodes();
            const auto elements = std::count_if(parts.begin(), parts.end(),
                                                [](const Node* k) { return k->nodeType() == NodeType::Element; });
            ok = elements <= 1 && !anyOfType(parts, NodeType::Text) && (elements == 0 || elementFits());
            break;
        }
        case NodeType::Element: ok = elementFits(); break;
        case NodeType::DocumentType:
            ok = !anyOfType(kids, NodeType::DocumentType, except) && !precedes(NodeType::Element);
            break;
        default: break;
    }
    return ok ? InsertError::None : InsertError::HierarchyRequest;
}

} // namespace

InsertError checkInsertion(Node* parent, Node* node, Node* child, bool replacing) {
    const NodeType into = parent->nodeType();
    if (into != NodeType::Element && into != NodeType::DocumentFragment && into != NodeType::Document)
        return InsertError::HierarchyRequest;
    if (node == parent) return InsertError::HierarchyRequest;
    if (hasInside(node)) {
        for (Node* p = parent; p; p = hostIncludingParent(p))
            if (p == node) return InsertError::HierarchyRequest;
    }
    if (child && treeParent(child) != parent) return InsertError::NotFound;
    const NodeType what = node->nodeType();
    if (what == NodeType::Document) return InsertError::HierarchyRequest;
    if (into != NodeType::Document)
        return what == NodeType::DocumentType ? InsertError::HierarchyRequest : InsertError::None;
    if (what == NodeType::Text) return InsertError::HierarchyRequest;
    return checkDocumentInsertion(parent->childNodes(), node, child, replacing);
}

void detachNode(Node* n) {
    if (Node* p = n->parentNode()) p->removeChild(n);
    else if (Document* doc = n->document()) doc->removeTopLevel(n);
}

void insertUnder(Node* parent, Node* n, Node* before) {
    detachNode(n);
    if (parent->nodeType() != NodeType::Document) {
        parent->insertBefore(n, before);
        return;
    }
    Document* doc = parent->document();
    if (n->document() != doc) doc->adoptNode(n);
    n->setTemplateCopy(false);
    doc->insertTopLevel(n, before);
}

void moveUnder(Node* parent, Node* n, Node* before) {
    Document* doc = n->document();
    if (!doc) {
        insertUnder(parent, n, before);
        return;
    }
    // Its ancestors match :focus-within before, and others after.
    Element* focused = doc->activeElement();
    if (focused == doc->body()) focused = nullptr;
    doc->markFocusAround(focused);
    doc->setMovingNode(true);
    insertUnder(parent, n, before);
    doc->setMovingNode(false);
    doc->markFocusAround(focused);
    if (n->nodeType() == NodeType::Element) static_cast<Element*>(n)->markDirty();
}

Node* siblingAfter(const Node* n) {
    const Node* p = treeParent(n);
    if (!p) return nullptr;
    const auto& kids = p->childNodes();
    const auto it = std::find(kids.begin(), kids.end(), n);
    return it == kids.end() || it + 1 == kids.end() ? nullptr : *(it + 1);
}

Node* siblingBefore(const Node* n) {
    const Node* p = treeParent(n);
    if (!p) return nullptr;
    const auto& kids = p->childNodes();
    const auto it = std::find(kids.begin(), kids.end(), n);
    return it == kids.end() || it == kids.begin() ? nullptr : *(it - 1);
}

void mergeText(TextNode* text, TextNode* next) {
    const size_t length = text->data().size();
    text->replaceData(length, 0, std::string(next->data()));
    if (Document* doc = text->document()) doc->notifyTextMerged(next, text, static_cast<int>(length));
    text->parentNode()->removeChild(next);
}

void normalizeText(Node* root) {
    const auto exclusive = [](const Node* n) { return n->nodeType() == NodeType::Text && !isCDataSection(n); };
    std::vector<Node*> parents{root};
    while (!parents.empty()) {
        Node* parent = parents.back();
        parents.pop_back();
        for (size_t i = 0; i < parent->childNodes().size();) {
            Node* child = parent->childNodes()[i];
            if (!exclusive(child)) {
                if (!child->childNodes().empty()) parents.push_back(child);
                ++i;
                continue;
            }
            auto* text = static_cast<TextNode*>(child);
            if (text->data().empty()) {
                parent->removeChild(text);
                continue;
            }
            while (i + 1 < parent->childNodes().size() && exclusive(parent->childNodes()[i + 1])) {
                auto* next = static_cast<TextNode*>(parent->childNodes()[i + 1]);
                if (next->data().empty()) parent->removeChild(next);
                else mergeText(text, next);
            }
            ++i;
        }
    }
}

} // namespace bro::dom
