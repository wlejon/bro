// Per-window input routing — the engine side of "a secondary window is a real
// window you can actually use".
//
// Every input event the event loop delivers carries a windowID. The main window keeps the
// full pipeline it always had (overlays → system panels → inspector → gizmo →
// scrollbars → app document); an event on a bro.window.open() secondary lands
// here instead and is dispatched against THAT window's isolated document,
// realm and input state. Nothing crosses over: a click in a palette window can
// never focus an element in the main app, and the main window's :hover, click
// streak, cursor and IME state are untouched by it.
//
// Coordinate spaces: a host window has no engine chrome. There is no menu-bar
// inset to fold out of the mouse y and no viewport scroll to add, so window
// space == content space == document space, and every event coordinate here is
// all three at once. (Contrast handleMouseDown's three-space dance.) Host
// surfaces are window-size units in v1, so there is no HiDPI factor to undo
// either.
//
// Main-window chrome is deliberately NOT consulted for hosts: overlays, system
// panels, the inspector, the gizmo and the viewport scrollbar are all primary-
// window furniture, as are pointer lock and the gamepad/"action" stream.
//
// Threading: these run on the main thread from the event loop or a headless
// injection seam, i.e. outside the frame's record/replay window, so mutating a
// host document here never races the raster worker.

#include "layout/svg_hit.h"
#include "engine/app_permissions.h"
#include "engine/focus_order.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/game_input.h"
#include "engine/input_common.h"
#include "engine/key_mapping.h"
#include "engine/overflow.h"
#include "engine/replaced_elements.h"
#include "engine/settings.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/el_input.h"
#include "layout/el_select.h"
#include "layout/top_layer_hit.h"
#include "layout/el_textarea.h"
#include "layout/key_handle_result.h"
#include "layout/layout_node_adapter.h"
#include "platform/keys.h"
#include "platform/wheel.h"
#include "platform/window.h"
#include "util/log.h"
#include "util/time.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace bro::engine {

namespace {
// Reported when a caller asks for the cursor of a window that no longer
// exists. Returned by reference, so it has to outlive the call.
const std::string kDefaultCursor = "default";
}  // namespace

// ---------------------------------------------------------------------------
// Small shared pieces
// ---------------------------------------------------------------------------

dom::Element* Engine::Impl::windowHostHitTest(WindowHost& h, float x, float y) {
    if (!h.document) return nullptr;
    auto* root = h.document->layoutRoot();
    if (!root) return nullptr;
    if (auto top = layout::hitTestTopLayer(h.document.get(), root, x, y, 0.0f, renderer_.get()); top.handled)
        return top.element;
    auto* node = htmlayout::layout::hitTest(root, x, y);
    auto* hit = layout::hitElement(node, x, y, 0.0f, renderer_.get());
    // The documentElement itself is "no target", matching iframeHitTest: a
    // press on empty page background focuses nothing.
    if (!hit || hit == h.document->documentElement()) return nullptr;
    return hit;
}

ControlContext Engine::Impl::windowHostControlContext(WindowHost& h) {
    return ControlContext{h.document.get(), renderer_.get(),
                          h.window.get(), &uiDirty_, /*overlays=*/nullptr,
                          OverlayContext::App, h.boxW, h.boxH};
}

void Engine::Impl::windowHostDispatch(WindowHost& h, dom::Element* el, dom::Event& evt) {
    if (!el) return;
    (void)h;
    dom::dispatchDomEvent(el, evt);
}

void Engine::Impl::windowHostDispatchInput(WindowHost& h, dom::Element* el,
                                     const std::string& data,
                                     const std::string& inputType,
                                     bool isComposing) {
    if (!el) return;
    dom::InputEvent evt("input");
    evt.setData(data);
    evt.setInputType(inputType);
    evt.setIsComposing(isComposing);
    evt.setIsTrusted(true);
    windowHostDispatch(h, el, evt);
    windowHostRepaint(h);
}

void Engine::Impl::windowHostDispatchComposition(WindowHost& h, dom::Element* el,
                                           const char* type,
                                           const std::string& data) {
    if (!el) return;
    dom::CompositionEvent evt(type, true, false);
    evt.setData(data);
    evt.setIsTrusted(true);
    windowHostDispatch(h, el, evt);
}

void Engine::Impl::windowHostDispatchFocus(WindowHost& h, dom::Element* oldEl,
                                     dom::Element* newEl) {
    if (oldEl == newEl) return;
    const dom::ElementHandle oldH(oldEl ? oldEl->document() : nullptr, oldEl);
    const dom::ElementHandle newH(newEl ? newEl->document() : nullptr, newEl);
    // Same four-event order as the app document's dispatchFocusEvents:
    // blur → focusout → focus → focusin.
    if (dom::Element* o = oldH.get()) {
        dom::FocusEvent evt("blur", false, false);
        evt.setRelatedTarget(newH.get());
        evt.setIsTrusted(true);
        windowHostDispatch(h, o, evt);
    }
    if (dom::Element* o = oldH.get()) {
        dom::FocusEvent evt("focusout", true, false);
        evt.setRelatedTarget(newH.get());
        evt.setIsTrusted(true);
        windowHostDispatch(h, o, evt);
    }
    if (dom::Element* n = newH.get()) {
        dom::FocusEvent evt("focus", false, false);
        evt.setRelatedTarget(oldH.get());
        evt.setIsTrusted(true);
        windowHostDispatch(h, n, evt);
    }
    if (dom::Element* n = newH.get()) {
        dom::FocusEvent evt("focusin", true, false);
        evt.setRelatedTarget(oldH.get());
        evt.setIsTrusted(true);
        windowHostDispatch(h, n, evt);
    }
}

