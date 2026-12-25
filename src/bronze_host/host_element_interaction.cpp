#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_focus_delegate.h"
#include "bronze_host/host_fullscreen.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_animations.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/node_handle.h"
#include "engine/engine.h"
#include "layout/form_control.h"
#include "layout/svg_common.h"

#include <cstdlib>
#include <string>

namespace bro::bronze_host {

namespace {

// Where focus() on `el` goes: a label that cannot have focus itself, for want
// of a tabindex or of a box, gives it to its control.
dom::Element* focusTargetOf(dom::Element* el) {
    if (!dom::isHtmlTag(el, "LABEL") || el->hasAttribute("contenteditable")) return el;
    const std::string index = el->getAttribute("tabindex");
    char* end = nullptr;
    std::strtol(index.c_str(), &end, 10);
    if (end != index.c_str()) {
        if (engine::Engine* eng = hostEngine(); eng && el->document()) eng->flushLayoutForRead(el->document());
        const auto display = el->computedStyle().find("display");
        if (display == el->computedStyle().end() || display->second != "none") return el;
    }
    dom::Element* control = layout::findLabeledControl(el);
    return control ? control : el;
}

// A disabled control has no focus, nor has a form-associated custom element
// without a tabindex, nor what an <svg> does not draw (a gradient, a shape in
// <defs>).
bool refusesFocus(const dom::Element* el) {
    if (el && el->ns() == dom::Element::Namespace::SVG && el->document()) {
        if (auto* eng = hostEngine()) eng->flushLayoutForRead(el->document());
        if (layout::svgcommon::notRendered(el)) return true;
    }
    if (dom::canBeDisabled(el) && !dom::isHtmlTag(el, "FIELDSET") && dom::isDisabledControl(el)) return true;
    return dom::isFormAssociatedCustom(el) && !el->hasAttribute("tabindex") && !el->hasAttribute("contenteditable");
}

}  // namespace

void hostFocusElement(dom::Element* target) {
    if (!target) return;
    dom::Document* doc = target->document();
    if (!doc) return;
    // Outside a modal dialog the page is inert, and an inert element is not
    // focusable: focus() on it does nothing.
    if (doc->isInert(target)) return;
    dom::Element* prev = doc->activeElement();
    if (prev == target) return;
    // With no element focused, activeElement is the body, which hears nothing.
    const auto unfocused = [doc] {
        dom::Element* body = doc->body();
        return doc->activeElement() == (body ? body : doc->documentElement());
    };
    if (unfocused()) prev = nullptr;
    // Handles, not raw pointers: a listener below may remove and free either.
    dom::ElementHandle el(doc, target);
    dom::ElementHandle prevH(doc, prev);
    auto* eng = hostEngine();

    // The old one loses it first: no element has the focus while blur and
    // focusout are heard.
    if (prev) {
        if (eng) eng->handleProgrammaticFocus(doc, prev, nullptr);
        if (!dom::Document::isLiveDocument(doc)) return;
        doc->setActiveElement(nullptr);
        const struct { const char* type; bool bubbles; } leaving[] = {{"blur", false}, {"focusout", true}};
        for (const auto& e : leaving) {
            // One a listener moved to another document is no part of this.
            dom::Element* was = prevH.get();
            if (!was || was->document() != doc) break;
            dom::FocusEvent evt(e.type, e.bubbles, false);
            evt.setRelatedTarget(el.get());
            evt.setIsTrusted(true);
            dom::dispatchDomEvent(was, evt);
        }
        if (dom::Element* was = prevH.get(); was && was->document() != doc) prevH.reset();
        // A listener that moved the focus on has had the events of that.
        if (!el.get() || !unfocused()) return;
    }
    if (eng) eng->handleProgrammaticFocus(doc, nullptr, el.get());
    if (!el.get()) return;
    doc->setActiveElement(el.get());
    {
        dom::FocusEvent focusEvt("focus", false, false);
        focusEvt.setIsTrusted(true);
        focusEvt.setRelatedTarget(prevH.get());
        dom::dispatchDomEvent(el.get(), focusEvt);
    }
    if (!el.get() || doc->activeElement() != el.get()) return;
    {
        dom::FocusEvent focusinEvt("focusin", true, false);
        focusinEvt.setIsTrusted(true);
        focusinEvt.setRelatedTarget(prevH.get());
        dom::dispatchDomEvent(el.get(), focusinEvt);
    }
}

void hostRevealElement(dom::Element* el) {
    ev::Persistent self(hostElementValue(el));
    ev::Persistent scroll(ev::getProperty(self.get(), "scrollIntoView"));
    if (!ev::isFunction(scroll.get())) return;
    ObjectBuilder how;
    how.set("block", ev::fromUtf8("nearest"));
    const Value args[1] = {how.get()};
    const ev::CallResult r = ev::call(scroll.get(), self.get(), args);
    if (r.thrown) reportBronzeError("scrollIntoView", r.value);
}

void decorateElementInteraction(ObjectBuilder& b) {
    decorateElementWebAnimations(b);

    // ---- pointer lock -----------------------------------------------------
    b.def("requestPointerLock", 0, [](Value self_, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        dom::Element* el = st ? st->el : nullptr;
        if (!el) return ev::throwTypeError("requestPointerLock: not an element");
        const bool raw = !a.empty() && ev::isObject(a[0]) && ev::toBool(ev::getProperty(a[0], "unadjustedMovement"));
        ev::Persistent promise{ev::createPromise()};
        const char* error = nullptr;
        const char* why = "";
        auto* e = hostEngine();
        if (!e || inChildCompartment() || el->document() != e->document()) {
            error = "NotSupportedError";
            why = "requestPointerLock: only the main window's page can lock the pointer";
        } else if (!dom::isConnected(el)) {
            error = "WrongDocumentError";
            why = "requestPointerLock: the element is not in its document";
        }
#if defined(__APPLE__)
        // A locked pointer's motion comes through macOS's own acceleration;
        // elsewhere it is always the device's.
        else if (raw) {
            error = "NotSupportedError";
            why = "requestPointerLock: unadjustedMovement is not available on macOS";
        }
#else
        (void)raw;
#endif
        if (!error) {
            e->requestPointerLock(el);
            ev::resolvePromise(promise.get(), ev::undefined());
            return promise.get();
        }
        dom::ElementHandle at(el->document(), el);
        postHostTask([at] {
            dom::Element* target = at.get();
            if (!target) return;
            dom::Event evt("pointerlockerror", /*bubbles=*/true, /*cancelable=*/false);
            evt.setIsTrusted(true);
            dom::dispatchDocumentEvent(target->document(), evt);
        });
        const ev::Persistent reason{hostMakeDomError(error, why)};
        ev::rejectPromise(promise.get(), reason.get());
        return promise.get();
    });

    // ---- fullscreen -------------------------------------------------------
    b.def("requestFullscreen", 0, [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->el) return ev::throwTypeError("requestFullscreen: not an element");
        return requestFullscreen(st->el);
    });

