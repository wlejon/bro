// The selected text as the source of a drag. A press on it holds back the
// caret until the button comes up; moved before that, the text goes along,
// as plain text and as markup. Dropped in an editing host or a text field
// text from an editing host moves, or is copied with Control (Option on
// macOS) held; any other text is copied.

#include "engine/caret_moves.h"
#include "engine/edit_markup.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/input_common.h"
#include "engine/input_editable.h"
#include "dom/document.h"
#include "dom/drag_data_store.h"
#include "dom/element.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "layout/selection_geometry.h"
#include "layout/shaped_text_metrics.h"
#include "platform/keys.h"

#include <algorithm>
#include <optional>
#include <string>

namespace bro::engine {

namespace {

// The editing host all of the selection is in; null for text that is only read.
dom::Element* hostOfSelection(dom::Document* doc) {
    dom::Selection* sel = doc->selection();
    if (!sel || sel->rangeCount() == 0 || sel->isCollapsed()) return nullptr;
    dom::Element* host = editableHostOf(sel->anchorNode());
    return host && host == editableHostOf(sel->focusNode()) ? host : nullptr;
}

bool copies(int mod) {
#ifdef __APPLE__
    return (mod & platform::kmod::Alt) != 0;
#else
    return (mod & platform::kmod::Ctrl) != 0;
#endif
}

std::string dragged(const char* type) {
    const auto& data = dom::dragDataStore().data;
    const auto it = data.find(type);
    return it == data.end() ? std::string() : it->second;
}

}  // namespace

bool Engine::Impl::armSelectionDrag(dom::Element* target, float docX, float docY, float x, float y) {
    dom::Selection* sel = document_->selection();
    const dom::Range* r = sel && sel->rangeCount() > 0 && !sel->isCollapsed() ? sel->getRangeAt(0) : nullptr;
    if (!r || !target || !r->intersectsNode(target)) return false;
    float px = docX, py = docY;
    layout::toLayoutPoint(document_.get(), target, px, py);
    const auto rects = layout::getSelectionRects(document_.get(), r->startContainer(), r->startOffset(), r->endContainer(),
                                                 r->endOffset(), *textMetrics_);
    if (std::none_of(rects.begin(), rects.end(), [&](const auto& b) {
            return px >= b.x && px < b.x + b.width && py >= b.y && py < b.y + b.height;
        }))
        return false;
    input_.dragDrop.armSelection(target, x, y, [this] {
        dom::Selection* now = document_ ? document_->selection() : nullptr;
        if (!now || now->rangeCount() == 0 || now->isCollapsed()) return;
        dom::DragDataStore& store = dom::dragDataStore();
        store.data["text/plain"] = now->toString();
        store.data["text/html"] = edit::markupOf(*now->getRangeAt(0), /*absolute=*/true);
        store.effectAllowed = hostOfSelection(document_.get()) ? "copyMove" : "copy";
    });
    return true;
}

void Engine::Impl::caretToPress(dom::Element* target, float docX, float docY) {
    if (!target || !textMetrics_) return;
    engine_.flushLayoutForRead(document_.get());
    dom::Element* host = editableHostOf(target);
    edit::Place at;
    if (host) at = edit::placeAt(document_.get(), *textMetrics_, host, docX, docY);
    if (!at.node) {
        const layout::TextHit hit = layout::hitTestText(document_.get(), docX, docY, *textMetrics_, host ? host : target);
        at = {hit.textNode, hit.srcOffset};
    }
    if (at.node) document_->selection()->collapse(at.node, at.offset);
    markAppBaseDirty();
}

void Engine::Impl::deleteDragged(bool undo) {
    if (!document_ || !hostOfSelection(document_.get())) return;
    runEditableMutation(document_.get(), document_->selection()->focusNode(), "deleteByDrag", "", [&] {
        dom::Element* host = hostOfSelection(document_.get());
        if (!host) return;
        std::optional<EditUndoScope> step;
        if (undo) step.emplace(editUndo_.get(), document_.get(), host, nullptr, DomUndoStack::Kind::Discrete);
        editDeleteSelected();
        if (step) step->commit();
    });
    uiDirty_ = true;
}

void Engine::Impl::dropDragged(dom::Element* target, float x, float y) {
    PastedText dropped{dragged("text/plain"), dragged("text/html")};
    dom::DragDataStore& store = dom::dragDataStore();
    if (!input_.dragDrop.ofSelection()) {
        if (editDrop(target, dropped, x, y) && store.dropEffect == "none") store.dropEffect = "copy";
        return;
    }
    dom::Document* doc = document_.get();
    dom::Element* source = hostOfSelection(doc);
    const dom::Range* r = doc->selection()->rangeCount() > 0 ? doc->selection()->getRangeAt(0) : nullptr;
    dom::Element* host = editableHostOf(target);
    const bool copy = !source || copies(engine_.currentModState()) || store.dropEffect == "copy" || store.effectAllowed == "copy";
    if (host && host->document() == doc && r && !r->collapsed() && textMetrics_) {
        engine_.flushLayoutForRead(doc);
        // On itself it stays where it is.
        const edit::Place at = edit::placeAt(doc, *textMetrics_, host, x, y + scrollY_);
        if (at.node && r->sameTree(at.node) && r->isPointInRange(at.node, at.offset)) return;
        if (dropped.html == edit::markupOf(*r, true)) {
            // What this page made, as it is: nothing in it is foreign.
            dropped.html = edit::markupOf(*r, false);
            dropped.own = true;
        }
    }
    store.dropEffect = copy ? "copy" : "move";
    if (copy) {
        editDrop(target, dropped, x, y);
        return;
    }
    // Within one host the move is one step to undo.
    const bool within = host == source;
    std::optional<EditUndoScope> step;
    const dom::ElementHandle keep(doc, source);
    if (within) {
        step.emplace(editUndo_.get(), doc, source, nullptr, DomUndoStack::Kind::Discrete);
        dropped.undo = false;
    }
    editDrop(target, dropped, x, y, [&] { deleteDragged(!within); });
    if (step && document_.get() == doc && keep.get()) step->commit();
}

}  // namespace bro::engine