// A host document only re-records when tickSubDoc says it is dirty, and a
// caret move or a focus ring change mutates no DOM at all. markDirty() here is
// the host's equivalent of markAppBaseDirty(): it is what makes the new caret
// actually appear on screen (and in the next capture()).
void Engine::Impl::windowHostRepaint(WindowHost& h) {
    if (h.document) h.document->markDirty();
    uiDirty_ = true;
}

void Engine::Impl::windowHostApplyKeyResult(WindowHost& h, dom::Element* el,
                                      const layout::KeyHandleResult& r) {
    if (r.dispatchChange) {
        dom::Event changeEvt("change");
        changeEvt.setIsTrusted(true);
        windowHostDispatch(h, el, changeEvt);
    }
    if (r.dispatchInput) windowHostDispatchInput(h, el, r.inputData, r.inputType);
    if (r.unfocus) {
        // Escape out of an edited field reports it, as in the app document.
        if (takeValueChange(el)) {
            dom::Event changeEvt("change");
            changeEvt.setIsTrusted(true);
            windowHostDispatch(h, el, changeEvt);
        }
        windowHostDispatchFocus(h, el, nullptr);
        if (h.document) h.document->setActiveElement(nullptr);
        safeStopTextInput(h.window.get());
    }
    if (r.handled) {
        windowHostRepaint(h);
        windowHostUpdateTextInputArea(h);
    }
}

const std::string& Engine::resolvedCursor(uint64_t hostId) const {
    if (hostId == 0) return impl_->input_.resolvedCursor;
    if (const WindowHost* h = impl_->windowHosts_->byId(hostId)) return h->resolvedCursor;
    return kDefaultCursor;
}

void Engine::Impl::windowHostUpdateCursor(WindowHost& h, dom::Element* target) {
    std::string css;
    if (target) {
        const auto& cs = target->computedStyle();
        auto it = cs.find("cursor");
        if (it != cs.end()) css = it->second;
    }
    platform::CursorShape shape = cursorShapeFromCss(css);
    h.resolvedCursor = cursorShapeName(shape);
    // A window's Cursor caches the last shape PER WINDOW (platform/window.h), so
    // setting the host's cursor cannot disturb the main window's, and a
    // repeated shape costs nothing. Pointer lock is main-window-only in v1, so
    // there is no relative-mouse-mode case to skip here.
    if (displayMode_ == DisplayMode::Windowed && h.window)
        h.window->cursor().setShape(shape);
}

// ---------------------------------------------------------------------------
// Mouse
// ---------------------------------------------------------------------------

void Engine::hostMouseDown(uint64_t hostId, float x, float y, int platformButton) {
    WindowHost* hp = impl_->windowHosts_->byId(hostId);
    if (!hp || !hp->document) return;
    WindowHost& h = *hp;
    notePersonActed();

    const float prevX = h.lastMouseX, prevY = h.lastMouseY;
    h.lastMouseX = x;
    h.lastMouseY = y;
    const int button = platformToDomButton(platformButton);
    h.pressedButtons |= domButtonMask(button);

    dom::Document::noteInputModality(false);   // a click does not show :focus-visible

    // A press moves the caret or the focus; either way an in-progress
    // composition in THIS window commits first (browser behaviour).
    impl_->windowHostCommitComposition(h);

    dom::Element* target = impl_->windowHostHitTest(h, x, y);
    const int mod = currentModState();
    if (impl_->iframeHandleMouseDown(target, x, y, button, x - prevX, y - prevY, mod)) {
        impl_->windowHostRepaint(h);
        return;
    }

    dom::MouseEvent evt("mousedown");
    populateMouseEvent(evt, x, y, button, h.pressedButtons,
                       x - prevX, y - prevY, /*scrollY=*/0.0f, mod,
                       /*contentTop=*/0.0f);
    if (target) applyMouseOffset(evt, target);

    PressIntent intent;
    intent.ordinal = pressOrdinal(h.mouseState, target, x, y,
                                  impl_->clickClockMs(),
                                  impl_->input_.config.doubleClickThresholdMs,
                                  impl_->input_.config.doubleClickDistancePx);
    intent.extend = (mod & platform::kmod::Shift) != 0;

    // Drag-selection inside this window's text controls. Per-window, so a drag
    // in a palette window cannot extend a selection in the main app.
    h.controlDragElement.reset();
    if (button == 0 && isCaretControl(target))
        h.controlDragElement.assign(h.document.get(), target);

    ControlContext cctx = impl_->windowHostControlContext(h);
    impl_->dispatchPointerAlias("pointerdown", target, evt, h.document.get());
    dispatchDocMousePress(cctx, h.mouseState, target, evt, x, y, intent);
    impl_->windowHostUpdateTextInputArea(h);
    impl_->windowHostRepaint(h);
}

