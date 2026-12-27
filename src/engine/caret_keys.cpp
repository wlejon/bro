// The caret's keys, and Selection.modify: caret_moves.h applied to the
// document's selection.

#include "engine/caret_moves.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/input_common.h"
#include "engine/input_editable.h"
#include "platform/keys.h"

#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "layout/shaped_text_metrics.h"

namespace bro::engine {

namespace {

/// One move of the selection's focus end, or of the caret.
void step(dom::Document* doc, htmlayout::layout::TextMetrics& metrics, dom::Element* root, edit::Step by, bool forward, bool extend,
          std::optional<float>& x) {
    dom::Selection* sel = doc->selection();
    if (!extend && !sel->isCollapsed() && by == edit::Step::Character) {
        // A plain arrow leaves a selection at the end it points to.
        if (forward) sel->collapseToEnd();
        else sel->collapseToStart();
        return;
    }
    const edit::Place to = edit::moved(doc, metrics, root, {sel->focusNode(), sel->focusOffset()}, by, forward, x);
    if (extend) sel->extend(to.node, to.offset);
    else sel->collapse(to.node, to.offset);
}

}  // namespace

bool Engine::Impl::caretKey(int keycode, int mod) {
    namespace kc = platform::kc;
    const bool shift = (mod & platform::kmod::Shift) != 0;
    const bool alt = (mod & platform::kmod::Alt) != 0;
    const bool primary = platform::hasPrimaryMod(mod);
    dom::Selection* sel = document_->selection();
    dom::Element* host = editableHostOf(sel->focusNode());
    // Text that is only selected has no caret to move: Shift grows or shrinks the selection.
    if (!host && !shift) return false;

    edit::Step by;
    bool forward = keycode == kc::Right || keycode == kc::Down || keycode == kc::End;
    switch (keycode) {
        case kc::Left:
        case kc::Right:
#ifdef __APPLE__
            by = primary ? edit::Step::LineEnd : alt ? edit::Step::Word : edit::Step::Character;
#else
            if (alt) return false;
            by = primary ? edit::Step::Word : edit::Step::Character;
#endif
            break;
        case kc::Up:
        case kc::Down:
#ifdef __APPLE__
            by = primary ? edit::Step::Document : alt ? edit::Step::Paragraph : edit::Step::Line;
#else
            if (primary || alt) return false;
            by = edit::Step::Line;
#endif
            break;
        case kc::Home:
        case kc::End:
            by = primary ? edit::Step::Document : edit::Step::LineEnd;
            break;
        default:
            return false;
    }
    engine_.flushLayoutForRead(document_.get());
    std::optional<float> x;
    if (by == edit::Step::Line && caretColumn_.node == sel->focusNode() && caretColumn_.offset == sel->focusOffset()) x = caretColumn_.x;
    step(document_.get(), *textMetrics_, host ? host : document_->body(), by, forward, shift, x);
    if (by == edit::Step::Line && x) {
        caretColumn_.node = sel->focusNode();
        caretColumn_.offset = sel->focusOffset();
        caretColumn_.x = *x;
    }
    markAppBaseDirty();
    uiDirty_ = true;
    return true;
}

/// Scrolls the boxes round the caret, and the page, as far as it takes to see it.
void Engine::Impl::showCaret() {
    if (!document_ || !textMetrics_) return;
    dom::Selection* sel = document_->selection();
    dom::Element* host = sel ? editableHostOf(sel->focusNode()) : nullptr;
    if (!host) return;
    engine_.flushLayoutForRead(document_.get());
    edit::CaretBox box;
    constexpr float kRoom = 4.0f;
    for (dom::Element* el = host; el; el = el->parentElement()) {
        if (!dom::elementClipsOverflow(el) || !dom::scrollRangeOf(el, false).any() || el == document_->documentElement() || el == document_->body())
            continue;
        if (!edit::caretBox(document_.get(), *textMetrics_, host, {sel->focusNode(), sel->focusOffset()}, box)) return;
        const auto view = dom::absoluteBorderBox(el);
        const float top = dom::clampedScrollTopOf(el);
        if (box.y < view.y + kRoom) dom::setElementScrollTop(el, top - (view.y + kRoom - box.y));
        else if (box.y + box.height > view.y + view.height - kRoom)
            dom::setElementScrollTop(el, top + (box.y + box.height - view.y - view.height + kRoom));
    }
    if (!edit::caretBox(document_.get(), *textMetrics_, host, {sel->focusNode(), sel->focusOffset()}, box)) return;
    const auto pr = dom::projectRectThroughAncestors(box.in, box.x, box.y, 1.0f, box.height);
    const auto height = static_cast<float>(engine_.contentHeight());
    if (pr.y < scrollY_ + kRoom) setViewportScrollY(std::max(0.0f, pr.y - kRoom));
    else if (pr.y + pr.height > scrollY_ + height - kRoom)
        setViewportScrollY(std::min(std::max(0.0f, documentHeight_ - height), pr.y + pr.height - height + kRoom));
}

void Engine::modifySelection(dom::Document* doc, const std::string& alter, const std::string& direction, const std::string& granularity) {
    dom::Selection* sel = doc ? doc->selection() : nullptr;
    if (!sel || sel->rangeCount() == 0 || !impl_->textMetrics_ || (alter != "move" && alter != "extend")) return;
    const bool forward = direction == "forward" || direction == "right";
    if (!forward && direction != "backward" && direction != "left") return;
    edit::Step by;
    if (granularity == "character") by = edit::Step::Character;
    else if (granularity == "word") by = edit::Step::Word;
    else if (granularity == "line") by = edit::Step::Line;
    else if (granularity == "lineboundary") by = edit::Step::LineEnd;
    else if (granularity == "paragraph" || granularity == "paragraphboundary") by = edit::Step::Paragraph;
    else if (granularity == "documentboundary") by = edit::Step::Document;
    else return;
    flushLayoutForRead(doc);
    dom::Element* host = editableHostOf(sel->focusNode());
    std::optional<float> x;
    step(doc, *impl_->textMetrics_, host ? host : doc->body(), by, forward, alter == "extend", x);
    impl_->markAppBaseDirty();
}

}  // namespace bro::engine
