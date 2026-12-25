#include "dom/element_internals.h"

#include "dom/document.h"
#include "dom/element.h"

#include <algorithm>
#include <memory>

namespace bro::dom {

namespace {

bool isTag(const Element* el, std::string_view upper) {
    const std::string& t = el->tagName();
    if (t.size() != upper.size()) return false;
    for (size_t i = 0; i < t.size(); ++i)
        if ((t[i] & ~0x20) != upper[i]) return false;
    return true;
}

}  // namespace

ElementInternalsData& Element::ensureInternals() {
    ElementRareData& r = ensureRare();
    if (!r.internals) r.internals = std::make_shared<ElementInternalsData>();
    return *r.internals;
}

bool isFormAssociatedCustom(const Element* el) {
    const ElementInternalsData* d = el ? el->internals() : nullptr;
    return d && d->formAssociated && el->customDefined();
}

bool isDisabledControl(const Element* el) {
    if (!el) return false;
    if (el->hasAttribute("disabled")) return true;
    const Element* below = el;
    for (const Element* p = el->parentElement(); p; below = p, p = p->parentElement()) {
        if (!isTag(p, "FIELDSET") || !p->hasAttribute("disabled")) continue;
        const Element* legend = nullptr;
        for (const Element* c : p->children()) {
            if (isTag(c, "LEGEND")) {
                legend = c;
                break;
            }
        }
        if (!legend || legend != below) return true;
    }
    return false;
}

void setCustomState(Element* el, const std::string& name, bool on) {
    if (!el) return;
    std::vector<std::string>& states = el->ensureInternals().states;
    const auto it = std::find(states.begin(), states.end(), name);
    if ((it != states.end()) == on) return;
    if (on) states.push_back(name);
    else states.erase(it);
    Document* doc = el->document();
    if (doc) doc->invalidateHasAround(el, /*includeSelf=*/false);
    el->markPaintDirty();
    // Those before it too: `:nth-last-child(2 of :state(on))`.
    if (doc && doc->siblingQualifiers() && el->parentNode())
        for (Node* n : el->parentNode()->childNodes())
            if (n != el && n->nodeType() == NodeType::Element) static_cast<Element*>(n)->markPaintDirty();
}

bool hasCustomState(const Element* el, std::string_view name) {
    const ElementInternalsData* d = el ? el->internals() : nullptr;
    return d && std::find(d->states.begin(), d->states.end(), name) != d->states.end();
}

const std::string& ariaValue(const Element* el, const std::string& name) {
    static const std::string none;
    if (!el) return none;
    if (el->hasAttribute(name)) return el->getAttribute(name);
    if (const ElementInternalsData* d = el->internals()) {
        for (const auto& [key, value] : d->aria)
            if (key == name) return value;
    }
    return none;
}

}  // namespace bro::dom
