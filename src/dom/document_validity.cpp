// :valid, :invalid and their kin: what constraint validation says of each
// control, worked out when a selector asks and something has changed since.

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/form_validity_hook.h"

#include <string>

namespace bro::dom {

namespace {
FormValidityHook s_hook = nullptr;

bool isTag(const Element* el, const char* upper) {
    const std::string& t = el->tagName();
    size_t i = 0;
    for (; i < t.size() && upper[i]; ++i)
        if ((t[i] & ~0x20) != upper[i]) return false;
    return i == t.size() && !upper[i];
}

bool isFormPart(const Element* el) {
    for (const char* t : {"INPUT", "SELECT", "TEXTAREA", "OPTION", "BUTTON", "FORM", "FIELDSET", "OUTPUT"})
        if (isTag(el, t)) return true;
    return isFormAssociatedCustom(el);
}

// Whether anything under `el` is invalid, setting each on the way.
void walk(Element* el) {
    if (isTag(el, "INPUT") || isTag(el, "SELECT") || isTag(el, "TEXTAREA") || isTag(el, "BUTTON") || isTag(el, "OUTPUT") ||
        isFormAssociatedCustom(el)) {
        el->setValidity(s_hook(el));
    } else if (isTag(el, "FORM") || isTag(el, "FIELDSET")) {
        el->setValidity({1, 0});
    }
    for (Node* n : el->childNodes())
        if (n->nodeType() == NodeType::Element) walk(static_cast<Element*>(n));
    if (el->validity().state != 2) return;
    // An invalid control makes its form and its fieldsets so.
    if (isTag(el, "FORM") || isTag(el, "FIELDSET")) return;
    for (Element* p = el->parentElement(); p; p = p->parentElement())
        if (isTag(p, "FORM") || isTag(p, "FIELDSET")) p->setValidity({2, 0});
}
}  // namespace

void setFormValidityHook(FormValidityHook hook) { s_hook = hook; }

void Document::refreshValidity() {
    if (!validityStale_) return;
    validityStale_ = false;
    if (s_hook && documentElement_) walk(documentElement_);
}

void Element::setValidity(Validity v) {
    if (v == validity_) return;
    validity_ = v;
    if (document_) document_->invalidateHasAround(this, /*includeSelf=*/false);
    markPaintDirty();
    if (document_ && document_->siblingQualifiers()) markLaterSiblingsDirty();
}

void Element::setUserTouched(bool touched) {
    if (touched == userTouched_) return;
    userTouched_ = touched;
    if (document_) document_->invalidateHasAround(this, /*includeSelf=*/false);
    markPaintDirty();
    if (document_ && document_->siblingQualifiers()) markLaterSiblingsDirty();
}

void Element::noteValidityInput() {
    if (document_ && isFormPart(this)) document_->noteValidityChange();
}

}  // namespace bro::dom
