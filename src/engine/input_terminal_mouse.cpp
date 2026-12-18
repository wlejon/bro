// <terminal> mouse routing, and what the terminal asks of its host
// (ElTerminal::Host: the clipboard, the primary selection, opening links).
//
// The page sees every mouse event first, as for any element; a mousedown it
// cancels never reaches the terminal. A press the terminal takes (a
// selection gesture, a report to a program that tracks the mouse) captures
// the pointer: moves and the release go to that terminal wherever the
// pointer is, which is what lets a selection drag past the grid scroll it.
// The wheel goes to the terminal under the pointer unless the page cancels
// it; a terminal at the end of its history lets the page scroll instead.

#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "dom/document.h"
#include "dom/element.h"
#include "layout/el_terminal.h"
#include "platform/clipboard.h"
#include "platform/system_info.h"
#include "util/log.h"

#include <memory>
#include <string>

namespace bro::engine {

void installTerminalHost(bool headless) {
    // The clipboard is the one the page has (navigator.clipboard, execCommand,
    // the editing shortcuts): platform::setClipboardText / getClipboardText, in
    // headless as in a window, so a terminal's copy is the page's paste and the
    // other way round. The primary selection is the OS's only on X11/Wayland in
    // a window; everywhere else it falls back to this host-local string.
    auto primarySelection = std::make_shared<std::string>();
    layout::ElTerminal::Host h;
    h.writeClipboard = [headless, primarySelection](const std::string& text, bool primary) {
        if (!primary) return platform::setClipboardText(text);
        if (!headless && platform::clipboard().setPrimaryText(text)) return true;
        *primarySelection = text;
        return true;
    };
    h.readClipboard = [headless, primarySelection](bool primary) -> std::string {
        if (!primary) return platform::getClipboardText();
        if (!headless) {
            if (auto t = platform::clipboard().getPrimaryText()) return *t;
        }
        return *primarySelection;
    };
    if (headless) {
        h.openLink = [](const std::string&, const std::string&) {};  // headless opens nothing
    } else {
        h.openLink = [](const std::string& target, const std::string&) {
            std::string err;
            if (!platform::systemInfo().openUrl(target, &err)) LOG_WARN("terminal: could not open %s: %s", target.c_str(), err.c_str());
        };
    }
    // Headless frames run on virtual time: each shows what its terminals were
    // handed before it, not whatever their parser threads reached by then.
    h.settleFrames = headless;
    layout::ElTerminal::setHost(std::move(h));
}

void Engine::Impl::terminalMouseDown(dom::Element* target, float docX, float docY, int button, int mod, int clicks) {
    layout::ElTerminal* t = target ? target->terminalControl() : nullptr;
    if (!t) return;
    dom::ElementHandle handle(document_.get(), target);
    const layout::ElTerminal::MouseResult r = t->mouseDown(docX, docY, button, mod, clicks);
    if (!handle.get()) return;  // a linkactivate listener removed it
    if (r.capture) input_.terminalCapture.assign(document_.get(), target);
    if (r.pasteText) terminalPaste(*r.pasteText);
    if (r.handled) uiDirty_ = true;
}

void Engine::Impl::terminalMouseMove(dom::Element* target, dom::Element* prevHover, float docX, float docY) {
    const int mod = engine_.currentModState();
    if (dom::Element* cap = input_.terminalCapture.get()) {
        if (auto* t = cap->terminalControl()) t->mouseMove(docX, docY, mod);
        return;
    }
    if (prevHover && prevHover != target)
        if (auto* p = prevHover->terminalControl()) p->mouseLeave();
    if (auto* t = target ? target->terminalControl() : nullptr) t->mouseMove(docX, docY, mod);
}

void Engine::Impl::terminalMouseUp(float docX, float docY, int button) {
    dom::Element* cap = input_.terminalCapture.get();
    if (!cap) return;
    if (auto* t = cap->terminalControl()) t->mouseUp(docX, docY, button, engine_.currentModState());
    // Captured until every button the press holds is up.
    if (input_.pressedButtons == 0) input_.terminalCapture.reset();
    uiDirty_ = true;
}

bool Engine::Impl::terminalWheel(dom::Element* target, float docX, float docY, float dy) {
    layout::ElTerminal* t = target ? target->terminalControl() : nullptr;
    if (!t || dy == 0.0f) return false;
    return t->wheel(docX, docY, dy, engine_.currentModState());
}

} // namespace bro::engine