void Engine::hostMouseUp(uint64_t hostId, float x, float y, int platformButton) {
    WindowHost* hp = impl_->windowHosts_->byId(hostId);
    if (!hp || !hp->document) return;
    WindowHost& h = *hp;

    const float prevX = h.lastMouseX, prevY = h.lastMouseY;
    h.lastMouseX = x;
    h.lastMouseY = y;
    const int button = platformToDomButton(platformButton);
    h.pressedButtons &= ~domButtonMask(button);
    if (button == 0) h.controlDragElement.reset();

    dom::Element* target = impl_->windowHostHitTest(h, x, y);
    const int mod = currentModState();

    // A release over a range slider ends its drag (the app document does the
    // same in handleMouseUp).
    if (auto* input = getElInput(h.document->activeElement());
        input && input->isDragging()) {
        input->setDragging(false);
        dom::Event changeEvt("change");
        changeEvt.setIsTrusted(true);
        impl_->windowHostDispatch(h, h.document->activeElement(), changeEvt);
    }

    // An element that holds the pointer hears of the release wherever it is.
    if (!pointerCaptureFor(kMousePointerId) &&
        impl_->iframeHandleMouseUp(target, x, y, button, x - prevX, y - prevY, mod)) {
        impl_->windowHostRepaint(h);
        return;
    }

    dom::MouseEvent upEvt("mouseup");
    populateMouseEvent(upEvt, x, y, button, h.pressedButtons,
                       x - prevX, y - prevY, /*scrollY=*/0.0f, mod,
                       /*contentTop=*/0.0f);
    if (target) applyMouseOffset(upEvt, target);

    ControlContext cctx = impl_->windowHostControlContext(h);
    impl_->dispatchPointerAlias("pointerup", target, upEvt, h.document.get());
    // Follows up with click / dblclick / contextmenu against this window's own
    // click streak.
    dispatchDocMouseRelease(cctx, h.mouseState, target, upEvt,
                            x, y, button, h.pressedButtons, mod,
                            x - prevX, y - prevY, x, y,
                            impl_->clickClockMs(),
                            impl_->input_.config.doubleClickThresholdMs,
                            impl_->input_.config.doubleClickDistancePx);
    impl_->windowHostRepaint(h);
}

void Engine::Impl::hostSetHover(WindowHost& h, dom::Element* target, float x, float y, float xrel, float yrel) {
    dom::Element* prevHover = h.hoveredElement.get();
    if (target == prevHover && (target || !h.hoveredElement.held())) return;
    iframeClearHover(prevHover);
    const int mod = engine_.currentModState();
    // In setAppHover's order: out, leave (innermost first), over, enter
    // (outermost first), each pointer event before its mouse twin.
    auto fire = [&](const char* pointerType, const char* mouseType, dom::Element* el, bool bubbles,
                    dom::Element* related) {
        for (const char* type : {pointerType, mouseType}) {
            dom::MouseEvent evt(type, bubbles, bubbles);
            populateMouseEvent(evt, x, y, -1, h.pressedButtons, xrel, yrel,
                               0.0f, mod, 0.0f);
            evt.setRelatedTarget(related);
            applyMouseOffset(evt, el);
            if (type == pointerType) describePointer(evt);
            windowHostDispatch(h, el, evt);
        }
    };
    std::vector<dom::Element*> left, entered;
    for (dom::Element* e = prevHover; e; e = e->parentElement()) left.push_back(e);
    for (dom::Element* e = target; e; e = e->parentElement()) entered.push_back(e);
    while (!left.empty() && !entered.empty() && left.back() == entered.back()) {
        left.pop_back();
        entered.pop_back();
    }
    if (prevHover) fire("pointerout", "mouseout", prevHover, true, target);
    for (dom::Element* e : left) fire("pointerleave", "mouseleave", e, false, target);
    if (target) fire("pointerover", "mouseover", target, true, prevHover);
    for (auto it = entered.rbegin(); it != entered.rend(); ++it)
        fire("pointerenter", "mouseenter", *it, false, prevHover);

    // :hover restyle. recordHostedDoc points ElementRefAdapter at
    // h.hoveredElement before resolving this document, so the pseudo-class
    // resolves per window with no cross-talk. Both endpoints are marked so
    // the leaving element loses its highlight too.
    if (prevHover) prevHover->markDirty();
    if (target) target->markDirty();
    h.hoveredElement.assign(h.document.get(), target);
    windowHostRepaint(h);
}

