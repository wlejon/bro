// HTMLDialogElement: `open`, `returnValue`, `show()`, `showModal()`,
// `close(returnValue)`, `requestClose(returnValue)` and their events
// (HTML §4.11.4).
//
// `open` reflects the attribute, and the UA stylesheet (default_styles.h)
// hides a dialog without it, so opening and closing is attribute work, with
// `beforetoggle` before it (opening can be prevented) and `toggle` in a task
// after it (host_toggle_events.h). The `close` event is queued as a task too,
// not fired inside close(): on the web a listener runs after the code that
// closed the dialog has finished.
//
// showModal() puts the dialog in its document's top layer as a modal entry
// (dom::Document::addToTopLayer): it paints above everything over its
// ::backdrop, matches :modal (fixed and centred by the UA sheet), and the rest
// of the page is inert: not hit-testable, not focusable. Either way of opening
// moves focus into the dialog, and closing gives it back to where it was: from
// a modal dialog always, from another when focus is still in it. Escape is a
// close request (Engine::requestTopLayerClose), answered here: a cancelable
// `cancel`, then close. closedby says which dialogs Escape closes, and whether
// a press outside one does (dismissDialog); a non-modal one, which is in no top
// layer, hears of Escape through a close watcher. Losing `open` by any other route (removeAttribute,
// `open = false`) or leaving the document takes the dialog out of the top
// layer too (Document::pruneTopLayer / notifyNodeRemoved).

#include "bronze_host/host_template.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_close_watcher.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_focus_delegate.h"
#include "bronze_host/host_fullscreen.h"
#include "bronze_host/host_popover.h"
#include "bronze_host/host_toggle_events.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/node_handle.h"
#include "dom/shadow_root.h"
#include "engine/engine.h"

#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

// By node id: what was focused before each dialog opened, restored on close.
std::unordered_map<uint64_t, dom::ElementHandle>& previouslyFocused() {
    static std::unordered_map<uint64_t, dom::ElementHandle> m;
    return m;
}

// By node id: the dialogs whose `cancel` is being heard. Asked to close again
// meanwhile, one fires no second.
std::unordered_set<uint64_t>& cancelling() {
    static std::unordered_set<uint64_t> s;
    return s;
}

HostNodeState* dialogState(Value self) {
    HostNodeState* st = hostNodeStateOfValue(self);
    return (st && st->el) ? st : nullptr;
}

// Modal = opened with showModal() and still in the top layer as such.
bool isModal(HostNodeState* st) {
    dom::Document* doc = st->el->document();
    return st->dialogModal && doc && doc->isInTopLayer(st->el);
}

// The dialogs opened, the newest last. `watcher` is the close watcher of a
// non-modal one, 0 for a modal one, which the top layer has.
struct OpenDialog {
    dom::ElementHandle dialog;
    uint64_t watcher = 0;
};
std::vector<OpenDialog>& openDialogs() {
    static auto* all = new std::vector<OpenDialog>();
    return *all;
}

// What closes it besides script, by its closedby: any, closerequest or none.
// One that says none of them is closed by Escape when it is modal.
std::string closedBy(dom::Element* el) {
    std::string by = el->getAttribute("closedby");
    for (char& c : by) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (by == "any" || by == "closerequest" || by == "none") return by;
    HostNodeState* st = dialogState(hostElementValue(el));
    return st && isModal(st) ? "closerequest" : "none";
}

void requestClose(const ev::Persistent& wrapper, const std::optional<std::string>& result, const ev::Persistent& source);

void noteClosed(const dom::Element* el) {
    std::erase_if(openDialogs(), [el](const OpenDialog& d) {
        const dom::Element* open = d.dialog.get();
        if (open && open != el) return false;
        if (d.watcher) removeCloseWatcher(d.watcher);
        return true;
    });
}

