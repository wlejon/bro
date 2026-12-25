// Text that comes into an edited place, or leaves it, other than by typing:
// paste, cut and a drop. A focused <input> or <textarea> edits its value, a
// contenteditable host its tree; either way the page hears `beforeinput`,
// which it can cancel, and then `input`.

#include "engine/caret_moves.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/input_common.h"
#include "engine/input_editable.h"
#include "engine/replaced_elements.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/selection.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/key_handle_result.h"
#include "layout/shaped_text_metrics.h"

#include <memory>
#include <string>
#include <utility>

namespace bro::engine {

namespace {

bool lockedControl(dom::Element* el) { return el->hasAttribute("disabled") || el->hasAttribute("readonly"); }

// The text control or editing host a drop on `el` edits; null for neither.
dom::Element* dropHostOf(dom::Element* el) {
    if (!el) return nullptr;
    if (auto* in = getElInput(el)) return in->isTextType(el) && !lockedControl(el) ? el : nullptr;
    if (getElTextarea(el)) return lockedControl(el) ? nullptr : el;
    return editableHostOf(el);
}

// A focused control that is no text field (a checkbox) keeps the keyboard:
// nothing goes to the document's selection.
bool otherControlFocused(dom::Document* doc) {
    auto* in = doc ? getElInput(doc->activeElement()) : nullptr;
    return in && in->isFocused();
}

}  // namespace

bool takesDroppedText(dom::Element* el) { return dropHostOf(el) != nullptr; }

bool Engine::Impl::editPaste(const std::string& text, const char* inputType,
                             const std::shared_ptr<dom::ClipboardFormats>& formats) {
    if (!document_ || text.empty()) return false;
    if (const auto focused = activeTextControlOf(document_.get())) {
        dom::Element* const el = focused.el;
        if (!focused.editable || !editAllowed(el, inputType, text)) return true;
        // A listener may have moved the focus, or made the control anew.
        const auto tc = activeTextControlOf(document_.get());
        if (tc.el != el || !tc.editable) return true;
        layout::KeyHandleResult r = tc.input ? tc.input->pasteText(el, text) : tc.textarea->pasteText(el, text);
        if (r.handled) {
            r.inputType = inputType;
            applyKeyResult(el, r);
            uiDirty_ = true;
        }
        return true;
    }
    if (otherControlFocused(document_.get())) return false;
    const EditCaret c = editCaretOf(document_.get());
    if (!c) return false;
    EditTold told;
    told.transfer = formats;
    runEditableMutation(document_.get(), c.node, inputType, "", [&] {
        const EditCaret now = editCaretOf(document_.get());
        if (!now) return;
        EditUndoScope undo(editUndo_.get(), document_.get(), now.host, nullptr, DomUndoStack::Kind::Discrete);
        editInsertPlain(now.host, text);
        undo.commit();
    }, told);
    uiDirty_ = true;
    return true;
}

bool Engine::Impl::editCut() {
    if (!document_) return false;
    if (const auto focused = activeTextControlOf(document_.get())) {
        dom::Element* const el = focused.el;
        const bool selected = focused.input ? focused.input->hasSelection() : focused.textarea->hasSelection();
        if (!focused.editable || !selected || !editAllowed(el, "deleteByCut", "")) return false;
        const auto tc = activeTextControlOf(document_.get());
        if (tc.el != el || !tc.editable) return false;
        if (!(tc.input ? tc.input->cutSelection(el) : tc.textarea->cutSelection(el))) return false;
        dispatchInputEvent(el, "", "deleteByCut");
        if (document_) document_->markDirty();
        markAppBaseDirty();
        return true;
    }
    if (otherControlFocused(document_.get())) return false;
    const EditCaret c = editCaretOf(document_.get());
    if (!c || c.sel->isCollapsed()) return false;
    runEditableMutation(document_.get(), c.node, "deleteByCut", "", [&] {
        const EditCaret now = editCaretOf(document_.get());
        if (!now) return;
        EditUndoScope undo(editUndo_.get(), document_.get(), now.host, nullptr, DomUndoStack::Kind::Discrete);
        editDeleteSelected();
        undo.commit();
    });
    uiDirty_ = true;
    return true;
}

// `x`, `y`: in the content area, as a press on a control has them.
bool Engine::Impl::editDrop(dom::Element* target, const std::string& text, float x, float y) {
    dom::Element* host = document_ && !text.empty() ? dropHostOf(target) : nullptr;
    if (!host || host->document() != document_.get()) return false;
    const dom::ElementHandle keep(document_.get(), host);
    // The focus goes where the text does.
    if (document_->activeElement() != host) focusByKey(host);
    host = keep.get();
    if (!host || !document_) return true;
    if (auto* in = getElInput(host)) {
        in->caretToPoint(x, y, /*extend=*/false);
    } else if (auto* ta = getElTextarea(host)) {
        ta->caretToPoint(x, y, /*extend=*/false);
    } else if (textMetrics_) {
        engine_.flushLayoutForRead(document_.get());
        const edit::Place at = edit::placeAt(document_.get(), *textMetrics_, host, x, y + scrollY_);
        if (at.node) document_->selection()->collapse(at.node, at.offset);
    }
    auto formats = std::make_shared<dom::ClipboardFormats>();
    formats->set("text/plain", text);
    return editPaste(text, "insertFromDrop", formats);
}

}  // namespace bro::engine
