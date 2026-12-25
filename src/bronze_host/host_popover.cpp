// Popovers: the `popover` attribute, showPopover() / hidePopover() /
// togglePopover(), and the buttons that do it (popovertarget, and
// command / commandfor, which open dialogs as well) (HTML §6.12).
//
// An open popover is an entry of its document's top layer that blocks nothing
// (dom::Document::TopLayerEntry::popover), matches :popover-open, and holds
// the element that had focus before it and the button that opened it. An
// `auto` one goes away by itself: when another opens that is not inside it,
// at a press outside it, and at Escape. A `hint` goes the same ways, but when
// it opens only other hints go. `beforetoggle` comes before either change
// (opening can be prevented) and `toggle` in a task after it.
//
// Interest in what a button's or a link's interestfor names
// (engine/interest_invokers.h) is an `interest` event there, and shows it when
// it is a popover; losing it is `loseinterest`, and hides it.

#include "bronze_host/host_popover.h"

#include "bronze_host/host_attr_elements.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_focus_delegate.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_template.h"
#include "bronze_host/host_toggle_events.h"
#include "bronze_host/host_values.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/shadow_root.h"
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

// The parent, or the host of the shadow tree it is at the top of.
const dom::Element* outer(const dom::Element* el) {
    if (const dom::Element* parent = el->parentElement()) return parent;
    const auto* root = dynamic_cast<const dom::ShadowRoot*>(el->parentNode());
    return root ? root->host() : nullptr;
}

