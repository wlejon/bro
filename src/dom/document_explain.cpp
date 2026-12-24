// Where a value comes from: Document::explainStyle, and the names a <style>'s
// sheet goes by.
#include "css/check.h"
#include "css/parser.h"
#include "dom/document.h"
#include "dom/document_internal.h"
#include "dom/element.h"
#include "dom/element_ref_adapter.h"
#include "dom/shadow_root.h"

#include <algorithm>

namespace bro::dom {

htmlayout::css::Stylesheet Document::parseStyleElement(const Element* element, const std::string& css,
                                                       const std::string* pageHtml, size_t* from) const {
    htmlayout::css::Stylesheet sheet = htmlayout::css::parse(css);
    const std::string id = element->getAttribute("id");
    sheet.file = id.empty() ? "<style>" : "<style#" + id + ">";
    if (!pageHtml || !from || pageFile_.empty()) return sheet;
    const size_t at = pageHtml->find(css, *from);
    if (at == std::string::npos) return sheet;
    sheet.file = pageFile_;
    sheet.firstLine = 1 + static_cast<uint32_t>(std::count(pageHtml->begin(), pageHtml->begin() + static_cast<ptrdiff_t>(at), '\n'));
    *from = at + css.size();
    return sheet;
}

Element* Document::styleParentOf(const Element* element) const {
    Node* parent = element->parentNode();
    if (!parent) return nullptr;
    if (auto* shadow = dynamic_cast<ShadowRoot*>(parent)) return shadow->host();
    if (parent->nodeType() != NodeType::Element) return nullptr;
    auto* el = static_cast<Element*>(parent);
    if (ShadowRoot* shadow = el->shadowRoot())
        if (Element* slot = shadow->assignedSlot(const_cast<Element*>(element))) return slot;
    return el;
}

std::vector<htmlayout::css::ExplainedDeclaration> Document::explainStyle(Element* element, const std::string& property) {
    const Element* parent = styleParentOf(element);
    return cascade_.explain(*ElementRefAdapter::getOrCreate(element), property, element->style().cssText(),
                            element->computedStyle(), parent ? &parent->computedStyle() : nullptr);
}

}  // namespace bro::dom
