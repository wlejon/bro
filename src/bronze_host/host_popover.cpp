// Popovers: the `popover` attribute, showPopover() / hidePopover() /
// togglePopover(), and the buttons that do it (popovertarget, and
// command / commandfor, which open dialogs as well) (HTML §6.12).
//
// An open popover is an entry of its document's top layer that blocks nothing
// (dom::Document::TopLayerEntry::popover), matches :popover-open, and holds
// the element that had focus before it and the button that opened it. An
// `auto` one goes away by itself: when another opens that is not inside it,
// at a press outside it, and at Escape. `beforetoggle` comes before either
// change (opening can be prevented) and `toggle` in a task after it.

#include "bronze_host/host_popover.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "engine/engine.h"
#include "bronze_host/host_events.h"

#include <algorithm>
#include <cctype>

namespace bro::bronze_host {

namespace {

using Entry = dom::Document::TopLayerEntry;

std::string lowered(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// "auto", "hint" or "manual"; "" when it is no popover.
std::string kindOf(const dom::Element* el) {
    if (!el->hasAttribute("popover")) return {};
    const std::string v = lowered(el->getAttribute("popover"));
    return v.empty() || v == "auto" ? "auto" : v == "hint" ? "hint" : "manual";
}

const Entry* entryOf(const dom::Element* el) {
    if (!el || !el->document()) return nullptr;
    for (const Entry& e : el->document()->topLayer())
        if (e.element == el && e.popover) return &e;
    return nullptr;
}

bool contains(const dom::Element* outer, const dom::Element* inner) {
    for (; inner; inner = inner->parentElement()) if (inner == outer) return true;
    return false;
}

// The open auto popovers `el` is inside, by the tree or by the button that
// opened the one it is in.
bool isWithin(const dom::Element* popover, const dom::Element* el, int depth = 0) {
    if (contains(popover, el)) return true;
    if (depth > 16) return false;
    dom::Document* doc = popover->document();
    for (const Entry& e : doc->topLayer()) {
        if (!e.popover || e.element == popover || !e.invoker || !doc->ownsNode(e.invoker)) continue;
        if (contains(e.element, el) && isWithin(popover, e.invoker, depth + 1)) return true;
    }
    return false;
}

bool fire(const ev::Persistent& wrapper, const char* type, bool opening, bool cancelable) {
    HostNodeState* st = hostNodeStateOfValue(wrapper.get());
    engine::Engine* eng = hostEngine();
    if (!st || !st->el || !eng) return true;
    dom::ToggleEvent evt(type, cancelable);
    evt.setStates(opening ? "closed" : "open", opening ? "open" : "closed");
    evt.setIsTrusted(true);
    eng->dispatchElementEvent(st->el, evt);
    return !evt.defaultPrevented();
}

void hide(dom::Element* el, bool giveFocusBack) {
    if (!entryOf(el)) return;
    ev::Persistent wrapper(hostElementValue(el));
    dom::Document* doc = el->document();
    // The ones opened from inside it go first.
    if (kindOf(el) == "auto") {
        std::vector<dom::Element*> inner;
        for (const Entry& e : doc->topLayer())
            if (e.popover && e.element != el && kindOf(e.element) != "manual" && isWithin(el, e.element)) inner.push_back(e.element);
        for (auto it = inner.rbegin(); it != inner.rend(); ++it) if (doc->ownsNode(*it)) hide(*it, false);
    }
    fire(wrapper, "beforetoggle", false, false);
    const Entry* e = doc->ownsNode(el) ? entryOf(el) : nullptr;
    if (!e) return;
    dom::Element* back = e->focusBefore;
    // Focus goes back only when it is in what closes.
    const bool inside = contains(el, doc->activeElement());
    doc->removeFromTopLayer(el);
    if (giveFocusBack && inside && back && doc->ownsNode(back)) hostFocusElement(back);
    postHostTask([wrapper] { fire(wrapper, "toggle", false, false); });
}

// Every auto (and hint) popover but those `keep` is inside.
void hideOthers(dom::Document* doc, const dom::Element* keep, const dom::Element* keepToo, bool giveFocusBack) {
    std::vector<dom::Element*> open;
    for (const Entry& e : doc->topLayer()) if (e.popover && kindOf(e.element) != "manual") open.push_back(e.element);
    for (auto it = open.rbegin(); it != open.rend(); ++it) {
        if (!doc->ownsNode(*it) || !entryOf(*it)) continue;
        if ((keep && isWithin(*it, keep)) || (keepToo && isWithin(*it, keepToo))) continue;
        hide(*it, giveFocusBack);
    }
}

dom::Element* autofocusIn(dom::Element* el) {
    if (el->hasAttribute("autofocus")) return el;
    for (dom::Element* c : el->children())
        if (dom::Element* f = autofocusIn(c)) return f;
    return nullptr;
}

bool connected(const dom::Element* el) {
    return el->document() && el->document()->documentElement() && contains(el->document()->documentElement(), el);
}

// "" when it is shown or nothing stands in the way of trying again.
std::string show(dom::Element* el, dom::Element* invoker) {
    const std::string kind = kindOf(el);
    if (kind.empty()) return "NotSupportedError";
    if (entryOf(el)) return {};
    if (!connected(el) || el->document()->isInTopLayer(el)) return "InvalidStateError";
    ev::Persistent wrapper(hostElementValue(el));
    dom::Document* doc = el->document();
    if (!fire(wrapper, "beforetoggle", true, true)) return {};
    if (!doc->ownsNode(el) || !connected(el) || kindOf(el).empty() || entryOf(el)) return {};
    if (kind != "manual") hideOthers(doc, el, invoker, false);
    if (!doc->ownsNode(el) || entryOf(el)) return {};
    dom::Element* focused = doc->activeElement();
    doc->addPopover(el, invoker, focused == doc->body() ? nullptr : focused);
    if (dom::Element* f = autofocusIn(el)) hostFocusElement(f);
    postHostTask([wrapper] { fire(wrapper, "toggle", true, false); });
    return {};
}

Value answer(const std::string& error, const char* method) {
    if (error.empty()) return ev::undefined();
    return ev::throwValue(hostMakeDomError(error.c_str(), std::string(method) + (error == "NotSupportedError"
        ? ": the element has no popover attribute" : ": the element is not connected, or is an open dialog")));
}

dom::Element* sourceIn(Value options) {
    return ev::isObject(options) ? hostElementOf(ev::getProperty(options, "source")) : nullptr;
}

dom::Element* byId(dom::Element* button, const char* attribute) {
    const std::string id = button->getAttribute(attribute);
    return id.empty() || !button->document() ? nullptr : button->document()->getElementById(id);
}

}  // namespace

bool runButtonCommand(dom::Element* button) {
    if (dom::Element* target = byId(button, "commandfor")) {
        const std::string command = button->getAttribute("command"), known = lowered(command);
        if (command.empty()) return false;
        ev::Persistent wrapper(hostElementValue(target)), source(hostElementValue(button));
        dom::CommandEvent evt("command");
        evt.setCommand(command, button);
        evt.setIsTrusted(true);
        if (engine::Engine* eng = hostEngine()) eng->dispatchElementEvent(target, evt);
        HostNodeState* st = hostNodeStateOfValue(wrapper.get());
        if (evt.defaultPrevented() || !st || !st->el) return true;
        if (known == "show-popover" || known == "toggle-popover" || known == "hide-popover") {
            if (entryOf(st->el)) { if (known != "show-popover") hide(st->el, true); }
            else if (known != "hide-popover") show(st->el, button);
        } else if (st->el->tagName() == "DIALOG") {
            const char* method = known == "show-modal" ? "showModal" : known == "close" ? "close"
                               : known == "request-close" ? "requestClose" : nullptr;
            if (method) ev::call(ev::getProperty(wrapper.get(), method), wrapper.get(), {});
        }
        return true;
    }
    dom::Element* target = byId(button, "popovertarget");
    if (!target || kindOf(target).empty()) return false;
    const std::string action = lowered(button->getAttribute("popovertargetaction"));
    if (entryOf(target)) { if (action != "show") hide(target, true); }
    else if (action != "hide") show(target, button);
    return true;
}

void dismissPopovers(dom::Document* doc, dom::Element* pressed) {
    if (doc && !doc->topLayer().empty()) {
        // A press on the button that opened one leaves it to the button.
        dom::Element* opener = nullptr;
        for (const Entry& e : doc->topLayer())
            if (e.popover && e.invoker && doc->ownsNode(e.invoker) && contains(e.invoker, pressed)) opener = e.element;
        hideOthers(doc, pressed, opener, false);
    }
}

bool popoverCloseRequest(dom::Element* el) {
    if (!entryOf(el) || kindOf(el) == "manual") return false;
    hide(el, true);
    return true;
}

void decorateElementPopover(ObjectBuilder& b) {
    b.accessor("popover",
        [](Value self, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self);
            const std::string kind = st && st->el ? kindOf(st->el) : std::string();
            return kind.empty() ? ev::null() : ev::fromUtf8(kind);
        },
        [](Value self, std::span<const Value> a) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self);
            if (!st || !st->el) return ev::undefined();
            const Value v = argAt(a, 0);
            if (ev::isNull(v) || ev::isUndefined(v)) st->el->removeAttribute("popover");
            else st->el->setAttribute("popover", ev::toUtf8(v));
            return ev::undefined();
        });
    b.def("showPopover", 0, [](Value self, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self);
        if (!st || !st->el) return ev::undefined();
        return answer(show(st->el, sourceIn(argAt(a, 0))), "showPopover");
    });
    b.def("hidePopover", 0, [](Value self, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self);
        if (!st || !st->el) return ev::undefined();
        if (kindOf(st->el).empty()) return answer("NotSupportedError", "hidePopover");
        hide(st->el, true);
        return ev::undefined();
    });
    b.def("togglePopover", 0, [](Value self, std::span<const Value> a) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self);
        if (!st || !st->el) return ev::undefined();
        if (kindOf(st->el).empty()) return answer("NotSupportedError", "togglePopover");
        ev::Persistent wrapper(self);
        const Value v = argAt(a, 0);
        const bool open = entryOf(st->el) != nullptr;
        const Value force = ev::isObject(v) ? ev::getProperty(v, "force") : v;
        const bool want = ev::isUndefined(force) ? !open : ev::toBool(force);
        if (open && !want) hide(st->el, true);
        else if (!open && want) {
            if (const std::string error = show(st->el, sourceIn(v)); !error.empty()) return answer(error, "togglePopover");
        }
        st = hostNodeStateOfValue(wrapper.get());
        return ev::fromBool(st && st->el && entryOf(st->el));
    });
}

}  // namespace bro::bronze_host
