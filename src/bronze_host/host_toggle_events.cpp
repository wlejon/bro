#include "bronze_host/host_toggle_events.h"

#include "bronze_host/host_element.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_runtime.h"
#include "dom/details_group.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/node_handle.h"
#include "engine/engine.h"

#include <cstdint>
#include <unordered_map>

namespace bro::bronze_host {

namespace {

struct Pending {
    uint64_t turn = 0;  // of the task that will fire it; an older one does nothing
    bool wasOpen = false;
};

// By the element's node id, which is never used again, and the kind.
std::unordered_map<uint64_t, Pending>& pending() {
    static std::unordered_map<uint64_t, Pending> m;
    return m;
}

uint64_t s_turn = 0;

void onDetailsToggled(dom::Element* el, bool wasOpen) {
    queueToggleEvent(el, ToggleKind::Details, wasOpen, !wasOpen, ev::Persistent(ev::null()));
}

}  // namespace

bool fireToggleEvent(dom::Element* el, const char* type, bool wasOpen, bool open, bool cancelable,
                     const ev::Persistent& source) {
    engine::Engine* eng = hostEngine();
    if (!el || !eng) return true;
    dom::ToggleEvent evt(type, cancelable);
    evt.setStates(wasOpen ? "open" : "closed", open ? "open" : "closed");
    evt.setSource(hostElementOf(source.get()));
    evt.setIsTrusted(true);
    eng->dispatchElementEvent(el, evt);
    return !evt.defaultPrevented();
}

void queueToggleEvent(dom::Element* el, ToggleKind kind, bool wasOpen, bool open, const ev::Persistent& source) {
    if (!el) return;
    const uint64_t key = (static_cast<uint64_t>(el->nodeId()) << 2) | static_cast<uint64_t>(kind);
    const uint64_t turn = ++s_turn;
    const auto [it, first] = pending().try_emplace(key);
    if (first) it->second.wasOpen = wasOpen;
    it->second.turn = turn;
    // The wrapper, when there is one, keeps an element that is in no document.
    HostNodeState* st = hostNodeStateIfAny(el);
    const ev::Persistent wrapper(st ? st->jsObj.get() : ev::undefined());
    const dom::ElementHandle handle(el->document(), el);
    postHostTask([key, turn, open, handle, wrapper, source] {
        const auto at = pending().find(key);
        if (at == pending().end() || at->second.turn != turn) return;
        const bool was = at->second.wasOpen;
        // Forgotten first: what a listener changes is a transition of its own.
        pending().erase(at);
        // An element moved to another document is found by its wrapper.
        dom::Element* now = ev::isObject(wrapper.get()) ? hostElementOf(wrapper.get()) : handle.get();
        fireToggleEvent(now, "toggle", was, open, false, source);
    });
}

void installToggleEvents() {
    pending().clear();
    dom::setDetailsToggleHook(&onDetailsToggled);
}

}  // namespace bro::bronze_host