bool contains(const dom::Element* around, const dom::Element* inner) {
    for (; inner; inner = outer(inner)) if (inner == around) return true;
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

// `source` is the wrapper of the button that did it, or null.
bool fire(const ev::Persistent& wrapper, const ev::Persistent& source, const char* type, bool opening, bool cancelable) {
    return fireToggleEvent(hostElementOf(wrapper.get()), type, !opening, opening, cancelable, source);
}

void hide(dom::Element* el, bool giveFocusBack, dom::Element* button = nullptr) {
    if (!entryOf(el)) return;
    ev::Persistent wrapper(hostElementValue(el)), source(hostElementValue(button));
    dom::Document* doc = el->document();
    // The ones opened from inside it go first.
    if (const std::string kind = kindOf(el); kind == "auto" || kind == "hint") {
        std::vector<dom::Element*> inner;
        for (const Entry& e : doc->topLayer())
            if (e.popover && e.element != el && kindOf(e.element) != "manual" && isWithin(el, e.element)) inner.push_back(e.element);
        for (auto it = inner.rbegin(); it != inner.rend(); ++it) if (doc->ownsNode(*it)) hide(*it, false);
    }
    fire(wrapper, source, "beforetoggle", false, false);
    const Entry* e = doc->ownsNode(el) ? entryOf(el) : nullptr;
    if (!e) return;
    dom::Element* back = e->focusBefore;
    // Focus goes back only when it is in what closes.
    const bool inside = contains(el, doc->activeElement());
    doc->removeFromTopLayer(el);
    queueToggleEvent(el, ToggleKind::Popover, true, false, source);
    if (giveFocusBack && inside && back && doc->ownsNode(back)) hostFocusElement(back);
}

// Every auto and hint popover (or `hintsOnly`) but those `keep` is inside.
void hideOthers(dom::Document* doc, const dom::Element* keep, const dom::Element* keepToo, bool giveFocusBack,
                bool hintsOnly = false) {
    std::vector<dom::Element*> open;
    for (const Entry& e : doc->topLayer()) {
        if (!e.popover) continue;
        const std::string kind = kindOf(e.element);
        if (hintsOnly ? kind == "hint" : kind != "manual") open.push_back(e.element);
    }
    for (auto it = open.rbegin(); it != open.rend(); ++it) {
        if (!doc->ownsNode(*it) || !entryOf(*it)) continue;
        if ((keep && isWithin(*it, keep)) || (keepToo && isWithin(*it, keepToo))) continue;
        hide(*it, giveFocusBack);
    }
}

// "" when it is shown or nothing stands in the way of trying again.
std::string show(dom::Element* el, dom::Element* invoker) {
    const std::string kind = kindOf(el);
    if (kind.empty()) return "NotSupportedError";
    if (entryOf(el)) return {};
    if (!dom::isConnected(el) || isParsedDocument(el->document()) || el->document()->isInTopLayer(el)) return "InvalidStateError";
    ev::Persistent wrapper(hostElementValue(el)), source(hostElementValue(invoker));
    dom::Document* doc = el->document();
    if (!fire(wrapper, source, "beforetoggle", true, true)) return {};
    if (!doc->ownsNode(el) || !dom::isConnected(el) || kindOf(el).empty() || entryOf(el)) return {};
    if (kind != "manual") hideOthers(doc, el, invoker, false, /*hintsOnly=*/kind == "hint");
    if (!doc->ownsNode(el) || entryOf(el)) return {};
    dom::Element* focused = doc->activeElement();
    doc->addPopover(el, invoker, focused == doc->body() ? nullptr : focused);
    queueToggleEvent(el, ToggleKind::Popover, false, true, source);
    // One that is a dialog too takes focus as a dialog does.
    dom::Element* f = el->hasAttribute("autofocus") ? el
                    : dom::isHtmlTag(el, "DIALOG") ? focusDelegateOf(el) : autofocusDelegateOf(el);
    if (!f && dom::isHtmlTag(el, "DIALOG")) f = el;
    if (f) hostFocusElement(f);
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

// A button's command, for the element its commandfor names. False when that
// is no command for such an element, which then hears of none.
bool runCommand(dom::Element* button, dom::Element* target) {
    const std::string command = buttonCommand(button);
    const bool custom = command.rfind("--", 0) == 0;
    const bool popover = command == "show-popover" || command == "toggle-popover" || command == "hide-popover";
    if (command.empty()) return false;
    if (popover && target->ns() != dom::Element::Namespace::HTML) return false;
    if (!custom && !popover && !dom::isHtmlTag(target, "DIALOG")) return false;

    ev::Persistent wrapper(hostElementValue(target)), source(hostElementValue(button));
    dom::CommandEvent evt("command");
    evt.setCommand(command);
    evt.setSource(button);
    evt.setIsTrusted(true);
    if (engine::Engine* eng = hostEngine()) eng->dispatchElementEvent(target, evt);

    target = hostElementOf(wrapper.get());
    button = hostElementOf(source.get());
    if (custom || evt.defaultPrevented() || !target || !button || !dom::isConnected(target)) return true;
    if (popover) {
        if (entryOf(target)) {
            if (command != "show-popover") hide(target, true, button);
        } else if (command != "hide-popover") {
            show(target, button);
        }
        return true;
    }
    runDialogCommand(target, button, command);
    return true;
}

// An InterestEvent at what the invoker names. False when it was prevented. The
// invoker and its wrapper live through it.
bool fireInterest(dom::Element* invoker, const char* type) {
    dom::Element* target = attrElement(invoker, "interestfor");
    if (!target) return true;
    const ev::Persistent source(hostElementValue(invoker)), keep(hostElementValue(target));
    ObjectBuilder init;
    init.set("cancelable", ev::fromBool(true));
    init.set("source", source.get());
    const ev::Persistent event(hostMakeEvent("InterestEvent", type, init.get()));
    if (!ev::isObject(event.get())) return true;
    EventTargetRef at;
    at.el = target;
    return ev::toBool(hostDispatchEvent(at, type, event.get(), /*trusted=*/true));
}

}  // namespace

std::string buttonCommand(const dom::Element* button) {
    const std::string command = button ? button->getAttribute("command") : std::string();
    if (command.rfind("--", 0) == 0) return command;
    const std::string known = lowered(command);
    for (const char* word : {"show-popover", "toggle-popover", "hide-popover", "show-modal", "close", "request-close"})
        if (known == word) return known;
    return {};
}

bool runButtonCommand(dom::Element* button) {
    if (dom::isHtmlTag(button, "BUTTON"))
        if (dom::Element* target = attrElement(button, "commandfor")) return runCommand(button, target);
    dom::Element* target = attrElement(button, "popovertarget");
    if (!target || kindOf(target).empty()) return false;
    const std::string action = lowered(button->getAttribute("popovertargetaction"));
    if (entryOf(target)) { if (action != "show") hide(target, true, button); }
    else if (action != "hide") show(target, button);
    return true;
}

void hidePopoversOutside(dom::Element* dialog) {
    if (dialog && dialog->document()) hideOthers(dialog->document(), dialog, nullptr, false);
}

void dismissPopovers(dom::Document* doc, dom::Element* pressed) {
    if (doc && !doc->topLayer().empty()) {
        // A press on the button that opened one leaves it to the button.
        dom::Element* opener = nullptr;
        for (const Entry& e : doc->topLayer())
            if (e.popover && e.invoker && doc->ownsNode(e.invoker) && contains(e.invoker, pressed)) opener = e.element;
        hideOthers(doc, pressed, opener, false);
    }
    if (doc && (!pressed || doc->ownsNode(pressed))) dismissDialog(doc, pressed);
}

dom::Element* interestTarget(dom::Element* invoker) { return attrElement(invoker, "interestfor"); }

bool showInterest(dom::Element* invoker) {
    const CompartmentScope scope(invoker->document());
    if (!scope.entered() || !fireInterest(invoker, "interest")) return false;
    if (!dom::isConnected(invoker)) return false;
    dom::Element* target = interestTarget(invoker);
    if (target && !kindOf(target).empty() && !entryOf(target)) show(target, invoker);
    return true;
}

bool loseInterest(dom::Element* invoker) {
    const CompartmentScope scope(invoker->document());
    if (!scope.entered()) return true;
    if (!fireInterest(invoker, "loseinterest")) return false;
    dom::Element* target = interestTarget(invoker);
    if (target && entryOf(target)) hide(target, false, invoker);
    return true;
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
        if (open && !want) hide(st->el, true, sourceIn(v));
        else if (!open && want) {
            if (const std::string error = show(st->el, sourceIn(v)); !error.empty()) return answer(error, "togglePopover");
        }
        st = hostNodeStateOfValue(wrapper.get());
        return ev::fromBool(st && st->el && entryOf(st->el));
    });
}

}  // namespace bro::bronze_host