void Engine::hostMouseMove(uint64_t hostId, float x, float y,
                           float xrel, float yrel) {
    WindowHost* hp = impl_->windowHosts_->byId(hostId);
    if (!hp || !hp->document) return;
    WindowHost& h = *hp;

    const int mod = currentModState();
    // pointermove to what holds the pointer, which may have nothing under it
    // here, or else to `target`; then mousemove to `target`.
    auto tellMove = [&](dom::Element* target, bool inFrame) {
        if (inFrame && !pointerCaptureFor(kMousePointerId)) return;
        dom::MouseEvent moveEvt("mousemove", true, true);
        populateMouseEvent(moveEvt, x, y, -1, h.pressedButtons, xrel, yrel,
                           0.0f, mod, 0.0f);
        if (target) applyMouseOffset(moveEvt, target);
        impl_->dispatchPointerAlias("pointermove", target, moveEvt, h.document.get());
        if (target && !inFrame) impl_->windowHostDispatch(h, target, moveEvt);
    };

    // Drag-selection inside a host text control: extend the control's own
    // selection to the pointer. Holds the pointer the way a scrollbar drag
    // does, so it runs before ordinary hover/move handling.
    if (auto* dragEl = h.controlDragElement.get()) {
        if (auto* input = getElInput(dragEl)) {
            input->caretToPoint(x, y, /*extend=*/true);
        } else if (auto* ta = getElTextarea(dragEl)) {
            ta->caretToPoint(x, y, /*extend=*/true);
        }
        tellMove(impl_->windowHostHitTest(h, x, y), false);
        h.lastMouseX = x;
        h.lastMouseY = y;
        impl_->windowHostRepaint(h);
        return;
    }

    dom::Element* target = impl_->windowHostHitTest(h, x, y);
    h.pointerIn = true;
    impl_->hostSetHover(h, target, x, y, xrel, yrel);

    // Per-window CSS cursor. Re-resolved on every move, not just hover
    // changes: a restyle can change the computed cursor with the hit target
    // unchanged.
    impl_->windowHostUpdateCursor(h, h.hoveredElement.get());

    tellMove(target, target && impl_->iframeHandleMouseMove(target, x, y, xrel, yrel, mod));

    h.lastMouseX = x;
    h.lastMouseY = y;
}

// ---------------------------------------------------------------------------
// Touch
// ---------------------------------------------------------------------------

TouchInput* Engine::hostTouch(uint64_t hostId) {
    WindowHost* h = impl_->windowHosts_->byId(hostId);
    if (!h) return nullptr;
    if (!h->touch) h->touch = std::make_unique<TouchInput>(*this, h);
    return h->touch.get();
}

dom::Element* Engine::hostHitTest(WindowHost& h, float x, float y) { return impl_->windowHostHitTest(h, x, y); }

void Engine::hostTapAsMouse(WindowHost& h, float x, float y) {
    if (!h.document) return;
    dom::Element* target = impl_->windowHostHitTest(h, x, y);
    const int mod = currentModState();
    const double nowMs = impl_->clickClockMs();
    const EngineInputState& in = impl_->input_;
    ControlContext cctx = impl_->windowHostControlContext(h);

    dom::MouseEvent downEvt("mousedown");
    populateMouseEvent(downEvt, x, y, 0, /*buttons=*/1, 0.0f, 0.0f, 0.0f, mod, 0.0f);
    if (target) applyMouseOffset(downEvt, target);
    PressIntent intent;
    intent.ordinal = pressOrdinal(h.mouseState, target, x, y, nowMs, in.config.doubleClickThresholdMs,
                                  in.config.doubleClickDistancePx);
    dispatchDocMousePress(cctx, h.mouseState, target, downEvt, x, y, intent);

    dom::MouseEvent upEvt("mouseup");
    populateMouseEvent(upEvt, x, y, 0, /*buttons=*/0, 0.0f, 0.0f, 0.0f, mod, 0.0f);
    if (target) applyMouseOffset(upEvt, target);
    dispatchDocMouseRelease(cctx, h.mouseState, target, upEvt, x, y, /*button=*/0, /*buttons=*/0, mod, 0.0f, 0.0f,
                            x, y, nowMs, in.config.doubleClickThresholdMs, in.config.doubleClickDistancePx);
    impl_->windowHostUpdateTextInputArea(h);
    impl_->windowHostRepaint(h);
}

// ---------------------------------------------------------------------------
// Keyboard
// ---------------------------------------------------------------------------

void Engine::Impl::windowHostAdvanceFocus(WindowHost& h, bool reverse) {
    if (!h.document) return;
    windowHostCommitComposition(h);

    if (auto* nextEl = nextTabStop(*h.document, h.document->activeElement(), reverse)) windowHostFocus(h, nextEl);
}

