#include "engine/focus_order.h"
#include "engine/base_select_input.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/game_input.h"
#include "engine/inspector.h"
#include "engine/replaced_elements.h"
#include "engine/input_common.h"
#include "engine/input_editable.h"
#include "engine/element_activation.h"
#include "engine/settings.h"
#include "engine/key_mapping.h"
#include "platform/clipboard.h"
#include "platform/keys.h"
#include "platform/window.h"
#include "a11y/a11y_bridge.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "dom/text_node.h"
#include "layout/control_text.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/el_select.h"
#include "layout/form_control.h"
#include "layout/key_handle_result.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <string_view>
#include <vector>

namespace bro::engine {

void Engine::Impl::dispatchFocusEvents(dom::Element* oldTarget, dom::Element* newTarget) {
    if (oldTarget == newTarget) return;

    if (oldTarget) {
        dom::FocusEvent blurEvt("blur", false, false);
        blurEvt.setRelatedTarget(newTarget);
        blurEvt.setIsTrusted(true);
        dispatchEvent(oldTarget, blurEvt);
    }

    if (oldTarget) {
        dom::FocusEvent focusoutEvt("focusout", true, false);
        focusoutEvt.setRelatedTarget(newTarget);
        focusoutEvt.setIsTrusted(true);
        dispatchEvent(oldTarget, focusoutEvt);
    }

    if (newTarget) {
        dom::FocusEvent focusEvt("focus", false, false);
        focusEvt.setRelatedTarget(oldTarget);
        focusEvt.setIsTrusted(true);
        dispatchEvent(newTarget, focusEvt);
    }

    if (newTarget) {
        dom::FocusEvent focusinEvt("focusin", true, false);
        focusinEvt.setRelatedTarget(oldTarget);
        focusinEvt.setIsTrusted(true);
        dispatchEvent(newTarget, focusinEvt);
    }
}

namespace {

// The inputType of what a key does to a focused text control's value; null for
// one that leaves it alone.
const char* editOfKey(const ActiveTextControl& tc, int keycode, int mod) {
    if (keycode == platform::kc::Backspace) return "deleteContentBackward";
    if (keycode == platform::kc::Delete) return "deleteContentForward";
    if (tc.textarea && (keycode == platform::kc::Return || keycode == platform::kc::KpEnter)) return "insertLineBreak";
    if (!platform::hasPrimaryMod(mod) || (keycode != platform::kc::Z && keycode != platform::kc::Y)) return nullptr;
    if (keycode == platform::kc::Y || (mod & platform::kmod::Shift))
        return (tc.input ? tc.input->canRedo() : tc.textarea->canRedo()) ? "historyRedo" : nullptr;
    return (tc.input ? tc.input->canUndo() : tc.textarea->canUndo()) ? "historyUndo" : nullptr;
}

// Focus brings the caret into an editing host that has none.
void placeCaretIn(dom::Document& doc, dom::Element* host) {
    dom::Selection* sel = doc.selection();
    if (!sel || editableHostOf(host) != host) return;
    if (sel->rangeCount() > 0)
        for (dom::Node* n = sel->focusNode(); n; n = n->parentNode())
            if (n == host) return;
    sel->collapse(host, 0);
}

}  // namespace

void Engine::handleProgrammaticFocus(dom::Document* doc, dom::Element* oldEl,
                                     dom::Element* newEl) {
    if (!doc || !impl_->document_ || doc != impl_->document_.get()) return;

    impl_->commitActiveComposition();

    if (takeValueChange(oldEl)) {
        dom::ElementHandle keepNew(impl_->document_.get(), newEl);
        dom::Event changeEvt("change");
        changeEvt.setIsTrusted(true);
        impl_->dispatchEvent(oldEl, changeEvt);
        newEl = keepNew.get();
    }
    armValueChange(newEl);

    if (auto* prevInput = getElInput(oldEl)) prevInput->setFocused(false);
    if (auto* prevTa = getElTextarea(oldEl)) prevTa->setFocused(false);

    if (newEl) impl_->ensureReplacedElements(newEl);

    auto* newInput = getElInput(newEl);
    auto* newTa = getElTextarea(newEl);
    if (newInput) {
        newInput->setFocused(true);
        if (newInput->isTextType(newEl)) {
            if (newInput->selectionStart() == 0 && newInput->selectionEnd() == 0) {
                std::string v = dom::editText(newEl);
                newInput->setCursorPos(static_cast<int>(v.size()));
            }
            safeStartTextInput(impl_->window_.get());
        } else {
            safeStopTextInput(impl_->window_.get());
        }
    } else if (newTa) {
        newTa->setFocused(true);
        if (newTa->selectionStart() == 0 && newTa->selectionEnd() == 0) {
            std::string v = dom::editText(newEl);
            newTa->setCursorPos(static_cast<int>(v.size()));
        }
        safeStartTextInput(impl_->window_.get());
    } else if (newEl && (inEditableHost(newEl) || newEl->controlKind() == dom::ControlKind::Terminal)) {
        placeCaretIn(*impl_->document_, newEl);
        safeStartTextInput(impl_->window_.get());
    } else {
        safeStopTextInput(impl_->window_.get());
    }

    impl_->updateTextInputArea();
    impl_->markAppBaseDirty();
    impl_->uiDirty_ = true;
    if (impl_->a11yBridge_) {
        impl_->a11yBridge_->onFocusChanged(newEl);
    }
}

// Ctrl+, (Cmd+, on macOS), the platforms' Preferences shortcut: the way into
// the settings in every app, menu bar or none. A chord, so no game's own keys
// lose to it (system_toggle_settings is an app's to bind besides). The page's
// keydown sees it first: an app with its own settings on the chord (helm's
// music, radio) cancels it and keeps it.
bool Engine::Impl::isPreferencesChord(int keycode, int mod) {
#if defined(__APPLE__)
    const int want = platform::kmod::Gui;
#else
    const int want = platform::kmod::Ctrl;
#endif
    const int others = (platform::kmod::Ctrl | platform::kmod::Gui | platform::kmod::Alt | platform::kmod::Shift) & ~want;
    return keycode == platform::kc::Comma && (mod & want) && !(mod & others);
}

std::string Engine::Impl::globalHotkeyAction(int keycode, int mod, bool repeat) const {
    if (repeat || !settings_) return {};
    std::string action = settings_->getActionForKey(keycodeToWebKey(keycode, mod));
    const bool own = action == "system_toggle_perf" || action == "system_toggle_settings" || action == "system_reload_app";
    return own ? action : std::string();
}

bool Engine::Impl::handleGlobalHotkey(int keycode, int mod, bool repeat) {
    const std::string action = globalHotkeyAction(keycode, mod, repeat);
    if (action == "system_toggle_perf") {
        systemPanels_->togglePerf();
        uiDirty_ = true;
        return true;
    }
    if (action == "system_toggle_settings") {
        systemPanels_->toggleSettings();
        uiDirty_ = true;
        return true;
    }
    if (action == "system_reload_app") {
        engine_.requestAppReload();
        return true;
    }
    return false;
}

namespace {

// A closed <select> stepped from the keyboard, as Chromium on Windows and
// Linux has it: ArrowUp / ArrowDown to the previous / next enabled option,
// Home / End to the first / last, firing input and then change.
bool stepClosedSelect(dom::Element* el, int keycode) {
    if (!el || (el->tagName() != "select" && el->tagName() != "SELECT")) return false;
    if (el->hasAttribute("disabled") || el->hasAttribute("multiple")) return false;
    const bool down = keycode == platform::kc::Down, up = keycode == platform::kc::Up;
    const bool home = keycode == platform::kc::Home, end = keycode == platform::kc::End;
    if (!down && !up && !home && !end) return false;
    std::vector<bool> enabled;
    for (const dom::Element* o : dom::optionsOf(el)) enabled.push_back(!dom::isOptionDisabled(o));
    const int count = static_cast<int>(enabled.size());
    const int current = layout::selectedIndex(el);
    int next = -1;
    if (down || up) {
        for (int i = current + (down ? 1 : -1); i >= 0 && i < count; i += down ? 1 : -1) {
            if (enabled[static_cast<size_t>(i)]) { next = i; break; }
        }
    } else {
        for (int k = 0; k < count; ++k) {
            const int i = home ? k : count - 1 - k;
            if (enabled[static_cast<size_t>(i)]) { next = i; break; }
        }
    }
    if (next < 0 || next == current) return true;
    layout::setSelectedIndex(el, next);
    dom::InputEvent inputEvt("input");
    inputEvt.setIsTrusted(true);
    dom::dispatchDomEvent(el, inputEvt);
    dom::Event changeEvt("change", true, false);
    changeEvt.setIsTrusted(true);
    dom::dispatchDomEvent(el, changeEvt);
    return true;
}

}  // namespace

void Engine::handleKeyDown(int keycode, int scancode, int mod, bool repeat) {
    noteUserActivity();
    // The viewer's keyboard settings hold back, drop or pass the key; what
    // passes comes back here (input_assist_engine.cpp).
    if (impl_->assistTakesKeys()) {
        impl_->input_.keyAssist->keyDown(keycode, scancode, mod, repeat, impl_->clock_.now());
        return;
    }
    impl_->dismissTitleTooltip();
    impl_->input_.dropTextAfterKeyDown = false;
    if (!modifierBitForKeycode(keycode)) dom::Document::noteInputModality(true);
    impl_->input_.heldModifierMask |= modifierBitForKeycode(keycode);
    impl_->gameInput_->noteKeyHeld(keycode, keycodeToWebKey(keycode, mod));

    // A captured <remoteview> takes every key, ahead of everything of bro's
    // own (input_remote.cpp).
    if (impl_->remoteKey(scancode, mod, true, repeat)) return;

    impl_->syncDatalist();  // a field's suggestions go with its focus
    if (const OverlayContext oc = impl_->overlayContextNow(); impl_->overlayMgr_->handleKeyDown(keycode, mod)) {
        impl_->markOverlayLayerDirty(oc);
        return;
    }

    if (impl_->inspector_->pickerMode() && keycode == platform::kc::Escape && !repeat) {
        impl_->inspector_->setPickerMode(false);
        impl_->systemPanels_->notify("inspector", "__onInspectorChanged");
        impl_->uiDirty_ = true;
        return;
    }

    if (impl_->systemPanels_->settingsVisible()) {
        bool prevented = impl_->systemHandleKeyDown(keycode, scancode, mod, repeat);
        if (!prevented && !repeat) {
            if (keycode == platform::kc::Escape || impl_->isPreferencesChord(keycode, mod)) {
                impl_->systemPanels_->toggleSettings();
                impl_->uiDirty_ = true;
            } else if (impl_->settings_) {
                std::string webKey = keycodeToWebKey(keycode, mod);
                if (impl_->settings_->getActionForKey(webKey) == "system_toggle_settings") {
                    impl_->systemPanels_->toggleSettings();
                    impl_->uiDirty_ = true;
                }
            }
        }
        return;
    }

    // A focused <terminal> takes its keys before the page's own handling
    // and the engine's hotkeys (input_terminal.cpp).
    if (impl_->terminalKeyDown(keycode, scancode, mod, repeat)) return;

    if (!impl_->globalHotkeyAction(keycode, mod, repeat).empty()) {
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        if (impl_->document_) {
            dom::Element* target = impl_->document_->activeElement();
            if (!target) target = impl_->document_->body();
            if (target) impl_->dispatchEvent(target, evt);
        }
        if (!evt.defaultPrevented()) impl_->handleGlobalHotkey(keycode, mod, repeat);
        return;
    }

    if (!impl_->document_) {
        if (!repeat && impl_->settings_ && impl_->isPreferencesChord(keycode, mod)) {
            impl_->systemPanels_->toggleSettings();
            impl_->uiDirty_ = true;
        }
        return;
    }

    // Ctrl+, (Cmd+, on macOS): let the page handle its own Preferences chord
    // first (e.g. helmapps/radio, helmapps/music); if the page does not call
    // preventDefault(), open bro's System Settings panel.
    if (!repeat && impl_->settings_ && impl_->isPreferencesChord(keycode, mod)) {
        dom::Element* kdTarget = impl_->document_->activeElement();
        if (!kdTarget) kdTarget = impl_->document_->body();
        bool prevented = false;
        if (kdTarget) {
            auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
            evt.setIsComposing(impl_->compositionActive());
            impl_->dispatchEvent(kdTarget, evt);
            prevented = evt.defaultPrevented();
        }
        if (!prevented) {
            impl_->systemPanels_->toggleSettings();
            impl_->uiDirty_ = true;
        }
        impl_->input_.dropTextAfterKeyDown = true;
        return;
    }

    if (impl_->isPreferencesChord(keycode, mod)) {
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        dom::Element* target = impl_->document_->activeElement();
        if (!target) target = impl_->document_->body();
        if (target) impl_->dispatchEvent(target, evt);
        if (!evt.defaultPrevented() && !repeat && impl_->settings_) {
            impl_->systemPanels_->toggleSettings();
            impl_->uiDirty_ = true;
        }
        return;
    }

    {
        const bool caretOrCommandKey =
            platform::hasPrimaryMod(mod) ||
            keycode == platform::kc::Left || keycode == platform::kc::Right ||
            keycode == platform::kc::Up || keycode == platform::kc::Down ||
            keycode == platform::kc::Home || keycode == platform::kc::End ||
            keycode == platform::kc::PageUp || keycode == platform::kc::PageDown ||
            keycode == platform::kc::Backspace || keycode == platform::kc::Delete ||
            keycode == platform::kc::Return || keycode == platform::kc::KpEnter ||
            keycode == platform::kc::Tab || keycode == platform::kc::Escape;
        if (caretOrCommandKey) impl_->commitActiveComposition();
    }

    if (keycode == platform::kc::Tab) {
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        dom::Element* target = impl_->document_->activeElement();
        if (!target) target = impl_->document_->body();
        if (target) impl_->dispatchEvent(target, evt);

        if (!evt.defaultPrevented()) {
            // (An open base select closes, and Tab goes on from it.)
            baseSelectKey(impl_->document_->activeElement(), keycode, mod);
            impl_->advanceFocus((mod & platform::kmod::Shift) != 0);
            impl_->uiDirty_ = true;
        }
        return;
    }

    // Escape while the top layer holds something: the keydown goes to the
    // focused element first, and unless it is cancelled it is a close request
    // to the topmost entry (a modal dialog: `cancel`, then close).
    if (keycode == platform::kc::Escape && !impl_->document_->topLayer().empty()) {
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        dom::Element* target = impl_->document_->activeElement();
        if (!target) target = impl_->document_->body();
        if (target) impl_->dispatchEvent(target, evt);
        if (!evt.defaultPrevented() && !repeat) {
            if (!baseSelectKey(impl_->document_->activeElement(), keycode, mod))
                requestTopLayerClose(impl_->document_.get());
            impl_->uiDirty_ = true;
        }
        return;
    }

    if (platform::hasPrimaryMod(mod) &&
        (keycode == platform::kc::C || keycode == platform::kc::X || keycode == platform::kc::V)) {

        // The page's keydown comes first, as in a browser: a listener that
        // cancels it stops the copy / cut / paste. Shift+C and Shift+X are
        // the page's own chords (only Shift+V still pastes, as plain text).
        {
            dom::Element* kdTarget = impl_->document_->activeElement();
            if (!kdTarget) kdTarget = impl_->document_->body();
            if (kdTarget) {
                auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
                evt.setIsComposing(impl_->compositionActive());
                impl_->dispatchEvent(kdTarget, evt);
                if (evt.defaultPrevented()) {
                    impl_->input_.dropTextAfterKeyDown = keyTypesText(evt);
                    return;
                }
            }
            if (!impl_->document_) return;
            if ((mod & platform::kmod::Shift) && keycode != platform::kc::V) return;
        }

        auto* activeEl = impl_->document_->activeElement();
        dom::Element* target = activeEl ? activeEl : impl_->document_->body();

        if (keycode == platform::kc::V) {
            std::string text = platform::getClipboardText();

            dom::ClipboardEvent pasteEvt("paste", true, true);
            pasteEvt.setClipboardText(text);
            if (!text.empty()) {
                pasteEvt.addItem({"text/plain", {}, text});
            }
            // An image as PNG whatever the OS holds it as (a Windows
            // screenshot is CF_DIB), the one image type the web pastes.
            if (auto png = platform::getClipboardImagePng())
                pasteEvt.addItem({"image/png", std::move(*png), ""});
            pasteEvt.setIsTrusted(true);
            impl_->dispatchEvent(target, pasteEvt);

            if (!pasteEvt.defaultPrevented() && !text.empty()) {
                bool handledByForm = false;
                if (activeEl) {
                    auto* input = getElInput(activeEl);
                    auto* ta = getElTextarea(activeEl);
                    handledByForm = (input && input->isFocused()) ||
                                    (ta && ta->isFocused());
                }
                if (!handledByForm) {
                    auto* sel = impl_->document_->selection();
                    if (sel && sel->rangeCount() > 0) {
                        auto* fn = sel->focusNode();
                        if (fn && inEditableHost(fn)) {
                            auto* host = editableHostOf(fn);
                            runEditableMutation(impl_->document_.get(), fn,
                                "insertFromPaste", text,
                                [&] {
                                    EditUndoScope undo(impl_->editUndo_.get(), impl_->document_.get(), host,
                                                       nullptr, DomUndoStack::Kind::Discrete);
                                    selectionInsertText(impl_->document_.get(), text);
                                    undo.commit();
                                });
                            impl_->uiDirty_ = true;
                        }
                    }
                }
            }
            if (!pasteEvt.defaultPrevented() && !text.empty() && activeEl) {
                layout::KeyHandleResult r;
                if (auto* input = getElInput(activeEl); input && input->isFocused()) {
                    r = input->pasteText(activeEl, text);
                } else if (auto* textarea = getElTextarea(activeEl); textarea && textarea->isFocused()) {
                    r = textarea->pasteText(activeEl, text);
                }
                if (r.handled) {
                    impl_->applyKeyResult(activeEl, r);
                    impl_->uiDirty_ = true;
                }
            }
        } else {
            std::string text;
            bool fromFormField = false;
            if (activeEl) {
                if (auto* input = getElInput(activeEl); input && input->isFocused()) {
                    text = input->selectedText();
                    fromFormField = true;
                } else if (auto* textarea = getElTextarea(activeEl); textarea && textarea->isFocused()) {
                    text = textarea->selectedText();
                    fromFormField = true;
                }
            }
            if (!fromFormField) {
                if (auto* sel = impl_->document_->selection(); sel && !sel->isCollapsed()) {
                    text = sel->toString();
                }
            }

            std::string evtType = (keycode == platform::kc::C) ? "copy" : "cut";
            dom::ClipboardEvent clipEvt(evtType, true, true);
            clipEvt.setClipboardText(text);
            clipEvt.setIsTrusted(true);
            impl_->dispatchEvent(target, clipEvt);

            if (storeCopied(clipEvt, text) && !clipEvt.defaultPrevented()) {
                if (keycode == platform::kc::X && fromFormField && activeEl) {
                    bool cut = false;
                    if (auto* input = getElInput(activeEl)) {
                        cut = input->cutSelection(activeEl);
                    } else if (auto* textarea = getElTextarea(activeEl)) {
                        cut = textarea->cutSelection(activeEl);
                    }
                    if (cut) {
                        dom::InputEvent inputEvt("input", true, false);
                        inputEvt.setInputType("deleteByCut");
                        inputEvt.setIsTrusted(true);
                        impl_->dispatchEvent(activeEl, inputEvt);
                        if (activeEl->document()) activeEl->document()->markDirty();
                        impl_->uiDirty_ = true;
                    }
                } else if (keycode == platform::kc::X && !fromFormField) {
                    auto* sel = impl_->document_->selection();
                    if (sel && sel->rangeCount() > 0 && !sel->isCollapsed()) {
                        auto* fn = sel->focusNode();
                        if (fn && inEditableHost(fn)) {
                            auto* host = editableHostOf(fn);
                            runEditableMutation(impl_->document_.get(), fn,
                                "deleteByCut", "",
                                [&] {
                                    EditUndoScope undo(impl_->editUndo_.get(), impl_->document_.get(), host,
                                                       nullptr, DomUndoStack::Kind::Discrete);
                                    auto* range = sel->getRangeAt(0);
                                    if (!range) return;
                                    dom::Node* after = nullptr; int afterOff = 0;
                                    deleteRangeContents(impl_->document_.get(), *range, after, afterOff);
                                    if (after) sel->collapse(after, afterOff);
                                    undo.commit();
                                });
                            impl_->uiDirty_ = true;
                        }
                    }
                }
            }
        }
        return;
    }

    auto* activeEl = impl_->document_->activeElement();
    layout::KeyHandleResult result;

    // A focused form control: keydown goes to the page FIRST, and the
    // control's default action (Space toggling a checkbox, Backspace editing,
    // arrows stepping a range) runs only when no listener cancelled it — the
    // web's order. It used to act first and dispatch afterwards, so
    // preventDefault() on keydown could not stop it.
    bool keydownDispatched = false;
    // A key that activates the focused element (keyActivationFor): Enter
    // clicks a button or a link now, Space arms the click of its keyup.
    auto keyActivates = [this, keycode, mod](dom::Element* el) {
        if (baseSelectKey(el, keycode, mod)) {
            impl_->uiDirty_ = true;
            return true;
        }
        const bool enter = keycode == platform::kc::Return || keycode == platform::kc::KpEnter;
        switch (keyActivationFor(el, enter, keycode == platform::kc::Space)) {
            case KeyActivation::Now:
                keyboardClick(el);
                impl_->uiDirty_ = true;
                return true;
            case KeyActivation::OnKeyUp:
                impl_->input_.spaceActivation.assign(impl_->document_.get(), el);
                return true;
            case KeyActivation::None:
                // A checkbox or a radio has no use of its own for Enter: it
                // submits the form.
                if (enter && checkable(el) && implicitSubmission(el)) {
                    impl_->uiDirty_ = true;
                    return true;
                }
                // An arrow picks the next radio of the group, and goes to it.
                if (const bool on = keycode == platform::kc::Down || keycode == platform::kc::Right;
                    on || keycode == platform::kc::Up || keycode == platform::kc::Left) {
                    if (dom::Element* radio = neighbourRadio(el, on)) {
                        dom::ElementHandle keep(impl_->document_.get(), radio);
                        impl_->focusByKey(radio);
                        if (dom::Element* live = keep.get()) keyboardClick(live);
                        impl_->uiDirty_ = true;
                        return true;
                    }
                }
                break;
        }
        return false;
    };
    auto focusedControl = [this](dom::Element* el) {
        if (auto* in = getElInput(el); in && in->isFocused()) return true;
        if (auto* ta = getElTextarea(el); ta && ta->isFocused()) return true;
        return false;
    };
    if (activeEl && focusedControl(activeEl)) {
        dom::ElementHandle handle(impl_->document_.get(), activeEl);
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        evt.setIsComposing(impl_->compositionActive());
        impl_->dispatchEvent(activeEl, evt);
        keydownDispatched = true;
        if (evt.defaultPrevented()) {
            impl_->input_.dropTextAfterKeyDown = keyTypesText(evt);
            return;
        }
        // A listener may have moved focus or removed the control.
        activeEl = handle.get();
        if (!activeEl || !impl_->document_ || activeEl != impl_->document_->activeElement()) return;
        // Down (or Alt+Down) in a field with a list opens its suggestions.
        if (keycode == platform::kc::Down && !impl_->overlayMgr_->hasActive() &&
            !platform::hasPrimaryMod(mod) && layout::inputList(activeEl)) {
            impl_->updateDatalist(activeEl, /*explicitOpen=*/true);
            if (impl_->overlayMgr_->hasActive()) return;
        }
        if (keyActivates(activeEl)) return;
        const bool isInput = getElInput(activeEl) != nullptr;
        if (const auto tc = activeTextControlOf(impl_->document_.get()); tc.editable) {
            if (const char* edit = editOfKey(tc, keycode, mod)) {
                const bool breaks = std::string_view(edit) == "insertLineBreak";
                if (!editAllowed(activeEl, edit, breaks ? "\n" : "", /*typed=*/breaks)) return;
                activeEl = handle.get();
                if (!activeEl || activeEl != impl_->document_->activeElement()) return;
            }
        }
        if (auto* input = getElInput(activeEl); input && input->isFocused()) {
            result = input->handleKeyDown(activeEl, keycode, mod);
        } else if (auto* textarea = getElTextarea(activeEl); textarea && textarea->isFocused()) {
            result = textarea->handleKeyDown(activeEl, keycode, mod);
        }
        if (result.handled) {
            impl_->applyKeyResult(activeEl, result);
            // Enter in a form's field submits it (implicit submission),
            // after the field committed its change.
            if (isInput && (keycode == platform::kc::Return || keycode == platform::kc::KpEnter) &&
                handle.get() == activeEl) {
                implicitSubmission(activeEl);
                impl_->uiDirty_ = true;
            }
            return;
        }
    }

    if (impl_->document_) {
        auto* sel = impl_->document_->selection();
        if (sel && sel->rangeCount() > 0) {
            bool shift = (mod & platform::kmod::Shift) != 0;
            bool ctrl = platform::hasPrimaryMod(mod);
            bool handled = false;

            dom::Node* focusN = sel->focusNode();

            bool editable = focusN && inEditableHost(focusN);

            if (editable && ctrl && (keycode == platform::kc::Z || keycode == platform::kc::Y)) {
                impl_->editHistoryStep(/*redo=*/(keycode == platform::kc::Y) || shift);
                handled = true;
            } else if (editable && (keycode == platform::kc::Backspace || keycode == platform::kc::Delete)) {
                impl_->editDeleteAtCaret(/*backward=*/keycode == platform::kc::Backspace);
                handled = true;
            } else if (editable && keycode == platform::kc::Return) {
                if (shift) impl_->editInsertLineBreak();
                else impl_->editInsertParagraph();
                handled = true;
            } else if (editable && ctrl && !shift && (keycode == platform::kc::B || keycode == platform::kc::I || keycode == platform::kc::U) &&
                       isRichHost(editableHostOf(focusN))) {
                execCommand(keycode == platform::kc::B ? "bold" : keycode == platform::kc::I ? "italic" : "underline", false, "");
                handled = true;
            } else if (ctrl && keycode == platform::kc::A) {
                impl_->editSelectAll();
                handled = true;
            } else if (focusN) {
                handled = impl_->caretKey(keycode, mod);
            }

            if (handled) {
                if (editable) impl_->showCaret();
                impl_->markAppBaseDirty();
                if (!keydownDispatched) {
                    auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
                    if (dom::Element* target = impl_->document_->activeElement())
                        impl_->dispatchEvent(target, evt);
                }
                return;
            }
        }
    }

    if (!keydownDispatched) {
        auto evt = makeKeyboardEvent("keydown", keycode, scancode, mod, repeat);
        evt.setIsComposing(impl_->compositionActive());
        dom::Element* target = impl_->document_->activeElement();
        if (target) {
            impl_->dispatchEvent(target, evt);
            if (evt.defaultPrevented()) {
                impl_->input_.dropTextAfterKeyDown = keyTypesText(evt);
            } else if (target == impl_->document_->activeElement() &&
                       (keyActivates(target) || (!impl_->overlayMgr_->hasActive() && stepClosedSelect(target, keycode)))) {
                impl_->uiDirty_ = true;
                impl_->markAppBaseDirty();
                return;
            }
        }
    }

    impl_->gameInput_->dispatchActionEventForKey(keycodeToWebKey(keycode, mod), "down", 1.0f);
}

void Engine::handleKeyUp(int keycode, int scancode, int mod, bool repeat) {
    noteUserActivity();
    if (impl_->assistTakesKeys()) {
        impl_->input_.keyAssist->keyUp(keycode, scancode, mod, impl_->clock_.now());
        return;
    }
    impl_->input_.dropTextAfterKeyDown = false;
    impl_->input_.heldModifierMask &= ~modifierBitForKeycode(keycode);
    impl_->gameInput_->noteKeyReleased(keycode);

    if (impl_->remoteKey(scancode, mod, false, repeat)) return;

    if (impl_->systemPanels_->settingsVisible()) {
        impl_->systemHandleKeyUp(keycode, scancode, mod, repeat);
        return;
    }
    if (!impl_->document_) return;

    if (impl_->terminalKeyUp(keycode, scancode, mod, repeat)) {
        impl_->gameInput_->dispatchActionEventForKey(keycodeToWebKey(keycode, mod), "up", 0.0f);
        return;
    }

    auto evt = makeKeyboardEvent("keyup", keycode, scancode, mod, repeat);
    evt.setIsComposing(impl_->compositionActive());

    dom::Element* target = impl_->document_->activeElement();
    if (target) {
        impl_->dispatchEvent(target, evt);
    }
    // The Space keyup clicks what its keydown armed, if focus stayed on it
    // and the keyup was not cancelled.
    if (keycode == platform::kc::Space) {
        dom::Element* armed = impl_->input_.spaceActivation.get();
        impl_->input_.spaceActivation.reset();
        if (armed && armed == target && armed == impl_->document_->activeElement() && !evt.defaultPrevented()) {
            keyboardClick(armed);
            impl_->uiDirty_ = true;
        }
    }

    impl_->gameInput_->dispatchActionEventForKey(keycodeToWebKey(keycode, mod), "up", 0.0f);
}

void Engine::Impl::advanceFocus(bool reverse) {
    if (!document_) return;

    commitActiveComposition();

    if (dom::Element* next = nextTabStop(*document_, document_->activeElement(), reverse)) focusByKey(next);
}

void Engine::Impl::focusByKey(dom::Element* nextEl) {
    auto* activeEl = document_->activeElement();

    if (activeEl) {
        if (takeValueChange(activeEl)) {
            dom::ElementHandle keepNext(document_.get(), nextEl);
            dom::Event changeEvt("change");
            changeEvt.setIsTrusted(true);
            dispatchEvent(activeEl, changeEvt);
            nextEl = keepNext.get();
            if (!nextEl) { uiDirty_ = true; return; }
        }
        auto* prevInput = getElInput(activeEl);
        if (prevInput) prevInput->setFocused(false);
        auto* prevTa = getElTextarea(activeEl);
        if (prevTa) prevTa->setFocused(false);
        if (getElSelect(activeEl)) overlayMgr_->close();
    }

    document_->setActiveElement(nextEl);
    dispatchFocusEvents(activeEl, nextEl);
    armValueChange(nextEl);
    if (a11yBridge_) {
        a11yBridge_->onFocusChanged(nextEl);
    }

    auto* newInput = getElInput(nextEl);
    auto* newTa = getElTextarea(nextEl);

    if (newInput) {
        newInput->setFocused(true);
        if (newInput->isTextType(nextEl)) {
            std::string v = dom::editText(nextEl);
            newInput->setCursorPos(static_cast<int>(v.size()));
            safeStartTextInput(window_.get());
        } else {
            safeStopTextInput(window_.get());
        }
    } else if (newTa) {
        newTa->setFocused(true);
        std::string v = dom::editText(nextEl);
        newTa->setCursorPos(static_cast<int>(v.size()));
        safeStartTextInput(window_.get());
    } else if (nextEl->controlKind() == dom::ControlKind::Terminal || inEditableHost(nextEl)) {
        placeCaretIn(*document_, nextEl);
        safeStartTextInput(window_.get());
    } else {
        safeStopTextInput(window_.get());
    }

    hostRuntimeBridge().revealElement(nextEl);
    updateTextInputArea();
    uiDirty_ = true;
}

} // namespace bro::engine
