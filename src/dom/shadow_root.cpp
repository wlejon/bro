#include "dom/shadow_root.h"
#include "dom/custom_registry.h"
#include "dom/element.h"
#include "dom/document.h"
#include "dom/text_node.h"
#include "dom/comment_node.h"

#include <sstream>
#include <algorithm>
#include <cctype>

namespace bro::dom {

ShadowRoot::ShadowRoot(Element* host, Mode mode)
    : host_(host), mode_(mode) {}

// ---------------------------------------------------------------------------
// Shadow-scoped queries
// ---------------------------------------------------------------------------

static Element* findByIdSubtree(Node* node, const std::string& id) {
    if (!node || node->nodeType() != NodeType::Element) return nullptr;
    auto* elem = static_cast<Element*>(node);
    if (elem->id() == id) return elem;
    // Walk light-DOM children (same tree scope); never descends into elem->shadowRoot().
    for (Node* child : elem->childNodes()) {
        if (Element* hit = findByIdSubtree(child, id)) return hit;
    }
    return nullptr;
}

Element* ShadowRoot::getElementById(const std::string& id) {
    for (auto* child : children_) {
        if (Element* hit = findByIdSubtree(child, id)) return hit;
    }
    return nullptr;
}

Element* ShadowRoot::querySelector(const std::string& selector) {
    std::vector<Element*> results;
    Element::querySelectorAllUnder(this, selector, results, /*firstOnly=*/true);
    return results.empty() ? nullptr : results[0];
}

std::vector<Element*> ShadowRoot::querySelectorAll(const std::string& selector) {
    std::vector<Element*> results;
    Element::querySelectorAllUnder(this, selector, results);
    return results;
}

void ShadowRoot::collectElements(Node* node, const std::string& selector,
                                  std::vector<Element*>& out) const {
    if (!node || node->nodeType() != NodeType::Element) return;
    auto* elem = static_cast<Element*>(node);
    if (elem->matchesSimple(selector)) {
        out.push_back(elem);
    }
    // Walk light-DOM children in this tree scope (never crosses into nested shadowRoot()).
    for (auto* child : elem->childNodes()) {
        collectElements(child, selector, out);
    }
}

// ---------------------------------------------------------------------------
// innerHTML
// ---------------------------------------------------------------------------

std::string ShadowRoot::innerHTML() const {
    std::ostringstream oss;
    for (const auto* child : children_) {
        if (child->nodeType() == NodeType::Text) {
            auto* text = static_cast<const TextNode*>(child);
            oss << text->data();
        } else if (child->nodeType() == NodeType::Comment) {
            auto* comment = static_cast<const CommentNode*>(child);
            oss << "<!--" << comment->data() << "-->";
        } else if (child->nodeType() == NodeType::Element) {
            auto* elem = static_cast<const Element*>(child);
            oss << elem->outerHTML();
        }
    }
    return oss.str();
}

void ShadowRoot::setInnerHTML(const std::string& html, Document* doc) {
    // Clear existing children. The layout tree holds them until it is built
    // again, and the frame's drain frees what freeNode queued unless the
    // structure is dirty: so it is marked here, not left to the appends
    // below (an empty string appends nothing, and the layout read after it
    // walked freed boxes).
    const bool hadChildren = !children_.empty();
    if (doc) {
        doc->releaseChildrenPreservingElements(this);
    } else {
        for (auto* child : children_) child->setParent(nullptr);
        children_.edit().clear();
    }
    if (hadChildren && host_) host_->markStructureDirty();
    if (doc) doc->forgetShadowScope(this, /*keepAdopted=*/true);
    styleSheets_.clear();
    invalidateSlots();

    if (html.empty() || !doc) return;

    // Parse HTML via the document's parseInnerHTML mechanism.
    // We create a temporary element, parse into it, then steal its children.
    auto* temp = doc->createElement("div");
    standInForRegistry(this, temp);
    doc->parseInnerHTML(temp, html);

    // Move children from temp to shadow root
    auto kids = temp->childNodes();
    for (auto* child : kids) {
        child->setParent(nullptr);
    }
    temp->takeChildren();

    for (auto* child : kids) {
        appendChild(child);
    }
    // <style> children are registered once, here — appendChild's own notice
    // (notifyChildListChanged) already called registerStyleElements for each
    // insertion, and the styleSheetAdded flag makes this last sweep a no-op
    // unless a <style> arrived with its text after the fact. Collecting the
    // text a second time here is what used to double every shadow sheet.
    registerStyleElements(doc);

    // Free the temp element
    doc->freeNode(temp);
}

// ---------------------------------------------------------------------------
// Style encapsulation — scope CSS selectors
// ---------------------------------------------------------------------------

void ShadowRoot::addStyleSheet(const std::string& cssText) {
    styleSheets_.push_back(cssText);
}

void ShadowRoot::registerStyleElements(Document* doc) {
    std::vector<Node*> stack(children_.rbegin(), children_.rend());
    while (!stack.empty()) {
        Node* node = stack.back();
        stack.pop_back();
        if (!node || node->nodeType() != NodeType::Element) continue;
        auto* elem = static_cast<Element*>(node);
        const std::string& tag = elem->tagName();
        if (tag == "STYLE" || tag == "style") {
            if (!elem->styleSheetAdded()) {
                std::string css = elem->textContent();
                if (!css.empty()) {
                    elem->setStyleSheetAdded(true);
                    styleSheets_.push_back(css);
                }
                if (doc) doc->addShadowStylesheet(this, css, elem);
            }
            continue;
        }
        const auto& kids = elem->childNodes();
        for (auto it = kids.rbegin(); it != kids.rend(); ++it) stack.push_back(*it);
    }
}

ListenerHandle ShadowRoot::addEventListener(const std::string& type, EventCallback cb, ListenerOptions opts) {
    if (!cb) return ListenerHandle{};
    if (!nativeListeners_) nativeListeners_ = std::make_unique<NativeListenerList>();
    return nativeListeners_->add(type, std::move(cb), opts);
}

bool ShadowRoot::removeEventListener(ListenerHandle handle) {
    return nativeListeners_ && nativeListeners_->remove(handle);
}

} // namespace bro::dom