void Engine::Impl::windowHostFocus(WindowHost& h, dom::Element* nextEl) {
    auto* activeEl = h.document->activeElement();
    if (auto* prevInput = getElInput(activeEl)) prevInput->setFocused(false);
    if (auto* prevTa = getElTextarea(activeEl)) prevTa->setFocused(false);

    h.document->setActiveElement(nextEl);
    windowHostDispatchFocus(h, activeEl, nextEl);

    auto* newInput = getElInput(nextEl);
    auto* newTa = getElTextarea(nextEl);
    if (newInput) {
        newInput->setFocused(true);
        if (newInput->isTextType(nextEl)) {
            newInput->selectAll();
            safeStartTextInput(h.window.get());
        } else {
            safeStopTextInput(h.window.get());
        }
    } else if (newTa) {
        newTa->setFocused(true);
        if (newTa->selectionStart() == 0 && newTa->selectionEnd() == 0)
            newTa->setCursorPos(static_cast<int>(dom::editText(nextEl).size()));
        safeStartTextInput(h.window.get());
    } else {
        safeStopTextInput(h.window.get());
    }

    windowHostUpdateTextInputArea(h);
    windowHostRepaint(h);
}

void Engine::Impl::windowHostScriptFocus(WindowHost& h, dom::Element* oldEl, dom::Element* newEl) {
    if (!h.document) return;
    // Handles: a listener of what is told here may remove and free either.
    dom::ElementHandle was(h.document.get(), oldEl), next(h.document.get(), newEl);
    windowHostCommitComposition(h);
    if (dom::Element* el = was.get(); el && takeValueChange(el)) {
        dom::Event changeEvt("change");
        changeEvt.setIsTrusted(true);
        windowHostDispatch(h, el, changeEvt);
    }
    if (!h.document) return;
    if (auto* input = getElInput(was.get())) input->setFocused(false);
    if (auto* ta = getElTextarea(was.get())) ta->setFocused(false);

    dom::Element* el = next.get();
    if (el) ensureReplacedElements(el);
    armValueChange(el);
    bool typing = false;
    if (auto* input = getElInput(el)) {
        input->setFocused(true);
        typing = input->isTextType(el);
        if (typing && input->selectionStart() == 0 && input->selectionEnd() == 0)
            input->setCursorPos(static_cast<int>(dom::editText(el).size()));
    } else if (auto* ta = getElTextarea(el)) {
        ta->setFocused(true);
        typing = true;
        if (ta->selectionStart() == 0 && ta->selectionEnd() == 0)
            ta->setCursorPos(static_cast<int>(dom::editText(el).size()));
    }
    if (typing) safeStartTextInput(h.window.get());
    else safeStopTextInput(h.window.get());
    windowHostUpdateTextInputArea(h);
    windowHostRepaint(h);
}

void Engine::hostKeyDown(uint64_t hostId, int keycode, int scancode, int mod,
                         bool repeat) {
    WindowHost* hp = impl_->windowHosts_->byId(hostId);
    if (!hp || !hp->document) return;
    WindowHost& h = *hp;
    if (!repeat) notePersonActed();
    impl_->input_.dropTextAfterKeyDown = false;

    // The physical keyboard is one device shared by every window: keep the
    // modifier/held-key bookkeeping that feeds simulated modifier state and
    // polled action queries current no matter which window has focus.
    impl_->input_.heldModifierMask |= modifierBitForKeycode(keycode);
    impl_->gameInput_->noteKeyHeld(keycode, keycodeToWebKey(keycode, mod));

    // System hotkeys stay GLOBAL — F8 (or whatever the user bound) toggles the
    // perf/settings panels while a secondary window has focus, exactly as it
    // does from the main one, unless this window's page cancels the keydown.
    // The panels themselves render on the main window.
    if (!impl_->globalHotkeyAction(keycode, mod, repeat).empty()) {
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        dom::Element* target = h.document->activeElement();
        if (!target) target = h.document->body();
        if (target) impl_->windowHostDispatch(h, target, evt);
        if (!evt.defaultPrevented()) impl_->handleGlobalHotkey(keycode, mod, repeat);
        return;
    }

    // A caret-moving or command key commits an in-progress composition first.
    namespace kc = platform::kc;
    if (platform::hasPrimaryMod(mod) ||
        keycode == kc::Left || keycode == kc::Right ||
        keycode == kc::Up || keycode == kc::Down ||
        keycode == kc::Home || keycode == kc::End ||
        keycode == kc::Backspace || keycode == kc::Delete ||
        keycode == kc::Return || keycode == kc::KpEnter ||
        keycode == kc::Tab || keycode == kc::Escape) {
        impl_->windowHostCommitComposition(h);
    }

    // Tab: dispatch first, advance focus within THIS document unless prevented.
    if (keycode == kc::Tab) {
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        dom::Element* target = h.document->activeElement();
        if (!target) target = h.document->body();
        if (target) impl_->windowHostDispatch(h, target, evt);
        if (!evt.defaultPrevented()) impl_->windowHostAdvanceFocus(h, (mod & platform::kmod::Shift) != 0);
        return;
    }

    // The Preferences chord, unless this window's page takes it (input_keyboard.cpp).
    if (impl_->isPreferencesChord(keycode, mod)) {
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        dom::Element* target = h.document->activeElement();
        if (!target) target = h.document->body();
        if (target) impl_->windowHostDispatch(h, target, evt);
        if (!evt.defaultPrevented() && !repeat && impl_->settings_) {
            impl_->systemPanels_->toggleSettings();
            impl_->uiDirty_ = true;
        }
        return;
    }

    // Escape with a top layer or a close watcher: a close request to the newest.
    if (keycode == kc::Escape &&
        (!h.document->topLayer().empty() || hostRuntimeBridge().hasCloseWatchers(h.document.get()))) {
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        dom::Element* target = h.document->activeElement();
        if (!target) target = h.document->body();
        if (target) impl_->windowHostDispatch(h, target, evt);
        if (!evt.defaultPrevented() && !repeat) requestTopLayerClose(h.document.get());
        return;
    }

    // Delegate to this window's focused control.
    auto* activeEl = h.document->activeElement();
    layout::KeyHandleResult result;
    if (auto* input = getElInput(activeEl); input && input->isFocused()) {
        result = input->handleKeyDown(activeEl, keycode, mod);
    } else if (auto* ta = getElTextarea(activeEl); ta && ta->isFocused()) {
        result = ta->handleKeyDown(activeEl, keycode, mod);
    }
    if (result.handled) {
        impl_->windowHostApplyKeyResult(h, activeEl, result);
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        impl_->windowHostDispatch(h, activeEl, evt);
        return;
    }

    // Default: the focused element, else body. Cancelled, its text is dropped (engine.h).
    auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
    dom::Element* target = activeEl ? activeEl : h.document->body();
    if (target) impl_->windowHostDispatch(h, target, evt);
    if (evt.defaultPrevented()) impl_->input_.dropTextAfterKeyDown = keyTypesText(evt);
}

