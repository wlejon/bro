// What the app document's selection, caret and input method's text under way
// paint (layout/selection_paint.h), found before each pass is recorded.

#include "layout/selection_paint.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "dom/shadow_root.h"
#include "engine/caret_moves.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/input_common.h"
#include "layout/draw_traversal.h"
#include "layout/pseudo_style.h"
#include "layout/selection_geometry.h"
#include "layout/shaped_text_metrics.h"

namespace bro::engine {

namespace {

constexpr bromath::Color kBlack{0.0f, 0.0f, 0.0f, 1.0f};

dom::Element* elementOf(dom::Node* node) {
    for (dom::Node* n = node; n; n = n->parentNode())
        if (n->nodeType() == dom::NodeType::Element) return static_cast<dom::Element*>(n);
    return nullptr;
}

bool isEditable(dom::Node* node) {
    for (dom::Node* n = node; n; n = n->parentNode()) {
        if (n->nodeType() != dom::NodeType::Element) continue;
        auto* el = static_cast<dom::Element*>(n);
        if (el->hasAttribute("contenteditable")) return el->getAttribute("contenteditable") != "false";
    }
    return false;
}

/// Whether what has the focus is something else than what `host` is in: a
/// field of a dialog, a button. Its caret is not shown then.
bool focusIsElsewhere(const dom::Document& doc, dom::Element* host) {
    const dom::Element* active = doc.activeElement();
    if (!active || active == doc.body() || active == doc.documentElement()) return false;
    for (dom::Node* n = host; n;) {
        if (n == active) return false;
        if (auto* root = dynamic_cast<dom::ShadowRoot*>(n)) n = root->host();
        else n = n->parentNode();
    }
    return true;
}

bromath::Color colorOf(const dom::Element* el, std::initializer_list<const char*> properties) {
    bromath::Color color = kBlack;
    for (const char* property : properties) {
        const auto it = el->computedStyle().find(property);
        if (it == el->computedStyle().end() || it->second.empty() || it->second == "auto" || it->second == "currentcolor") continue;
        layout::DrawTraversal::tryParseColor(it->second, color);
    }
    return color;
}

void collect(dom::Document& doc, htmlayout::layout::TextMetrics& metrics, layout::SelectionPaint& out) {
    auto* sel = doc.selection();
    if (!sel || sel->rangeCount() == 0) return;
    const auto* range = sel->getRangeAt(0);
    if (!range) return;
    // An end that is no longer of the document (freed by a way around
    // freeNode) is not to be read.
    if (!doc.ownsNode(range->startContainer()) || !doc.ownsNode(range->endContainer())) {
        sel->removeAllRanges();
        return;
    }

    if (!sel->isCollapsed()) {
        // Translucent, for it is painted over the letters: an opaque
        // ::selection background is made so. One colour for all of it, that
        // of the element it begins in.
        bromath::Color color = bromath::cfromColor8({0x33, 0x77, 0xff, 0x55});
        if (auto* el = elementOf(range->startContainer())) {
            const auto style = layout::resolveStyledPseudo(el, "selection");
            bromath::Color given;
            if (!style.empty() && layout::pseudoColor(style, "background-color", given) && given.a > 0.0f) {
                color = given;
                color.a = std::min(color.a, 0.5f);
            }
        }
        for (const auto& r : layout::selectionBlockRects(&doc, range->startContainer(), range->startOffset(),
                                                         range->endContainer(), range->endOffset(), metrics))
            out.blocks[r.block].push_back({r.x, r.y, r.width, r.height, color});
        return;
    }

    // A caret, in what can be edited. (A field paints its own.)
    if (!isEditable(range->startContainer())) return;
    dom::Element* host = editableHostOf(range->startContainer());
    if (focusIsElsewhere(doc, host)) return;
    edit::CaretBox caret;
    if (!edit::caretBox(&doc, metrics, host, {range->startContainer(), range->startOffset()}, caret)) return;
    auto at = layout::blockOrigin(&doc, caret.in);
    if (!at.block) return;
    if (caret.ofElement) {
        const dom::AbsoluteFrame frame = dom::computeAbsoluteFrame(at.block);
        at.x = frame.ox;
        at.y = frame.oy;
    }
    out.blocks[at.block].push_back({caret.x - at.x, caret.y - at.y, 1.5f, caret.height, colorOf(caret.in, {"color", "caret-color"})});
}

}  // namespace

void Engine::Impl::updateSelectionPaint() {
    layout::SelectionPaint next;
    if (document_ && textMetrics_) {
        // A line under what an input method has under way, at the foot of
        // each line it is on, as fields have it.
        if (input_.editComp.active) {
            dom::TextNode* text = editableCompositionTarget();   // drops a stale composition
            if (text && input_.editComp.length > 0) {
                const dom::Element* host = input_.editComp.host.get();
                const bromath::Color color = host ? colorOf(host, {"color"}) : kBlack;
                for (const auto& r : layout::selectionBlockRects(document_.get(), text, input_.editComp.start, text,
                                                                 input_.editComp.start + input_.editComp.length, *textMetrics_))
                    next.blocks[r.block].push_back({r.x, r.y + r.height - 2.0f, r.width, 1.0f, color});
            }
        }
        collect(*document_, *textMetrics_, next);

        // The blocks that paint something else than they did.
        const auto& was = input_.selectionPaint.blocks;
        for (const auto& [block, pieces] : next.blocks) {
            const auto it = was.find(block);
            if (it == was.end() || it->second != pieces) const_cast<dom::Element*>(block)->notePaintChanged();
        }
        for (const auto& [block, pieces] : was)
            if (!next.blocks.count(block) && document_->ownsNode(block)) const_cast<dom::Element*>(block)->notePaintChanged();
    }
    input_.selectionPaint = std::move(next);
    if (drawTraversal_) drawTraversal_->setSelectionPaint(&input_.selectionPaint);
}

}  // namespace bro::engine