    // ---- focus & blur -----------------------------------------------------
    b.def("focus", 0, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->el) return ev::undefined();
        const bool stay = !a.empty() && ev::isObject(a[0]) && ev::toBool(ev::getProperty(a[0], "preventScroll"));
        dom::Element* target = focusTargetOf(st->el);
        if (delegatesFocus(target)) {
            // Focus that is already inside stays where it is.
            if (target->document() && holdsFocusOf(target, target->document()->activeElement())) return ev::undefined();
            target = focusDelegateOf(target);
            if (!target) return ev::undefined();
        }
        if (refusesFocus(target)) return ev::undefined();
        dom::Document* doc = target->document();
        const bool had = doc && doc->activeElement() == target;
        dom::ElementHandle el(doc, target);
        hostFocusElement(target);
        // Focus brings what it goes to into view, unless told not to or a
        // listener has moved it on.
        if (!stay && !had && el.get() && el.get()->document()->activeElement() == el.get()) hostRevealElement(el.get());
        return ev::undefined();
    });

    b.def("blur", 0, [](Value self_, std::span<const Value>) {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->el) return ev::undefined();
        dom::Document* doc = st->el->document();
        if (!doc || doc->activeElement() != st->el) return ev::undefined();
        // A handle: a listener may remove and free it.
        dom::ElementHandle el(doc, st->el);
        if (auto* eng = hostEngine()) eng->handleProgrammaticFocus(doc, st->el, nullptr);
        doc->setActiveElement(nullptr);

        if (el.get()) {
            dom::FocusEvent blurEvt("blur", false, false);
            blurEvt.setIsTrusted(true);
            blurEvt.setRelatedTarget(nullptr);
            dom::dispatchDomEvent(el.get(), blurEvt);
        }
        if (el.get()) {
            dom::FocusEvent focusoutEvt("focusout", true, false);
            focusoutEvt.setIsTrusted(true);
            focusoutEvt.setRelatedTarget(nullptr);
            dom::dispatchDomEvent(el.get(), focusoutEvt);
        }
        return ev::undefined();
    });
}

}  // namespace bro::bronze_host