void Engine::hostKeyUp(uint64_t hostId, int keycode, int scancode, int mod,
                       bool repeat) {
    WindowHost* hp = impl_->windowHosts_->byId(hostId);
    if (!hp || !hp->document) return;
    WindowHost& h = *hp;
    impl_->input_.dropTextAfterKeyDown = false;

    impl_->input_.heldModifierMask &= ~modifierBitForKeycode(keycode);
    impl_->gameInput_->noteKeyReleased(keycode);

    auto evt = makeKeyboardEvent("keyup", keycode, scancode, mod, repeat);
    auto* activeEl = h.document->activeElement();
    bool focusedControl = false;
    if (auto* input = getElInput(activeEl)) focusedControl = input->isFocused();
    if (auto* ta = getElTextarea(activeEl)) focusedControl = focusedControl || ta->isFocused();
    if (getElSelect(activeEl)) focusedControl = true;
    dom::Element* target = focusedControl ? activeEl : h.document->body();
    if (target) impl_->windowHostDispatch(h, target, evt);
}

void Engine::hostTextInput(uint64_t hostId, const std::string& text) {
    WindowHost* hp = impl_->windowHosts_->byId(hostId);
    if (!hp || !hp->document) return;
    WindowHost& h = *hp;
    if (impl_->input_.dropTextAfterKeyDown) {
        impl_->input_.dropTextAfterKeyDown = false;
        return;
    }
    if (isControlChar(text)) return;

    auto* activeEl = h.document->activeElement();

    // A TEXT_INPUT arriving mid-composition is the IME commit: replace the
    // preedit with the committed text and close the composition with Chrome's
    // observable order (compositionupdate → input → compositionend).
    {
        layout::KeyHandleResult commit;
        if (auto* ta = getElTextarea(activeEl);
            ta && ta->isFocused() && ta->isComposing()) {
            commit = ta->compositionCommit(activeEl, text);
        } else if (auto* input = getElInput(activeEl);
                   input && input->isFocused() && input->isComposing()) {
            commit = input->compositionCommit(activeEl, text);
        }
        if (commit.handled) {
            impl_->windowHostDispatchComposition(h, activeEl, "compositionupdate", text);
            impl_->windowHostDispatchInput(h, activeEl, text, "insertCompositionText", true);
            impl_->windowHostDispatchComposition(h, activeEl, "compositionend", text);
            impl_->windowHostRepaint(h);
            impl_->windowHostUpdateTextInputArea(h);
            return;
        }
    }

    layout::KeyHandleResult result;
    if (auto* ta = getElTextarea(activeEl); ta && ta->isFocused()) {
        result = ta->handleTextInput(activeEl, text);
    } else if (auto* input = getElInput(activeEl); input && input->isFocused()) {
        result = input->handleTextInput(activeEl, text);
    }
    if (result.handled) impl_->windowHostApplyKeyResult(h, activeEl, result);
}

// ---------------------------------------------------------------------------
// IME
// ---------------------------------------------------------------------------

