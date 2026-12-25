// Fullscreen elements and the window under them (host_fullscreen.h). The page
// thread's alone.

#include "bronze_host/host_fullscreen.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/node_handle.h"
#include "engine/engine.h"
#include "engine/window_host.h"
#include "platform/window.h"

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

// Where a fullscreenchange goes: the element, or its document once the
// element has left it.
struct Change {
    dom::Document* doc = nullptr;
    dom::ElementHandle el;
};

// A window that is fullscreen for a page, by its compartment's id.
struct Held {
    bool ours = false;     // it was a window before
    bool reached = false;  // the window system has said it is fullscreen
};

std::map<uint64_t, Held>& windows() {
    static std::map<uint64_t, Held> m;
    return m;
}

// What each compartment's document showed when last looked at. Compared,
// never read.
std::map<uint64_t, const dom::Element*>& shown() {
    static std::map<uint64_t, const dom::Element*> m;
    return m;
}

platform::Window* windowOf(const Compartment* c) {
    engine::Engine* e = hostEngine();
    if (!e || !c) return nullptr;
    if (c->windowHostId) {
        engine::WindowHost* h = e->windowHosts().byId(c->windowHostId);
        return h ? h->window.get() : nullptr;
    }
    return c->id == 0 ? e->window() : nullptr;
}

// The compartment whose document fills the window `c` is shown in.
Compartment* outermost(Compartment* c) {
    while (c && c->hostElement && c->parent) c = c->parent;
    return c;
}

bool isWithin(const Compartment* c, const Compartment* outer) {
    for (; c; c = c->hostElement ? c->parent : nullptr)
        if (c == outer) return true;
    return false;
}

bool allowed(const Compartment* c) {
    for (; c && c->hostElement; c = c->parent) {
        if (c->kind != CompartmentKind::AppView) continue;
        if (!c->hostElement->hasAttribute("allowfullscreen") &&
            c->hostElement->getAttribute("allow").find("fullscreen") == std::string::npos)
            return false;
    }
    return true;
}

void fire(const Change& change, const char* type) {
    if (!dom::Document::isLiveDocument(change.doc)) return;
    dom::Event evt(type, /*bubbles=*/true, /*cancelable=*/false);
    evt.setComposed(true);
    evt.setIsTrusted(true);
    dom::Element* el = change.el.get();
    if (el && dom::isConnected(el)) dom::dispatchDomEvent(el, evt);
    else dom::dispatchDocumentEvent(change.doc, evt);
}

// The events, then the promise, in a task.
void settleLater(std::vector<Change> changes, const char* type, std::shared_ptr<ev::Persistent> promise,
                 std::shared_ptr<ev::Persistent> error = nullptr) {
    postHostTask([changes = std::move(changes), type, promise = std::move(promise), error = std::move(error)] {
        for (const Change& c : changes) fire(c, type);
        if (!promise) return;
        if (error) ev::rejectPromise(promise->get(), error->get());
        else ev::resolvePromise(promise->get(), ev::undefined());
    });
}

Value refuse(const Change& at, const char* why) {
    auto promise = std::make_shared<ev::Persistent>(ev::createPromise());
    auto error = std::make_shared<ev::Persistent>(
        ev::catchThrow([why]() -> Value { return ev::throwTypeError(why); }).value);
    std::vector<Change> changes;
    if (at.doc) changes.push_back(at);
    settleLater(std::move(changes), "fullscreenerror", promise, error);
    return promise->get();
}

void leaveLast(Compartment* c, dom::Document* doc, std::vector<Change>& changes);

// `c`'s document has nothing fullscreen any more: nor has the frame it is in,
// or its window.
void emptied(Compartment* c, std::vector<Change>& changes) {
    shown().erase(c->id);
    if (c->hostElement && c->parent) {
        dom::Document* up = c->hostElement->document();
        if (up && up->fullscreenElement() == c->hostElement) leaveLast(c->parent, up, changes);
        return;
    }
    const auto it = windows().find(c->id);
    if (it == windows().end()) return;
    const bool ours = it->second.ours;
    windows().erase(it);
    platform::Window* w = windowOf(c);
    if (ours && w) w->setFullscreen(false);
}

void leaveLast(Compartment* c, dom::Document* doc, std::vector<Change>& changes) {
    dom::Element* el = doc->fullscreenElement();
    if (!el) return;
    changes.push_back({doc, dom::ElementHandle(doc, el)});
    doc->removeFullscreen(el);
    if (const dom::Element* now = doc->fullscreenElement()) shown()[c->id] = now;
    else emptied(c, changes);
}

// All of it, in `c`'s document and the frames inside it.
void leaveAll(Compartment* c, std::vector<Change>& changes) {
    for (Compartment* in : allCompartments()) {
        if (in == c || !isWithin(in, c)) continue;
        dom::Document* doc = compartmentDocument(in->id);
        dom::Element* el = doc ? doc->fullscreenElement() : nullptr;
        if (!el) continue;
        changes.push_back({doc, dom::ElementHandle(doc, el)});
        while (dom::Element* e = doc->fullscreenElement()) doc->removeFullscreen(e);
        shown().erase(in->id);
    }
    dom::Document* doc = compartmentDocument(c->id);
    dom::Element* el = doc ? doc->fullscreenElement() : nullptr;
    if (el) {
        changes.push_back({doc, dom::ElementHandle(doc, el)});
        while (dom::Element* e = doc->fullscreenElement()) doc->removeFullscreen(e);
    }
    emptied(c, changes);
}

