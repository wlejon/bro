// :valid, :invalid and their kin: what constraint validation says of each
// control, worked out when a selector asks and something has changed since.

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/form_validity_hook.h"
#include "dom/shadow_root.h"

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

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

// The forms and fieldsets come after the controls: one invalid control makes
// its form and the fieldsets around it so.
struct Pass {
    std::vector<Element*> containers;
    std::unordered_set<const Element*> invalid;

    void visit(Element* el) {
        if (isTag(el, "FORM") || isTag(el, "FIELDSET")) {
            containers.push_back(el);
        } else if (isFormPart(el) && !isTag(el, "OPTION")) {
            const Element::Validity v = s_hook(el);
            el->setValidity(v);
            if (v.state == 2) {
                if (const Element* form = formOwner(el)) invalid.insert(form);
                for (const Element* p = el->parentElement(); p; p = p->parentElement())
                    if (isTag(p, "FIELDSET")) invalid.insert(p);
            }
        }
        if (ShadowRoot* shadow = el->shadowRoot()) visitUnder(shadow);
        visitUnder(el);
    }
    void visitUnder(Node* node) {
        for (Node* n : node->childNodes())
            if (n->nodeType() == NodeType::Element) visit(static_cast<Element*>(n));
    }
    void run(Element* root) {
        visit(root);
        for (Element* el : containers) el->setValidity({static_cast<uint8_t>(invalid.contains(el) ? 2 : 1), 0});
    }
};
}  // namespace

void setFormValidityHook(FormValidityHook hook) { s_hook = hook; }

void Document::refreshValidity() {
    if (!validityStale_) return;
    validityStale_ = false;
    if (s_hook && documentElement_) Pass().run(documentElement_);
}

Element::Validity Element::currentValidity() {
    if (!s_hook || !isFormPart(this)) return validity_;
    if (dom::isConnected(this)) {
        if (document_) document_->refreshValidity();
    } else {
        Pass().run(this);
    }
    return validity_;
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