void Engine::Impl::windowHostCommitComposition(WindowHost& h) {
    if (!h.document) return;
    auto* activeEl = h.document->activeElement();
    layout::KeyHandleResult r;
    std::string data;
    if (auto* input = getElInput(activeEl);
        input && input->isFocused() && input->isComposing()) {
        data = input->compositionText();
        r = input->compositionCommit(activeEl, data);
    } else if (auto* ta = getElTextarea(activeEl);
               ta && ta->isFocused() && ta->isComposing()) {
        data = ta->compositionText();
        r = ta->compositionCommit(activeEl, data);
    } else {
        return;
    }
    if (!r.handled) return;
    windowHostDispatchComposition(h, activeEl, "compositionupdate", data);
    windowHostDispatchInput(h, activeEl, data, "insertCompositionText", true);
    windowHostDispatchComposition(h, activeEl, "compositionend", data);
    windowHostRepaint(h);
    windowHostUpdateTextInputArea(h);
}

void Engine::hostTextEditing(uint64_t hostId, const std::string& text,
                             int start, int /*length*/) {
    WindowHost* hp = impl_->windowHosts_->byId(hostId);
    if (!hp || !hp->document) return;
    WindowHost& h = *hp;

    auto* activeEl = h.document->activeElement();
    auto* input = getElInput(activeEl);
    auto* ta = getElTextarea(activeEl);
    const bool inputOk = input && input->isFocused();
    const bool taOk = !inputOk && ta && ta->isFocused();
    if (!inputOk && !taOk) return;

    const bool wasComposing = inputOk ? input->isComposing() : ta->isComposing();

    if (text.empty()) {
        // Empty editing event: the composition ended without a commit.
        if (!wasComposing) return;
        layout::KeyHandleResult r = inputOk ? input->compositionCancel(activeEl)
                                            : ta->compositionCancel(activeEl);
        if (!r.handled) return;
        impl_->windowHostDispatchComposition(h, activeEl, "compositionupdate", "");
        impl_->windowHostDispatchInput(h, activeEl, "", "insertCompositionText", true);
        impl_->windowHostDispatchComposition(h, activeEl, "compositionend", "");
        impl_->windowHostRepaint(h);
        impl_->windowHostUpdateTextInputArea(h);
        return;
    }

    // compositionstart.data is the text the composition replaces.
    std::string replacedSel;
    if (!wasComposing)
        replacedSel = inputOk ? input->selectedText() : ta->selectedText();

    layout::KeyHandleResult r = inputOk
        ? input->compositionUpdate(activeEl, text, start)
        : ta->compositionUpdate(activeEl, text, start);
    if (!r.handled) return;

    if (!wasComposing)
        impl_->windowHostDispatchComposition(h, activeEl, "compositionstart", replacedSel);
    impl_->windowHostDispatchComposition(h, activeEl, "compositionupdate", text);
    impl_->windowHostDispatchInput(h, activeEl, text, "insertCompositionText", true);
    impl_->windowHostRepaint(h);
    impl_->windowHostUpdateTextInputArea(h);
}

void Engine::Impl::windowHostUpdateTextInputArea(WindowHost& h) {
    if (!h.window || !h.document) return;
    auto* activeEl = h.document->activeElement();
    float x = 0, y = 0, w = 0, ht = 0;
    bool have = false;
    if (auto* input = getElInput(activeEl);
        input && input->isFocused() && input->isTextType(activeEl)) {
        have = input->caretRect(x, y, w, ht);
    } else if (auto* ta = getElTextarea(activeEl); ta && ta->isFocused()) {
        have = ta->caretRect(x, y, w, ht);
    }
    if (!have) return;
    // No engine inset to fold back in: a host window's control-draw space IS
    // its window space.
    h.window->textInput().setArea(static_cast<int>(std::lround(x)),
                                  static_cast<int>(std::lround(y)),
                                  static_cast<int>(std::lround(std::max(1.0f, w))),
                                  static_cast<int>(std::lround(std::max(1.0f, ht))), 0);
}

// ---------------------------------------------------------------------------
// Wheel
// ---------------------------------------------------------------------------

