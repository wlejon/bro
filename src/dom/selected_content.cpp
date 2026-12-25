#include "dom/selected_content.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/node_handle.h"

#include <string_view>

namespace bro::dom {

namespace {

bool s_inUse = false;
SelectednessHook s_hook = nullptr;

void collect(const Node* under, std::string_view tag, bool nested, std::vector<Element*>& out) {
    for (Node* n : under->childNodes()) {
        if (n->nodeType() != NodeType::Element) continue;
        auto* el = static_cast<Element*>(n);
        const bool found = isHtmlTag(el, tag);
        if (found) out.push_back(el);
        if (!found || nested) collect(el, tag, nested, out);
    }
}

}  // namespace

bool selectedContentInUse() { return s_inUse; }
void noteSelectedContentElement() { s_inUse = true; }

Element* selectShownBy(const Element* content) {
    if (!isHtmlTag(content, "SELECTEDCONTENT")) return nullptr;
    Element* select = nullptr;
    for (Element* p = content->parentElement(); p; p = p->parentElement()) {
        if (isHtmlTag(p, "OPTION") || isHtmlTag(p, "SELECTEDCONTENT")) return nullptr;
        if (!isHtmlTag(p, "SELECT")) continue;
        if (select) return nullptr;
        select = p;
    }
    return select;
}

std::vector<Element*> selectedContentsOf(const Element* select) {
    std::vector<Element*> out;
    if (!s_inUse || !select) return out;
    collect(select, "SELECTEDCONTENT", false, out);
    std::erase_if(out, [select](const Element* c) { return selectShownBy(c) != select; });
    return out;
}

void setSelectednessHook(SelectednessHook hook) { s_hook = hook; }

void tellSelectedness(Element* select, SelectednessNews news) {
    if (s_inUse && s_hook && select) s_hook(select, news);
}

void fillSelectedContents(Document* doc) {
    if (!s_inUse || !s_hook || !doc || !doc->documentElement()) return;
    std::vector<Element*> selects;
    collect(doc->documentElement(), "SELECT", true, selects);
    std::vector<ElementHandle> handles;
    for (Element* s : selects) handles.emplace_back(doc, s);
    for (const ElementHandle& h : handles) tellSelectedness(h.get(), SelectednessNews::Parsed);
}

}  // namespace bro::dom
