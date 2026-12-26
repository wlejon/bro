#include "dom/details_content.h"

#include "css/cascade.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_ref_adapter.h"
#include "dom/shadow_root.h"

#include <string>
#include <vector>

namespace bro::dom {

namespace {
constexpr const char* kCollapse = "-x-flow-collapse";
}

Element* detailsContentOf(const Element* details) {
    const ShadowRoot* root = details ? details->shadowRoot() : nullptr;
    if (!root || !root->options().summarySlot || root->childNodes().empty()) return nullptr;
    return static_cast<Element*>(root->childNodes().back());
}

Element* detailsOfContent(const Element* el) {
    const Node* parent = el ? el->parentNode() : nullptr;
    if (!parent || parent->nodeType() != NodeType::DocumentFragment) return nullptr;
    const auto* root = dynamic_cast<const ShadowRoot*>(parent);
    if (!root || !root->options().summarySlot || root->childNodes().back() != el) return nullptr;
    return root->host();
}

bool laysOutItems(const Element* details) {
    const auto& style = details->computedStyle();
    const auto it = style.find("display");
    return it != style.end() && (it->second == "flex" || it->second == "inline-flex" || it->second == "grid" || it->second == "inline-grid");
}

void makeDetailsContent(Element* details) {
    if (!isHtmlTag(details, "DETAILS") || details->hasShadow()) return;
    Document* doc = details->document();
    ShadowRoot* root = details->attachShadow(ShadowRoot::Mode::Closed);
    if (!root) return;
    root->options().summarySlot = true;
    root->appendChild(doc->createElement("SLOT"));
    Element* content = doc->createElement("DIV");
    content->appendChild(doc->createElement("SLOT"));
    root->appendChild(content);
    // Its children were styled without the box: their styles are not to be
    // kept on the ground that nothing about them changed.
    for (Node* n : details->childNodes()) {
        if (n->nodeType() != NodeType::Element) continue;
        auto* child = static_cast<Element*>(n);
        child->setStyleShareKey(nullptr);
        child->markDirty();
    }
}

htmlayout::css::ComputedStyle detailsContentStyle(const htmlayout::css::Cascade& cascade, Element* content,
                                                  const htmlayout::css::ComputedStyle& detailsStyle) {
    const Element* details = detailsOfContent(content);
    const htmlayout::css::Cascade::PseudoBox box{
        nullptr, {{"display", "block"}, {"content-visibility", details->hasAttribute("open") ? "visible" : "hidden"}}};
    return cascade.resolvePseudo(*ElementRefAdapter::getOrCreate(const_cast<Element*>(details)), "details-content",
                                 detailsStyle, &box);
}

void collapseDetailsContent(const Element* el, htmlayout::css::ComputedStyle& style) {
    if (detailsOfContent(el)) {
        const auto it = style.find("content-visibility");
        if (it != style.end() && it->second == "hidden") style[kCollapse] = "collapse";
        else if (const auto c = style.find(kCollapse); c != style.end()) style.erase(c);
        return;
    }
    const auto it = style.find(kCollapse);
    if (it != style.end() && detailsContentOf(el->parentElement())) style.erase(it);
}

}  // namespace bro::dom