void noteOpened(dom::Element* el, bool modal) {
    noteClosed(el);
    OpenDialog d;
    d.dialog = dom::ElementHandle(el->document(), el);
    if (!modal) {
        const dom::ElementHandle handle = d.dialog;
        d.watcher = addCloseWatcher(
            el->document(),
            [handle] {
                dom::Element* dialog = handle.get();
                return dialog && dialog->hasAttribute("open") && dom::isConnected(dialog) && closedBy(dialog) != "none";
            },
            [handle] {
                if (dom::Element* dialog = handle.get())
                    requestClose(ev::Persistent(hostElementValue(dialog)), std::nullopt, ev::Persistent(ev::null()));
            });
    }
    openDialogs().push_back(std::move(d));
}

// Whether the pointer is in the border box of `el`; a press on the backdrop of
// a modal dialog has the dialog itself for its target.
bool pointerIsIn(dom::Element* el) {
    engine::Engine* eng = hostEngine();
    if (!eng) return true;
    const dom::AbsoluteRect box = dom::absoluteBorderBox(el);
    const float x = eng->getLastMouseX();
    const float y = eng->getLastMouseY() - static_cast<float>(eng->contentTop()) + el->document()->viewportScrollY();
    return x >= box.x && x < box.x + box.width && y >= box.y && y < box.y + box.height;
}

bool isOpenPopover(const dom::Element* el) {
    if (const dom::Document* doc = el->document())
        for (const auto& e : doc->topLayer())
            if (e.element == el && e.popover) return true;
    return false;
}

// Fire a simple, non-bubbling event at the dialog behind `wrapper`. The
// wrapper, not the element, is what the caller holds across the task: while
// it is rooted the element cannot be reclaimed.
bool fireSimple(const ev::Persistent& wrapper, const char* type, bool cancelable) {
    HostNodeState* st = hostNodeStateOfValue(wrapper.get());
    engine::Engine* eng = hostEngine();
    if (!st || !st->el || !eng) return true;
    dom::Event evt(type, /*bubbles=*/false, cancelable);
    evt.setIsTrusted(true);
    eng->dispatchElementEvent(st->el, evt);
    return !evt.defaultPrevented();
}

// Whether nothing prevented `cancel`; false as well while one is under way.
bool cancelAllowed(const ev::Persistent& wrapper) {
    HostNodeState* st = dialogState(wrapper.get());
    if (!st) return false;
    const uint64_t id = st->el->nodeId();
    if (!cancelling().insert(id).second) return false;
    const bool allowed = fireSimple(wrapper, "cancel", true);
    cancelling().erase(id);
    return allowed;
}

// Leaves the top layer (if in it) and gives focus back, when `always` or when
// focus is in the dialog.
void leaveTopLayer(dom::Element* el, bool always) {
    noteClosed(el);
    dom::Document* doc = el->document();
    auto& prev = previouslyFocused();
    auto it = prev.find(el->nodeId());
    dom::Element* restore = nullptr;
    if (it != prev.end()) {
        restore = it->second.get();
        prev.erase(it);
    }
    if (!doc) return;
    const bool inside = holdsFocusOf(el, doc->activeElement());
    doc->removeFromTopLayer(el);
    if (restore && restore->document() == doc && (always || inside)) hostFocusElement(restore);
    else if (inside) queueFocusFixup(doc);
}

void closeDialog(const ev::Persistent& wrapper, const std::optional<std::string>& result, const ev::Persistent& source) {
    HostNodeState* st = dialogState(wrapper.get());
    if (!st || !st->el->hasAttribute("open")) return;
    fireToggleEvent(st->el, "beforetoggle", true, false, false, source);
    st = dialogState(wrapper.get());
    if (!st || !st->el->hasAttribute("open")) return;
    queueToggleEvent(st->el, ToggleKind::Dialog, true, false, source);
    const bool wasModal = isModal(st);
    st->el->removeAttribute("open");
    st->dialogModal = false;
    if (result) st->dialogReturnValue = *result;
    leaveTopLayer(st->el, wasModal);
    postHostTask([wrapper]() { fireSimple(wrapper, "close", false); });
}

