#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_web_animations.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/node_handle.h"
#include "engine/engine.h"
#include "platform/window.h"

namespace bro::bronze_host {

void hostFocusElement(dom::Element* target) {
    if (!target) return;
    dom::Document* doc = target->document();
    if (!doc) return;
    // Outside a modal dialog the page is inert, and an inert element is not
    // focusable: focus() on it does nothing.
    if (doc->isInert(target)) return;
    dom::Element* prev = doc->activeElement();
    if (prev == target) return;
    // Handles, not raw pointers: a listener below may remove and free either.
    dom::ElementHandle el(doc, target);
    dom::ElementHandle prevH(doc, prev);
    if (auto* eng = hostEngine()) eng->handleProgrammaticFocus(doc, prev, target);
    doc->setActiveElement(target);

    if (prevH.get()) {
        dom::FocusEvent blurEvt("blur", false, false);
        blurEvt.setRelatedTarget(el.get());
        dom::dispatchDomEvent(prevH.get(), blurEvt);
    }
    if (!el.get()) return;
    {
        dom::FocusEvent focusEvt("focus", false, false);
        focusEvt.setRelatedTarget(prevH.get());
        dom::dispatchDomEvent(el.get(), focusEvt);
    }
    if (!el.get()) return;
    if (prevH.get()) {
        dom::FocusEvent focusoutEvt("focusout", true, false);
        focusoutEvt.setRelatedTarget(el.get());
        dom::dispatchDomEvent(prevH.get(), focusoutEvt);
    }
    if (!el.get()) return;
    {
        dom::FocusEvent focusinEvt("focusin", true, false);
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
    b.def("requestPointerLock", 0, [](Value self_, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (st && st->el) {
            auto* e = hostEngine();
            if (inChildCompartment() || (e && st->el->document() != e->document())) {
                return ev::throwTypeError("requestPointerLock is only available in the main window");
            }
            if (e) e->requestPointerLock(st->el);
        }
        return ev::undefined();
    });

    // ---- fullscreen -------------------------------------------------------
    b.def("requestFullscreen", 0, [](Value self_, std::span<const Value>) {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (st && st->el) {
            setHostFullscreenElement(st->el);
        }
        if (auto* e = hostEngine()) {
            e->setFullscreenState(true);
            if (auto* win = e->window()) {
                win->setFullscreen(true);
            }
        }
        ev::Persistent p{ev::createPromise()};
        ev::resolvePromise(p.get(), ev::undefined());
        return p.get();
    });

    // ---- focus & blur -----------------------------------------------------
    b.def("focus", 0, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = hostNodeStateOfValue(self_);
        if (!st || !st->el) return ev::undefined();
        const bool stay = !a.empty() && ev::isObject(a[0]) && ev::toBool(ev::getProperty(a[0], "preventScroll"));
        dom::Document* doc = st->el->document();
        const bool had = doc && doc->activeElement() == st->el;
        dom::ElementHandle el(doc, st->el);
        hostFocusElement(st->el);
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
        if (auto* eng = hostEngine()) eng->handleProgrammaticFocus(doc, st->el, nullptr);
        doc->setActiveElement(nullptr);

        {
            dom::FocusEvent blurEvt("blur", false, false);
            blurEvt.setRelatedTarget(nullptr);
            dom::dispatchDomEvent(st->el, blurEvt);
        }
        {
            dom::FocusEvent focusoutEvt("focusout", true, false);
            focusoutEvt.setRelatedTarget(nullptr);
            dom::dispatchDomEvent(st->el, focusoutEvt);
        }
        return ev::undefined();
    });
}

}  // namespace bro::bronze_host
