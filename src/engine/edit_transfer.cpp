// Text that comes into an edited place, or leaves it, other than by typing:
// copy, cut, paste and a drop. A focused <input> or <textarea> edits its
// value, a contenteditable host its tree, which takes markup too; either way
// the page hears `beforeinput`, which it can cancel, and then `input`.

#include "engine/caret_moves.h"
#include "engine/edit_insert.h"
#include "engine/edit_markup.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/input_common.h"
#include "engine/input_editable.h"
#include "engine/replaced_elements.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/key_handle_result.h"
#include "layout/shaped_text_metrics.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>

namespace bro::engine {

using edit::Place;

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

bool holds(const dom::Node* outer, const dom::Node* n) {
    for (; n; n = n->parentNode())
        if (n == outer) return true;
    return false;
}

// A place in an editing host kept through a deletion elsewhere in the
// document: by a live range, and by the text before it, as lines that are
// joined move their text out of the range.
class KeptPlace {
public:
    KeptPlace(dom::Document* doc, dom::Element* host, Place at) : doc_(doc), host_(doc, host) {
        range_.setDocument(doc);
        range_.setStart(at.node, at.offset);
        range_.collapse(true);
        before_ = textBefore(host, at);
        const dom::Range* sel = doc->selection()->getRangeAt(0);
        if (sel && !sel->collapsed() && sel->comparePoint(at.node, at.offset) > 0 && holds(host, sel->startContainer())) {
            const size_t from = textBefore(host, {sel->startContainer(), sel->startOffset()});
            gone_ = textBefore(host, {sel->endContainer(), sel->endOffset()}) - from;
        }
    }
    ~KeptPlace() { range_.setDocument(nullptr); }
    KeptPlace(const KeptPlace&) = delete;
    KeptPlace& operator=(const KeptPlace&) = delete;

    /// `deleted`: the selection's text went.
    Place place(bool deleted) const {
        dom::Element* host = host_.get();
        if (!host || !dom::Document::isLiveDocument(doc_)) return {};
        const size_t before = before_ - (deleted ? gone_ : 0);
        if (dom::Node* n = range_.startContainer(); n && holds(host, n) && textBefore(host, {n, range_.startOffset()}) == before)
            return {n, range_.startOffset()};
        size_t left = before;
        Place last{host, 0};
        const auto walk = [&](auto& self, dom::Node* n) -> bool {
            if (dom::TextNode* t = edit::asText(n)) {
                last = {t, static_cast<int>(std::min(left, t->length()))};
                if (left <= t->length()) return true;
                left -= t->length();
                return false;
            }
            const auto& kids = n->childNodes();
            return std::any_of(kids.begin(), kids.end(), [&](dom::Node* k) { return self(self, k); });
        };
        walk(walk, host);
        return last;
    }

private:
    static size_t textBefore(dom::Element* host, Place at) {
        dom::Range r;
        r.setStart(host, 0);
        r.setEnd(at.node, at.offset);
        return r.toString().size();
    }

    dom::Document* doc_;
    dom::ElementHandle host_;
    dom::Range range_;
    size_t before_ = 0, gone_ = 0;
};

}  // namespace

bool takesDroppedText(dom::Element* el) { return dropHostOf(el) != nullptr; }

std::string Engine::Impl::copySelection(bool cut, bool anywhere, bool* stored) {
    if (stored) *stored = false;
    if (!document_) return "";
    dom::Element* activeEl = document_->activeElement();
    dom::Element* target = activeEl ? activeEl : document_->body();

    std::string text, html;
    if (auto* input = getElInput(activeEl); input && input->isFocused()) {
        text = input->selectedText();
    } else if (auto* textarea = getElTextarea(activeEl); textarea && textarea->isFocused()) {
        text = textarea->selectedText();
    } else if (dom::Selection* sel = document_->selection(); sel && sel->rangeCount() > 0 && !sel->isCollapsed() &&
                                                             (anywhere || editableHostOf(sel->focusNode()))) {
        text = sel->toString();
        html = edit::markupOf(*sel->getRangeAt(0), /*absolute=*/true);
    }

    dom::ClipboardEvent evt(cut ? "cut" : "copy", true, true);
    evt.setClipboardText(text);
    evt.setIsTrusted(true);
    dispatchEvent(target, evt);

    // Before anything is deleted: the clipboard can refuse a write, and the
    // text would be gone with nowhere to paste it back from.
    if (stored) {
        *stored = storeCopied(evt, text, html);
        if (cut && !*stored) return "";
    }
    if (cut && !evt.defaultPrevented() && !(text.empty() && html.empty())) editCut();
    // The listener's text, or the selection's.
    return evt.defaultPrevented() && evt.formats()->written ? evt.clipboardText() : text;
}