void requestClose(const ev::Persistent& wrapper, const std::optional<std::string>& result, const ev::Persistent& source) {
    HostNodeState* st = dialogState(wrapper.get());
    if (!st || !st->el->hasAttribute("open") || !dom::isConnected(st->el)) return;
    if (cancelAllowed(wrapper)) closeDialog(wrapper, result, source);
}

// HTML's dialog focusing steps: the dialog itself when it has `autofocus`,
// else its focus delegate, else the dialog.
void runDialogFocusingSteps(dom::Element* dialog) {
    dom::Document* doc = dialog->document();
    if (doc->isInert(dialog)) {
        queueFocusFixup(doc);
        return;
    }
    dom::Element* target = dialog->hasAttribute("autofocus") ? nullptr : focusDelegateOf(dialog);
    hostFocusElement(target ? target : dialog);
}

// Opens it. What stands in the way is said, for an InvalidStateError; null
// when nothing does, though a listener may still have prevented it.
const char* openDialog(const ev::Persistent& wrapper, bool modal, const ev::Persistent& source) {
    HostNodeState* st = dialogState(wrapper.get());
    if (!st) return nullptr;
    if (st->el->hasAttribute("open")) {
        if (isModal(st) == modal) return nullptr;
        return modal ? "the dialog is already open as a non-modal dialog" : "the dialog is already open as a modal dialog";
    }
    if (modal) {
        if (!st->el->document() || isParsedDocument(st->el->document())) return "the dialog's document is not shown";
        if (!dom::isConnected(st->el)) return "the dialog is not connected";
        if (isOpenPopover(st->el)) return "the dialog is already open as a popover";
    }
    if (!fireToggleEvent(st->el, "beforetoggle", false, true, true, source)) return nullptr;
    st = dialogState(wrapper.get());
    if (!st || !st->el->document() || st->el->hasAttribute("open")) return nullptr;
    if (modal && (!dom::isConnected(st->el) || isOpenPopover(st->el))) return nullptr;
    queueToggleEvent(st->el, ToggleKind::Dialog, false, true, source);

    dom::Document* doc = st->el->document();
    dom::Element* focused = doc->activeElement();
    if (focused == doc->body()) focused = nullptr;   // nothing was focused
    st->el->setAttribute("open", "");
    st->dialogModal = modal;
    previouslyFocused()[st->el->nodeId()] = dom::ElementHandle(doc, focused);
    if (modal) doc->addToTopLayer(st->el, /*modal=*/true, "open");
    noteOpened(st->el, modal);
    hidePopoversOutside(st->el);
    st = dialogState(wrapper.get());
    if (st && st->el->hasAttribute("open") && dom::isConnected(st->el)) runDialogFocusingSteps(st->el);
    return nullptr;
}

// Escape's close request, offered to each top-layer entry from the top.
bool topLayerCloseRequest(dom::Element* el) {
    if (popoverCloseRequest(el) || fullscreenCloseRequest(el)) return true;
    if (!dom::isHtmlTag(el, "DIALOG") || !el->hasAttribute("open") || closedBy(el) == "none") return false;
    requestClose(ev::Persistent(hostElementValue(el)), std::nullopt, ev::Persistent(ev::null()));
    return true;
}

// A button of no value leaves returnValue as it was.
std::optional<std::string> valueOf(const dom::Element* button) {
    if (!button || !button->hasAttribute("value")) return std::nullopt;
    return button->getAttribute("value");
}

std::optional<std::string> resultArgument(std::span<const Value> a) {
    const Value v = argAt(a, 0);
    if (ev::isUndefined(v)) return std::nullopt;
    return hostDomString(v);
}

Value openAnswer(Value self, bool modal) {
    const char* error = openDialog(ev::Persistent(self), modal, ev::Persistent(ev::null()));
    if (!error) return ev::undefined();
    return ev::throwValue(hostMakeDomError("InvalidStateError",
        std::string(modal ? "HTMLDialogElement.showModal: " : "HTMLDialogElement.show: ") + error));
}

}  // namespace

