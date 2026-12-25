#pragma once

#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "platform/window.h"

#include <string>

#include "dom/node.h"
#include "dom/element.h"
#include "dom/document.h"

namespace bro::dom {
class Range;
} // namespace bro::dom

namespace htmlayout::css { class Cascade; }

namespace bro::engine {

void safeStartTextInput(platform::Window* window);
void safeStopTextInput(platform::Window* window);

int modifierBitForKeycode(int keycode);

bool isCaretControl(dom::Element* el);

dom::KeyboardEvent makeKeyboardEvent(const char* type, int keycode, int scancode,
                                     int mod, bool repeat);

// Whether text follows a press of this key. Not after an arrow or Escape, so a
// page that cancels one of those stops no text; a cancelled letter's is dropped.
inline bool keyTypesText(const dom::KeyboardEvent& evt) {
    const std::string& key = evt.key();
    const bool named = key.size() > 1 && static_cast<unsigned char>(key[0]) < 0x80;
    return !named || key == "Dead" || key == "Process" || key == "Unidentified";
}

// Put on the clipboard what a dispatched copy or cut leaves there: the formats
// its listener set, when it cancelled the event, else `selection`. False with
// nothing to put there, or when the clipboard refused it.
bool storeCopied(const dom::ClipboardEvent& evt, const std::string& selection);

int platformToDomButton(int platformButton);

int domButtonMask(int domButton);

void populateMouseEvent(dom::MouseEvent& evt, float x, float y,
                        int button, int buttons,
                        float movementX, float movementY,
                        float scrollY, int mod,
                        float contentTop = 0.0f);

platform::CursorShape cursorShapeFromCss(const std::string& value);
const char* cursorShapeName(platform::CursorShape s);

bool isControlChar(const std::string& text);

dom::Element* editableHostOf(dom::Node* node);
bool inEditableHost(dom::Node* node);
bool isSelectionSuppressed(dom::Element* el);
void markHoverChainDirty(const htmlayout::css::Cascade& cascade,
                         dom::Element* prev, dom::Element* target);
void deleteRangeContents(dom::Document* doc, dom::Range& r,
                         dom::Node*& node, int& off);

template <typename EditFn>
void runEditableMutation(dom::Document* doc,
                         dom::Node* focusNode,
                         const std::string& inputType,
                         const std::string& data,
                         EditFn&& runEdit) {
    if (!doc || !focusNode) return;
    // The editing host hears of it, as the block the caret is in may be gone after.
    dom::Element* hostEl = editableHostOf(focusNode);
    if (!hostEl) hostEl = doc->body();

    dom::InputEvent beforeEvt("beforeinput", /*bubbles=*/true, /*cancelable=*/true);
    beforeEvt.setInputType(inputType);
    beforeEvt.setData(data);
    beforeEvt.setIsTrusted(true);
    if (hostEl) {
        dom::dispatchDomEvent(hostEl, beforeEvt);
    }
    if (beforeEvt.defaultPrevented()) return;

    runEdit();

    dom::InputEvent inputEvt("input", /*bubbles=*/true, /*cancelable=*/false);
    inputEvt.setInputType(inputType);
    inputEvt.setData(data);
    inputEvt.setIsTrusted(true);
    if (hostEl) {
        dom::dispatchDomEvent(hostEl, inputEvt);
    }
    doc->markDirty();
}

} // namespace bro::engine