void Engine::Impl::paste(const PastedText& pasted, std::optional<std::vector<uint8_t>> png) {
    if (!document_) return;
    dom::Element* activeEl = document_->activeElement();
    dom::ClipboardEvent evt("paste", true, true);
    if (!pasted.text.empty()) {
        evt.setClipboardText(pasted.text);
        evt.addItem({"text/plain", {}, pasted.text});
    }
    if (!pasted.html.empty()) {
        evt.formats()->set("text/html", pasted.html);
        evt.addItem({"text/html", {}, pasted.html});
    }
    if (png) evt.addItem({"image/png", std::move(*png), ""});
    evt.setIsTrusted(true);
    dispatchEvent(activeEl ? activeEl : document_->body(), evt);
    if (!evt.defaultPrevented()) editPaste(pasted, "insertFromPaste", evt.formats());
}

bool Engine::Impl::editPaste(const PastedText& pasted, const char* inputType,
                             const std::shared_ptr<dom::ClipboardFormats>& formats) {
    const std::string& text = pasted.text;
    if (!document_ || (text.empty() && pasted.html.empty())) return false;
    if (const auto focused = activeTextControlOf(document_.get())) {
        if (text.empty()) return false;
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
    const std::string html = pasted.own || pasted.html.empty() ? pasted.html : edit::safeMarkup(pasted.html);
    if (text.empty() && (html.empty() || !isRichHost(c.host))) return false;
    EditTold told;
    told.transfer = formats;
    runEditableMutation(document_.get(), c.node, inputType, "", [&] {
        const EditCaret now = editCaretOf(document_.get());
        if (!now) return;
        dom::Document* doc = document_.get();
        std::optional<EditUndoScope> undo;
        if (pasted.undo) undo.emplace(editUndo_.get(), doc, now.host, nullptr, DomUndoStack::Kind::Discrete);
        // Preformatted text takes no other blocks.
        const bool rich = !html.empty() && isRichHost(now.host) &&
                          (text.empty() || !edit::isTag(edit::holderOf(now.node, now.host), {"PRE"}));
        if (!rich) {
            editInsertPlain(now.host, text);
        } else {
            editPending_ = {};
            editDeleteSelected();
            dom::Range* r = now.sel->getRangeAt(0);
            dom::Node* fragment = r ? r->createContextualFragment(html) : nullptr;
            if (!fragment) return;
            const Place caret = edit::pasteNodes(doc, now.host, {now.sel->focusNode(), now.sel->focusOffset()}, fragment, editSeparator_);
            now.sel->collapse(caret.node, caret.offset);
            if (dom::TextNode* t = edit::asText(caret.node)) rebalanceAfterEdit(doc, t, caret.offset);
        }
        if (undo) undo->commit();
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
bool Engine::Impl::editDrop(dom::Element* target, const PastedText& dropped, float x, float y,
                            const std::function<void()>& beforeInsert) {
    dom::Element* host = document_ && !(dropped.text.empty() && dropped.html.empty()) ? dropHostOf(target) : nullptr;
    if (!host || host->document() != document_.get()) return false;
    const dom::ElementHandle keep(document_.get(), host);

    int cursor = -1;
    std::optional<KeptPlace> kept;
    if (auto* in = getElInput(host)) {
        in->caretToPoint(x, y, /*extend=*/false);
        cursor = in->selectionStart();
    } else if (auto* ta = getElTextarea(host)) {
        ta->caretToPoint(x, y, /*extend=*/false);
        cursor = ta->selectionStart();
    } else if (textMetrics_) {
        engine_.flushLayoutForRead(document_.get());
        const Place at = edit::placeAt(document_.get(), *textMetrics_, host, x, y + scrollY_);
        if (at.node) kept.emplace(document_.get(), host, at);
    }

    bool deleted = false;
    if (beforeInsert) {
        beforeInsert();
        deleted = document_ && document_->selection()->isCollapsed();
    }
    // The focus goes where the text does.
    host = keep.get();
    if (!host || !document_) return true;
    if (document_->activeElement() != host) focusByKey(host);
    host = keep.get();
    if (!host || !document_) return true;
    if (auto* in = getElInput(host)) in->setCursorPos(cursor);
    else if (auto* ta = getElTextarea(host)) ta->setCursorPos(cursor);
    else if (kept)
        if (const Place at = kept->place(deleted); at.node) document_->selection()->collapse(at.node, at.offset);

    auto formats = std::make_shared<dom::ClipboardFormats>();
    if (!dropped.text.empty()) formats->set("text/plain", dropped.text);
    if (!dropped.html.empty()) formats->set("text/html", dropped.html);
    return editPaste(dropped, "insertFromDrop", formats);
}

}  // namespace bro::engine