void Engine::hostWheel(uint64_t hostId, float x, float y, float dx, float dy) {
    WindowHost* hp = impl_->windowHosts_->byId(hostId);
    if (!hp || !hp->document) return;
    WindowHost& h = *hp;

    dom::Element* target = impl_->windowHostHitTest(h, x, y);

    platform::shiftWheelToHorizontal(dx, dy, (currentModState() & platform::kmod::Shift) != 0);
    const float pxPerTick = impl_->input_.config.scrollSpeed;
    const float pxX = platform::wheelDeltaToPixels(dx, pxPerTick);
    const float pxY = platform::wheelDeltaToPixels(dy, pxPerTick);

    if (target && target->iframeDoc() && impl_->iframeHandleWheel(target, x, y, pxX, pxY, currentModState())) return;

    if (target) {
        dom::WheelEvent wheelEvt("wheel", true, true);
        populateMouseEvent(wheelEvt, x, y, -1, h.pressedButtons, 0.0f, 0.0f,
                           0.0f, currentModState(), 0.0f);
        // The event loop's positive wheel y is "scroll up"; the DOM's positive deltaY is
        // "toward the bottom of the content". Negate, as handleWheel does. Its
        // positive x is already the DOM's "toward the right".
        wheelEvt.setDeltaX(static_cast<double>(pxX));
        wheelEvt.setDeltaY(static_cast<double>(-pxY));
        wheelEvt.setDeltaZ(0.0);
        wheelEvt.setDeltaMode(dom::WheelEvent::DOM_DELTA_PIXEL);
        applyMouseOffset(wheelEvt, target);
        impl_->windowHostDispatch(h, target, wheelEvt);
        if (wheelEvt.defaultPrevented()) {
            return;
        }
    }

    // Default scroll: the nearest scrollable overflow ancestor on each axis,
    // with the same browser-style chaining the app document uses (fall through
    // to the next scroller when this one is pinned at that edge).
    auto notify = [&](dom::Element* el, bool moved) {
        if (!el || !moved) return;
        dom::Event scrollEvt("scroll", false, false);
        scrollEvt.setIsTrusted(true);
        impl_->windowHostDispatch(h, el, scrollEvt);
    };
    bool movedX = false, movedY = false;
    dom::Element* scrolledX = wheelScrollChain(target, true, pxX, movedX);
    notify(scrolledX, movedX);
    // A horizontal delta nothing took may still be a vertical swipe in
    // disguise (platform::verticalWheelDelta); one that was taken is not.
    const float pxV = scrolledX ? pxY
        : platform::wheelDeltaToPixels(platform::verticalWheelDelta(dx, dy), pxPerTick);
    dom::Element* scrolledY = wheelScrollChain(target, false, -pxV, movedY);
    notify(scrolledY, movedY);
    impl_->windowHostRepaint(h);
}

// ---------------------------------------------------------------------------
// Drag & drop
// ---------------------------------------------------------------------------

void Engine::Impl::windowHostDispatchDrop(WindowHost& h, float x, float y,
                                    const std::vector<std::string>* paths,
                                    const std::string* text) {
    dom::Element* target = windowHostHitTest(h, x, y);
    if (!target) target = h.document->body();
    if (!target) return;

    const dom::ElementHandle keep(h.document.get(), target);
    bool taken = false;
    for (const char* type : {"dragenter", "dragover", "drop"}) {
        if (!keep.get()) return;
        dom::DragEvent evt(type, true, true);
        if (paths) for (const auto& p : *paths) evt.addFile(p);
        if (text) evt.setDataText(*text);
        evt.setClientX(x);
        evt.setClientY(y);
        evt.setIsTrusted(true);
        windowHostDispatch(h, target, evt);
        taken = evt.defaultPrevented();
    }
    if (text && !taken && keep.get()) windowHostInsertDropped(h, target, *text, x, y);
}

void Engine::Impl::windowHostInsertDropped(WindowHost& h, dom::Element* el, const std::string& text, float x,
                                           float y) {
    if (text.empty() || el->hasAttribute("disabled") || el->hasAttribute("readonly")) return;
    if (auto* in = getElInput(el); in ? !in->isTextType(el) : !getElTextarea(el)) return;
    const dom::ElementHandle keep(h.document.get(), el);
    windowHostCommitComposition(h);
    if (keep.get() && h.document->activeElement() != el) windowHostFocus(h, el);
    if (!keep.get()) return;
    if (auto* in = getElInput(el)) in->caretToPoint(x, y, /*extend=*/false);
    else if (auto* ta = getElTextarea(el)) ta->caretToPoint(x, y, /*extend=*/false);
    if (!editAllowed(el, "insertFromDrop", text) || h.document->activeElement() != el) return;
    layout::KeyHandleResult r;
    if (auto* in = getElInput(el)) r = in->pasteText(el, text);
    else if (auto* ta = getElTextarea(el)) r = ta->pasteText(el, text);
    if (!r.handled) return;
    r.inputType = "insertFromDrop";
    windowHostApplyKeyResult(h, el, r);
}

void Engine::hostDropFile(uint64_t hostId, const std::vector<std::string>& paths,
                          float x, float y) {
    WindowHost* hp = impl_->windowHosts_->byId(hostId);
    if (!hp || !hp->document) return;
    if (paths.empty()) return;
    // Dropped on one of the app's windows: the app's (app_permissions.h).
    appPermissions().grantPicked(paths);
    impl_->windowHostDispatchDrop(*hp, (x >= 0) ? x : hp->lastMouseX,
                           (y >= 0) ? y : hp->lastMouseY, &paths, nullptr);
}

void Engine::hostDropText(uint64_t hostId, const std::string& text,
                          float x, float y) {
    WindowHost* hp = impl_->windowHosts_->byId(hostId);
    if (!hp || !hp->document) return;
    impl_->windowHostDispatchDrop(*hp, (x >= 0) ? x : hp->lastMouseX,
                           (y >= 0) ? y : hp->lastMouseY, nullptr, &text);
}

} // namespace bro::engine
