// The C++ under js/element_internals.js: what an ElementInternals sets goes to
// the element's dom::ElementInternalsData, where selectors, constraint
// validation and the accessibility tree read it.

#include "bronze_host/host_element_internals.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_shadow_dom.h"
#include "bronze_host/host_validity_state.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/shadow_root.h"
#include "layout/form_control.h"
#include "layout/form_validation.h"

#include <cstdint>
#include <string>
#include <vector>

extern "C" void bro_element_internals_main();

namespace bro::bronze_host {

namespace {

// The controls whose form or whose being disabled something far from them can
// change: one with a `form` attribute, and one in a <legend> of a <fieldset>.
std::vector<dom::ElementHandle>& watched() {
    static thread_local auto* list = new std::vector<dom::ElementHandle>();
    return *list;
}

bool dependsOnOthers(const dom::Element* el) {
    if (el->hasAttribute("form")) return true;
    for (const dom::Element* p = el->parentElement(); p; p = p->parentElement())
        if (dom::isHtmlTag(p, "LEGEND") && dom::isHtmlTag(p->parentElement(), "FIELDSET")) return true;
    return false;
}

void watch(dom::Element* el) {
    if (!dependsOnOthers(el)) return;
    for (const dom::ElementHandle& h : watched())
        if (h.get() == el) return;
    watched().emplace_back(el->document(), el);
}

void tellUnder(dom::Element* root) {
    std::vector<dom::ElementHandle> parts;
    for (dom::Element* e : root->querySelectorAll("*"))
        if (dom::isFormAssociatedCustom(e)) parts.emplace_back(e->document(), e);
    for (const dom::ElementHandle& h : parts)
        if (dom::Element* e = h.get()) tellFormState(e);
}

Value notSupported(const std::string& why) {
    return ev::throwValue(hostMakeDomError("NotSupportedError", why));
}

// (element): whether it may have internals, thrown when not. Answers whether
// it is form-associated.
Value attach(Value, std::span<const Value> a) {
    dom::Element* el = hostElementOf(argAt(a, 0));
    if (!el) return ev::throwTypeError("attachInternals: the receiver is not an HTMLElement");
    if (const char* why = customElementRefusesInternals(el)) return notSupported(std::string("attachInternals: ") + why);
    dom::ElementInternalsData& d = el->ensureInternals();
    if (d.attached) return notSupported("attachInternals: the element's internals were attached before");
    d.attached = true;
    return ev::fromBool(d.formAssociated);
}

Value shadowRootOf(Value, std::span<const Value> a) {
    dom::Element* el = hostElementOf(argAt(a, 0));
    return el && el->shadowRoot() ? hostShadowRootValue(el->shadowRoot()) : ev::null();
}

Value formOf(Value, std::span<const Value> a) {
    return hostElementValue(layout::formOwnerOf(hostElementOf(argAt(a, 0))));
}

Value labelsOf(Value, std::span<const Value> a) {
    return makeStaticNodeList(layout::labelsOf(hostElementOf(argAt(a, 0))));
}

// (element, bits, message)
Value setValidity(Value, std::span<const Value> a) {
    dom::Element* el = hostElementOf(argAt(a, 0));
    if (!el) return ev::undefined();
    dom::ElementInternalsData& d = el->ensureInternals();
    d.validityBits = u32At(a, 1);
    d.validationMessage = d.validityBits ? hostNullableString(argAt(a, 2)) : std::string();
    el->noteValidityInput();
    el->markPaintDirty();
    return ev::undefined();
}

Value validityOf(Value, std::span<const Value> a) {
    HostNodeState* st = hostNodeStateOfValue(argAt(a, 0));
    return st ? validityStateOf(st) : ev::undefined();
}

Value messageOf(Value, std::span<const Value> a) {
    dom::Element* el = hostElementOf(argAt(a, 0));
    const dom::ElementInternalsData* d = el ? el->internals() : nullptr;
    return ev::fromUtf8(d ? d->validationMessage : std::string());
}

Value willValidate(Value, std::span<const Value> a) {
    return ev::fromBool(layout::willValidate(hostElementOf(argAt(a, 0))));
}

// (element): checkValidity().
Value check(Value, std::span<const Value> a) {
    dom::Element* el = hostElementOf(argAt(a, 0));
    if (!el || !layout::willValidate(el) || layout::computeValidity(el).valid()) return ev::fromBool(true);
    dom::Event evt("invalid", false, true);
    evt.setIsTrusted(true);
    dom::dispatchDomEvent(el, evt);
    return ev::fromBool(false);
}

Value isDisabled(Value, std::span<const Value> a) {
    return ev::fromBool(dom::isDisabledControl(hostElementOf(argAt(a, 0))));
}

// (element, name, on)
Value setState(Value, std::span<const Value> a) {
    dom::setCustomState(hostElementOf(argAt(a, 0)), hostDomString(argAt(a, 1)), boolAt(a, 2));
    return ev::undefined();
}

// (element, attribute, value|null)
Value setAria(Value, std::span<const Value> a) {
    dom::Element* el = hostElementOf(argAt(a, 0));
    if (!el) return ev::undefined();
    const std::string name = hostDomString(argAt(a, 1));
    auto& aria = el->ensureInternals().aria;
    std::erase_if(aria, [&](const auto& kv) { return kv.first == name; });
    if (hasArg(a, 2) && !ev::isNull(a[2])) aria.emplace_back(name, hostDomString(a[2]));
    el->markPaintDirty();
    return ev::undefined();
}

// (element, array|null)
Value setLabelledBy(Value, std::span<const Value> a) {
    dom::Element* el = hostElementOf(argAt(a, 0));
    if (!el) return ev::undefined();
    auto& by = el->ensureInternals().labelledBy;
    by.clear();
    const Value list = argAt(a, 1);
    if (!ev::isObject(list)) return ev::undefined();
    const uint32_t n = satCast<uint32_t>(ev::toDouble(ev::getProperty(list, "length")));
    for (uint32_t i = 0; i < n; ++i)
        if (dom::Element* e = hostElementOf(ev::getElement(list, i))) by.emplace_back(e->document(), e);
    return ev::undefined();
}

}  // namespace

void tellFormState(dom::Element* el) {
    if (!dom::isFormAssociatedCustom(el)) return;
    watch(el);
    const dom::ElementHandle self(el->document(), el);
    {
        dom::ElementInternalsData& d = el->ensureInternals();
        dom::Element* form = layout::formOwnerOf(el);
        if (form != d.toldForm.get() || (!form && d.toldForm.held())) {
            d.toldForm.assign(form ? form->document() : nullptr, form);
            const Value arg = hostElementValue(form);
            callCustomElement(el, "formAssociatedCallback", std::span<const Value>(&arg, 1));
        }
    }
    el = self.get();
    if (!el) return;
    dom::ElementInternalsData& d = el->ensureInternals();
    const bool disabled = dom::isDisabledControl(el);
    if (disabled == d.toldDisabled) return;
    d.toldDisabled = disabled;
    const Value arg = ev::fromBool(disabled);
    callCustomElement(el, "formDisabledCallback", std::span<const Value>(&arg, 1));
}

void noteDistantFormChange() {
    if (watched().empty()) return;
    std::erase_if(watched(), [](const dom::ElementHandle& h) {
        const dom::Element* el = h.get();
        return !el || !dependsOnOthers(el);
    });
    const std::vector<dom::ElementHandle> all = watched();  // (a callback may add to it)
    for (const dom::ElementHandle& h : all)
        if (dom::Element* el = h.get()) tellFormState(el);
}

void noteFormAttribute(dom::Element* el, const std::string& name) {
    if (name == "id") noteDistantFormChange();
    const bool disabled = name == "disabled";
    if (!disabled && name != "form") return;
    if (dom::isFormAssociatedCustom(el)) {
        tellFormState(el);
        return;
    }
    const std::string& tag = el->tagName();
    if (disabled && (tag == "FIELDSET" || tag == "fieldset")) tellUnder(el);
}

void resetCustomControl(dom::Element* el) {
    if (!dom::isFormAssociatedCustom(el)) return;
    queueCustomElementCall(el, CustomCallback::FormReset);
    queueHostMicrotask([] { runCustomElementReactions(); });
}

void installElementInternalsModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("attach", 1, attach);
    native.def("shadowRoot", 1, shadowRootOf);
    native.def("form", 1, formOf);
    native.def("labels", 1, labelsOf);
    native.def("setValidity", 3, setValidity);
    native.def("validity", 1, validityOf);
    native.def("message", 1, messageOf);
    native.def("willValidate", 1, willValidate);
    native.def("check", 1, check);
    native.def("disabled", 1, isDisabled);
    native.def("state", 3, setState);
    native.def("aria", 3, setAria);
    native.def("labelledBy", 2, setLabelledBy);
    ev::setProperty(global.get(), "__bro_internals", native.get());
    ev::runEntry(bro_element_internals_main);
    ev::deleteProperty(global.get(), "__bro_internals");
    adoptGlobalProperty("ElementInternals");
    adoptGlobalProperty("CustomStateSet");
}

}  // namespace bro::bronze_host