void closeDialogWith(dom::Element* dialog, dom::Element* button) {
    closeDialog(ev::Persistent(hostElementValue(dialog)), valueOf(button), ev::Persistent(ev::null()));
}

void runDialogCommand(dom::Element* dialog, dom::Element* button, const std::string& command) {
    const ev::Persistent wrapper(hostElementValue(dialog)), source(hostElementValue(button));
    if (command == "show-modal") {
        if (!dialog->hasAttribute("open")) openDialog(wrapper, true, source);
    } else if (command == "close") {
        closeDialog(wrapper, valueOf(button), source);
    } else {
        requestClose(wrapper, valueOf(button), source);
    }
}

void dismissDialog(dom::Document* doc, dom::Element* pressed) {
    dom::Element* newest = nullptr;
    for (const OpenDialog& d : openDialogs()) {
        dom::Element* el = d.dialog.get();
        if (el && el->document() == doc && el->hasAttribute("open") && dom::isConnected(el)) newest = el;
    }
    if (!newest || closedBy(newest) != "any") return;
    for (dom::Element* at = pressed; at;) {
        if (at == newest) {
            if (at != pressed || pointerIsIn(at)) return;
            break;
        }
        dom::Element* parent = at->parentElement();
        if (!parent)
            if (auto* root = dynamic_cast<dom::ShadowRoot*>(at->parentNode())) parent = root->host();
        at = parent;
    }
    requestClose(ev::Persistent(hostElementValue(newest)), std::nullopt, ev::Persistent(ev::null()));
}

void installDialogHooks(engine::Engine& engine) {
    openDialogs().clear();
    clearCloseWatchers();
    previouslyFocused().clear();
    cancelling().clear();
    installToggleEvents();
    engine.setTopLayerCloseRequestHandler(&topLayerCloseRequest);
}

void decorateDialogProto(ObjectBuilder& b) {
    b.accessor(
        "open",
        [](Value self, std::span<const Value>) -> Value {
            HostNodeState* st = dialogState(self);
            return ev::fromBool(st && st->el->hasAttribute("open"));
        },
        [](Value self, std::span<const Value> a) -> Value {
            HostNodeState* st = dialogState(self);
            if (!st) return ev::undefined();
            if (ev::toBool(argAt(a, 0))) {
                const bool was = st->el->hasAttribute("open");
                st->el->setAttribute("open", "");
                if (!was && st->el->document()) noteOpened(st->el, false);
            } else {
                const bool wasModal = isModal(st);
                st->el->removeAttribute("open");
                st->dialogModal = false;
                leaveTopLayer(st->el, wasModal);
            }
            return ev::undefined();
        });

    b.accessor(
        "returnValue",
        [](Value self, std::span<const Value>) -> Value {
            HostNodeState* st = dialogState(self);
            return ev::fromUtf8(st ? st->dialogReturnValue : std::string());
        },
        [](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent wrapper(self);
            std::string value = hostDomString(argAt(a, 0));
            if (HostNodeState* st = dialogState(wrapper.get())) st->dialogReturnValue = std::move(value);
            return ev::undefined();
        });

    b.def("show", 0, [](Value self, std::span<const Value>) -> Value { return openAnswer(self, false); });
    b.def("showModal", 0, [](Value self, std::span<const Value>) -> Value { return openAnswer(self, true); });

    b.def("close", 0, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent wrapper(self);
        closeDialog(wrapper, resultArgument(a), ev::Persistent(ev::null()));
        return ev::undefined();
    });
    // A cancelable `cancel` first; closing only if nobody prevented it.
    b.def("requestClose", 0, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent wrapper(self);
        requestClose(wrapper, resultArgument(a), ev::Persistent(ev::null()));
        return ev::undefined();
    });
}

}  // namespace bro::bronze_host