void pump() {
    if (shown().empty() && windows().empty()) return;
    std::vector<Change> changes;

    const std::map<uint64_t, const dom::Element*> before = shown();
    for (const auto& [id, was] : before) {
        const auto it = shown().find(id);
        if (it == shown().end() || it->second != was) continue;  // changed just now, below
        dom::Document* doc = compartmentDocument(id);
        Compartment* c = compartmentById(id);
        if (!doc || !c) {
            shown().erase(id);
            continue;
        }
        const dom::Element* now = doc->fullscreenElement();
        if (now == was) continue;
        changes.push_back({doc, {}});
        if (now) shown()[id] = now;
        else emptied(c, changes);
    }

    const std::map<uint64_t, Held> held = windows();
    for (const auto& [id, state] : held) {
        Compartment* c = compartmentById(id);
        platform::Window* w = windowOf(c);
        if (!w) {
            windows().erase(id);
            continue;
        }
        const auto it = windows().find(id);
        if (it == windows().end()) continue;
        if (w->isFullscreen()) it->second.reached = true;
        else if (state.reached) leaveAll(c, changes);
    }

    if (!changes.empty()) settleLater(std::move(changes), "fullscreenchange", nullptr);
}

}  // namespace

bool fullscreenEnabled(dom::Document* doc) {
    Compartment* c = doc ? compartmentForDocument(doc) : nullptr;
    return c && compartmentDocument(c->id) == doc && allowed(c) && windowOf(outermost(c));
}

Value requestFullscreen(dom::Element* el) {
    dom::Document* doc = el ? el->document() : nullptr;
    if (!doc) return refuse({}, "requestFullscreen: not an element of a document");
    const Change at{doc, dom::ElementHandle(doc, el)};
    if (!dom::isConnected(el)) return refuse(at, "requestFullscreen: the element is not in its document");
    if (!fullscreenEnabled(doc)) return refuse(at, "requestFullscreen: fullscreen is not allowed here");
    if (el->tagName() == "DIALOG") return refuse(at, "requestFullscreen: a dialog cannot be shown fullscreen");
    for (const dom::Document::TopLayerEntry& e : doc->topLayer())
        if (e.element == el && e.popover) return refuse(at, "requestFullscreen: the element is an open popover");

    // The element, then the frame it is in, and so on out.
    std::vector<Change> changes;
    Compartment* c = compartmentForDocument(doc);
    for (dom::Element* show = el; show; show = c->hostElement, c = c->parent) {
        dom::Document* in = show->document();
        if (in->fullscreenElement() != show) {
            in->addFullscreen(show);
            changes.insert(changes.begin(), Change{in, dom::ElementHandle(in, show)});
        }
        shown()[c->id] = show;
        if (!c->hostElement || !c->parent) break;
    }
    platform::Window* w = windowOf(c);
    if (!windows().count(c->id)) windows()[c->id].ours = !w->isFullscreen();
    if (!w->isFullscreen()) w->setFullscreen(true);

    auto promise = std::make_shared<ev::Persistent>(ev::createPromise());
    settleLater(std::move(changes), "fullscreenchange", promise);
    return promise->get();
}

Value exitFullscreen(dom::Document* doc) {
    Compartment* c = doc && doc->fullscreenElement() ? compartmentForDocument(doc) : nullptr;
    if (!c) return refuse({}, "exitFullscreen: nothing in the document is fullscreen");
    std::vector<Change> changes;
    // What is fullscreen in a frame inside it leaves too.
    for (Compartment* in : allCompartments()) {
        if (in == c || !isWithin(in, c)) continue;
        dom::Document* inner = compartmentDocument(in->id);
        dom::Element* el = inner ? inner->fullscreenElement() : nullptr;
        if (!el) continue;
        changes.push_back({inner, dom::ElementHandle(inner, el)});
        while (dom::Element* e = inner->fullscreenElement()) inner->removeFullscreen(e);
        shown().erase(in->id);
    }
    leaveLast(c, doc, changes);
    auto promise = std::make_shared<ev::Persistent>(ev::createPromise());
    settleLater(std::move(changes), "fullscreenchange", promise);
    return promise->get();
}

bool fullscreenCloseRequest(dom::Element* el) {
    dom::Document* doc = el ? el->document() : nullptr;
    if (!doc || doc->fullscreenElement() != el) return false;
    Compartment* c = outermost(compartmentForDocument(doc));
    if (!c) return false;
    std::vector<Change> changes;
    leaveAll(c, changes);
    settleLater(std::move(changes), "fullscreenchange", nullptr);
    return true;
}

void installFullscreenPump(engine::Engine& engine) {
    engine.addFramePump([] { pump(); });
    engine.addShutdownHook([] {
        shown().clear();
        windows().clear();
    });
}

}  // namespace bro::bronze_host
