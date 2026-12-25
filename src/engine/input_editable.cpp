#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/input_common.h"
#include "engine/input_editable.h"
#include "engine/caret_moves.h"
#include "engine/edit_blocks.h"
#include "platform/clipboard.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "dom/text_node.h"
#include "dom/text_offsets.h"
#include "engine/replaced_elements.h"
#include "layout/control_text.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/key_handle_result.h"
#include "util/time.h"
#include "platform/keys.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <vector>

namespace bro::engine {

EditUndoScope::EditUndoScope(DomUndoHistories* hist, dom::Document* doc,
                             dom::Element* host, dom::TextNode* tn,
                             DomUndoStack::Kind kind)
    : hist_(hist), doc_(doc), host_(host), tn_(tn), kind_(kind) {
    if (!hist_ || !host_ || !doc_) return;
    selBefore_ = DomUndoStack::selectionOf(doc_, host_);
    if (tn_) beforeData_ = tn_->data();
    else beforeHTML_ = host_->innerHTML();
}

void EditUndoScope::commit() {
    if (!hist_ || !host_ || !doc_) return;
    const auto selAfter = DomUndoStack::selectionOf(doc_, host_);
    const double now = util::currentTimeMs();
    auto& stack = hist_->forHost(doc_, host_);
    if (tn_) {
        stack.recordTextEdit(host_, tn_, beforeData_, tn_->data(),
                             selBefore_, selAfter, kind_, now, filler_);
    } else {
        stack.recordStructural(host_, beforeHTML_, host_->innerHTML(),
                               selBefore_, selAfter, now);
    }
}

namespace {

int indexInParent(bro::dom::Node* n) {
    auto* p = n ? n->parentNode() : nullptr;
    if (!p) return -1;
    const auto& kids = p->childNodes();
    for (size_t i = 0; i < kids.size(); ++i)
        if (kids[i] == n) return static_cast<int>(i);
    return -1;
}

bro::dom::Node* deepestLast(bro::dom::Node* n) {
    while (n && !n->childNodes().empty()) n = n->childNodes().back();
    return n;
}

bro::dom::Node* deepestFirst(bro::dom::Node* n) {
    while (n && !n->childNodes().empty()) n = n->childNodes().front();
    return n;
}

bool isBrElement(bro::dom::Node* n) {
    return n && n->nodeType() == bro::dom::NodeType::Element &&
           static_cast<bro::dom::Element*>(n)->tagName() == "BR";
}

bro::dom::Node* prevLeafWithin(bro::dom::Node* n, bro::dom::Element* host) {
    while (n && n != host) {
        const int i = indexInParent(n);
        auto* p = n->parentNode();
        if (i > 0) return deepestLast(p->childNodes()[i - 1]);
        n = p;
    }
    return nullptr;
}

bro::dom::Node* nextLeafWithin(bro::dom::Node* n, bro::dom::Element* host) {
    while (n && n != host) {
        const int i = indexInParent(n);
        auto* p = n->parentNode();
        if (i >= 0 && i + 1 < static_cast<int>(p->childNodes().size()))
            return deepestFirst(p->childNodes()[i + 1]);
        n = p;
    }
    return nullptr;
}

struct EditDeleteTarget {
    bro::dom::TextNode* text = nullptr;
    int start = 0;
    int end = 0;
    bro::dom::Node* remove = nullptr;
};

EditDeleteTarget resolveDeleteTarget(bro::dom::Node* node, int offset,
                                     bro::dom::Element* host, int dir) {
    EditDeleteTarget out;
    if (!node || !host) return out;

    auto spliceAt = [&](bro::dom::TextNode* t, int off) {
        const std::string& d = t->data();
        out.text = t;
        if (dir < 0) { out.start = bro::layout::utf8Prev(d, off); out.end = off; }
        else         { out.start = off; out.end = bro::layout::utf8Next(d, off); }
    };

    bro::dom::Node* leaf = nullptr;
    if (node->nodeType() == bro::dom::NodeType::Text) {
        auto* t = static_cast<bro::dom::TextNode*>(node);
        const int len = static_cast<int>(t->length());
        offset = std::clamp(offset, 0, len);
        if (dir < 0 ? offset > 0 : offset < len) { spliceAt(t, offset); return out; }
        leaf = (dir < 0) ? prevLeafWithin(t, host) : nextLeafWithin(t, host);
    } else {
        const auto& kids = node->childNodes();
        offset = std::clamp(offset, 0, static_cast<int>(kids.size()));
        if (dir < 0)
            leaf = (offset > 0) ? deepestLast(kids[offset - 1])
                                : prevLeafWithin(node, host);
        else
            leaf = (offset < static_cast<int>(kids.size()))
                       ? deepestFirst(kids[offset])
                       : nextLeafWithin(node, host);
    }

    while (leaf) {
        if (leaf->nodeType() == bro::dom::NodeType::Text) {
            auto* t = static_cast<bro::dom::TextNode*>(leaf);
            const int len = static_cast<int>(t->length());
            if (len > 0) { spliceAt(t, dir < 0 ? len : 0); return out; }
        } else if (isBrElement(leaf)) {
            out.remove = leaf;
            return out;
        }
        leaf = (dir < 0) ? prevLeafWithin(leaf, host) : nextLeafWithin(leaf, host);
    }
    return out;
}

void pruneAndMerge(bro::dom::Element* host,
                   bro::dom::Node*& caretNode, int& caretOff) {
    if (!host || !caretNode) return;

    if (caretNode->nodeType() == bro::dom::NodeType::Text &&
        static_cast<bro::dom::TextNode*>(caretNode)->length() == 0 &&
        caretNode->parentNode() && caretNode->parentNode() != host) {
        auto* p = caretNode->parentNode();
        p->removeChild(caretNode);
        caretNode = p;
        caretOff = static_cast<int>(p->childNodes().size());
    }
    while (caretNode != host && !edit::isBlock(caretNode) && caretNode->childNodes().empty() &&
           caretNode->nodeType() == bro::dom::NodeType::Element &&
           caretNode->parentNode()) {
        auto* p = caretNode->parentNode();
        const int idx = indexInParent(caretNode);
        p->removeChild(caretNode);
        caretNode = p;
        caretOff = idx < 0 ? 0 : idx;
        if (p == host) break;
    }

    // An emptied line stays, held open.
    if (auto* block = edit::blockOf(caretNode, host); block && !edit::hasContent(block)) {
        edit::keepOpen(host->document(), block);
        const edit::Place front = edit::frontOf(block);
        caretNode = front.node;
        caretOff = front.offset;
        return;
    }

    if (caretNode->nodeType() != bro::dom::NodeType::Element) return;
    auto& kids = caretNode->childNodes();
    if (caretOff <= 0 || caretOff >= static_cast<int>(kids.size())) return;
    auto* left = kids[caretOff - 1];
    auto* right = kids[caretOff];
    if (left->nodeType() != bro::dom::NodeType::Text ||
        right->nodeType() != bro::dom::NodeType::Text) return;
    auto* lt = static_cast<bro::dom::TextNode*>(left);
    auto* rt = static_cast<bro::dom::TextNode*>(right);
    const int join = static_cast<int>(lt->length());
    lt->appendData(rt->data());
    caretNode->removeChild(rt);
    caretNode = lt;
    caretOff = join;
}

constexpr char kNbspUtf8[] = "\xc2\xa0";

bool isRebalanceSpace(const std::string& s, size_t i, size_t& len) {
    if (s[i] == ' ') { len = 1; return true; }
    if (i + 1 < s.size() &&
        static_cast<unsigned char>(s[i]) == 0xC2 &&
        static_cast<unsigned char>(s[i + 1]) == 0xA0) { len = 2; return true; }
    return false;
}

bool rebalanceWhitespace(std::string& data, int& caret) {
    std::string out;
    out.reserve(data.size());
    int newCaret = caret;

    size_t i = 0;
    while (i < data.size()) {
        size_t len = 0;
        if (!isRebalanceSpace(data, i, len)) {
            if (static_cast<int>(i) == caret) newCaret = static_cast<int>(out.size());
            out += data[i];
            ++i;
            continue;
        }
        std::vector<size_t> srcOffsets;
        size_t j = i;
        while (j < data.size()) {
            size_t l = 0;
            if (!isRebalanceSpace(data, j, l)) break;
            srcOffsets.push_back(j);
            j += l;
        }
        const size_t n = srcOffsets.size();
        const bool atStart = (i == 0);
        const bool atEnd   = (j == data.size());

        for (size_t k = 0; k < n; ++k) {
            bool nbsp = (k % 2 == 0);
            if (k + 1 == n && atEnd) nbsp = true;
            if (n == 1 && !atStart && !atEnd) nbsp = false;
            if (static_cast<int>(srcOffsets[k]) == caret)
                newCaret = static_cast<int>(out.size());
            if (nbsp) out += kNbspUtf8; else out += ' ';
        }
        if (static_cast<int>(j) == caret) newCaret = static_cast<int>(out.size());
        i = j;
    }
    if (static_cast<int>(data.size()) == caret) newCaret = static_cast<int>(out.size());

    bool changed = (out != data);
    if (changed) { data = std::move(out); caret = newCaret; }
    return changed;
}

bool collapsesWhitespace(bro::dom::Node* textNode) {
    for (bro::dom::Node* n = textNode; n; n = n->parentNode()) {
        if (n->nodeType() != bro::dom::NodeType::Element) continue;
        const auto& style = static_cast<bro::dom::Element*>(n)->computedStyle();
        auto it = style.find("white-space");
        if (it == style.end()) continue;
        return it->second == "normal" || it->second == "nowrap";
    }
    return true;
}

} // namespace

void rebalanceAfterEdit(bro::dom::Document* doc,
                        bro::dom::TextNode* tn, int caret) {
    if (!tn || !collapsesWhitespace(tn)) return;
    std::string data = tn->data();
    int newCaret = caret;
    if (!rebalanceWhitespace(data, newCaret)) return;
    tn->setData(data);
    doc->selection()->collapse(tn, newCaret);
}

EditCaret editCaretOf(bro::dom::Document* doc, bool asked) {
    EditCaret c;
    if (!doc) return c;
    auto* sel = doc->selection();
    if (!sel || sel->rangeCount() == 0) return c;
    auto* focusN = sel->focusNode();
    if (!focusN || !inEditableHost(focusN)) return c;
    edit::Place at{focusN, sel->focusOffset()};
    if (sel->isCollapsed()) {
        const edit::Place in = edit::inLine(at);
        if (in.node != at.node || in.offset != at.offset) {
            at = in;
            focusN = in.node;
            if (!asked) sel->collapse(at.node, at.offset);
        }
    }
    c.sel = sel;
    c.node = focusN;
    c.offset = at.offset;
    c.text = (focusN->nodeType() == bro::dom::NodeType::Text)
                 ? static_cast<bro::dom::TextNode*>(focusN) : nullptr;
    c.host = editableHostOf(focusN);
    return c;
}

dom::TextNode* selectionCaretTextPosition(dom::Document* doc,
                                         int& off, bool& created) {
    off = 0;
    created = false;
    if (!doc) return nullptr;
    auto* sel = doc->selection();
    if (!sel || sel->rangeCount() == 0) return nullptr;
    auto* range = sel->getRangeAt(0);
    if (!range) return nullptr;

    dom::Node* caretNode = nullptr;
    int caretOff = 0;
    if (!range->collapsed()) {
        deleteRangeContents(doc, *range, caretNode, caretOff);
    } else {
        caretNode = range->startContainer();
        caretOff = range->startOffset();
    }
    if (!caretNode) return nullptr;

    if (caretNode->nodeType() == dom::NodeType::Text) {
        off = caretOff;
        return static_cast<dom::TextNode*>(caretNode);
    }
    if (caretNode->nodeType() == dom::NodeType::Element) {
        auto* el = static_cast<dom::Element*>(caretNode);
        auto* tn = doc->createTextNode("");
        auto& kids = el->childNodes();
        if (caretOff >= static_cast<int>(kids.size())) {
            el->appendChild(tn);
        } else {
            el->insertBefore(tn, kids[caretOff]);
        }
        created = true;
        return tn;
    }
    return nullptr;
}

void selectionInsertText(dom::Document* doc, const std::string& text) {
    int off = 0;
    bool created = false;
    auto* tn = selectionCaretTextPosition(doc, off, created);
    if (!tn) return;
    tn->insertData(static_cast<size_t>(off), text);
    const int caret = off + static_cast<int>(text.size());
    doc->selection()->collapse(tn, caret);
    rebalanceAfterEdit(doc, tn, caret);
}

ActiveTextControl activeTextControlOf(dom::Document* doc) {
    ActiveTextControl out;
    if (!doc) return out;
    dom::Element* active = doc->activeElement();
    if (!active) return out;
    if (auto* in = getElInput(active); in && in->isFocused() && in->isTextType(active)) {
        out.el = active;
        out.input = in;
    } else if (auto* ta = getElTextarea(active); ta && ta->isFocused()) {
        out.el = active;
        out.textarea = ta;
    } else {
        return out;
    }
    const bool disabled = active->hasAttribute("disabled") && active->getAttribute("disabled") != "false";
    const bool readonly = active->hasAttribute("readonly") && active->getAttribute("readonly") != "false";
    out.editable = !disabled && !readonly;
    return out;
}

namespace {

// The selection as an edit's target: a boundary beside a text is one in it.
dom::TargetRange selectedTarget(dom::Element* host) {
    dom::TargetRange out;
    auto* sel = host->document() ? host->document()->selection() : nullptr;
    const dom::Range* r = sel && sel->rangeCount() > 0 ? sel->getRangeAt(0) : nullptr;
    if (!r || editableHostOf(r->startContainer()) != host || !inEditableHost(r->endContainer())) return out;
    out = {r->startContainer(), r->startOffset(), r->endContainer(), r->endOffset()};
    if (r->collapsed()) return out;
    if (out.start->nodeType() == dom::NodeType::Element) {
        const auto& kids = out.start->childNodes();
        if (out.startOffset < static_cast<int>(kids.size()))
            if (auto* t = edit::asText(deepestFirst(kids[static_cast<size_t>(out.startOffset)]))) {
                out.start = t;
                out.startOffset = 0;
            }
    }
    if (out.end->nodeType() == dom::NodeType::Element && out.endOffset > 0) {
        const auto& kids = out.end->childNodes();
        if (out.endOffset <= static_cast<int>(kids.size()))
            if (auto* t = edit::asText(deepestLast(kids[static_cast<size_t>(out.endOffset - 1)]))) {
                out.end = t;
                out.endOffset = static_cast<int>(t->length());
            }
    }
    return out;
}

// What Backspace or Delete at a caret takes: a letter, a break, or what lies
// between this line and the one beside it. The caret itself where there is
// nothing to take.
dom::TargetRange deleteTargetAt(const EditCaret& c, bool backward) {
    const dom::TargetRange caret{c.node, c.offset, c.node, c.offset};
    const bool within = c.text && (backward ? c.offset > 0 : c.offset < static_cast<int>(c.text->length()));
    if (!within) {
        dom::Node* beside = edit::leafBeside(c.host, {c.node, c.offset}, backward);
        if (!beside) return caret;
        if (edit::blockOf(beside, c.host) != edit::blockOf(c.node, c.host)) {
            const edit::Place edge = backward ? edit::backOf(beside) : edit::frontOf(beside);
            if (!edge.node) return caret;
            return backward ? dom::TargetRange{edge.node, edge.offset, c.node, c.offset}
                            : dom::TargetRange{c.node, c.offset, edge.node, edge.offset};
        }
    }
    const EditDeleteTarget t = resolveDeleteTarget(c.node, c.offset, c.host, backward ? -1 : 1);
    if (t.text) return {t.text, t.start, t.text, t.end};
    if (t.remove && t.remove->parentNode()) {
        const int at = indexInParent(t.remove);
        return {t.remove->parentNode(), at, t.remove->parentNode(), at + 1};
    }
    return caret;
}

// The word before or after a caret; the caret itself where there is none.
dom::TargetRange wordTargetAt(const EditCaret& c, htmlayout::layout::TextMetrics& metrics, bool backward) {
    std::optional<float> column;
    const edit::Place to = edit::moved(c.host->document(), metrics, c.host, {c.node, c.offset}, edit::Step::Word, !backward, column);
    if (!to.node) return {c.node, c.offset, c.node, c.offset};
    return backward ? dom::TargetRange{to.node, to.offset, c.node, c.offset}
                    : dom::TargetRange{c.node, c.offset, to.node, to.offset};
}

}  // namespace

bool editAllowed(dom::Element* el, const std::string& inputType, const std::string& data, bool typed) {
    return editAllowed(el, inputType, data, EditTold(typed));
}

bool editAllowed(dom::Element* el, const std::string& inputType, const std::string& data, const EditTold& told) {
    if (!el) return false;
    const dom::ElementHandle keep(el->document(), el);
    dom::InputEvent beforeEvt("beforeinput", /*bubbles=*/true, /*cancelable=*/!told.composing);
    beforeEvt.setInputType(inputType);
    beforeEvt.setData(data);
    beforeEvt.setIsComposing(told.composing);
    beforeEvt.setTransfer(told.transfer);
    beforeEvt.setIsTrusted(true);
    // A text control's value is no part of the tree: it has no ranges.
    if (!getElInput(el) && !getElTextarea(el)) {
        dom::TargetRange r = told.target ? *told.target : selectedTarget(el);
        if (r.start && r.end) {
            r.startOffset = dom::nodeOffsetToUtf16(r.start, r.startOffset);
            r.endOffset = dom::nodeOffsetToUtf16(r.end, r.endOffset);
            beforeEvt.setTargetRanges({r});
        }
    }
    dom::dispatchDomEvent(el, beforeEvt);
    if (beforeEvt.defaultPrevented() || !keep.get()) return false;
    if (!told.typed) return true;
    dom::TextEvent textEvt(data.empty() ? "\n" : data);
    textEvt.setIsTrusted(true);
    dom::dispatchDomEvent(keep.get(), textEvt);
    return !textEvt.defaultPrevented() && keep.get();
}

bool Engine::Impl::editDeleteAtCaret(bool backward) {
    if (const auto tc = activeTextControlOf(document_.get())) {
        if (!tc.editable) return false;
        const std::string inputType =
            backward ? "deleteContentBackward" : "deleteContentForward";
        if (!editAllowed(tc.el, inputType, "", /*typed=*/false)) return true;
        const int keycode = backward ? platform::kc::Backspace : platform::kc::Delete;
        auto r = tc.input ? tc.input->handleKeyDown(tc.el, keycode, 0)
                          : tc.textarea->handleKeyDown(tc.el, keycode, 0);
        if (r.handled) applyKeyResult(tc.el, r);
        return r.handled;
    }
    const EditCaret at = editCaretOf(document_.get());
    if (!at) return false;
    const std::string inputType =
        backward ? "deleteContentBackward" : "deleteContentForward";
    const dom::TargetRange target = at.sel->isCollapsed() ? deleteTargetAt(at, backward) : selectedTarget(at.host);
    EditTold told;
    told.target = &target;
    runEditableMutation(document_.get(), at.node, inputType, "",
        [&] {
            // Where a listener left the caret.
            const EditCaret c = editCaretOf(document_.get());
            if (!c) return;
            auto* range = c.sel->getRangeAt(0);
            if (!range) return;
            if (!range->collapsed()) {
                EditUndoScope undo(editUndo_.get(), document_.get(), c.host,
                                   nullptr, DomUndoStack::Kind::Discrete);
                dom::Node* after = nullptr; int afterOff = 0;
                deleteRangeContents(document_.get(), *range, after, afterOff);
                if (after) c.sel->collapse(after, afterOff);
                undo.commit();
                return;
            }

            // At the edge of a line it is the lines that change.
            const bool within = c.text && (backward ? c.offset > 0 : c.offset < static_cast<int>(c.text->length()));
            if (!within) {
                EditUndoScope undo(editUndo_.get(), document_.get(), c.host, nullptr, DomUndoStack::Kind::Discrete);
                edit::Place at{c.node, c.offset};
                if (edit::deleteAcross(document_.get(), c.host, at, backward, editSeparator_)) {
                    c.sel->collapse(at.node, at.offset);
                    undo.commit();
                    return;
                }
            }

            const EditDeleteTarget target =
                resolveDeleteTarget(c.node, c.offset, c.host, backward ? -1 : 1);
            if (!target.text && !target.remove) return;

            const bool sameNodeSplice =
                target.text && target.text == c.text &&
                static_cast<int>(target.text->length()) >
                    (target.end - target.start);
            EditUndoScope undo(
                editUndo_.get(), document_.get(), c.host,
                sameNodeSplice ? target.text : nullptr,
                sameNodeSplice
                    ? (backward ? DomUndoStack::Kind::Backspace
                                : DomUndoStack::Kind::DeleteForward)
                    : DomUndoStack::Kind::Discrete);

            dom::Node* caretNode = nullptr;
            int caretOff = 0;
            if (target.remove) {
                auto* p = target.remove->parentNode();
                const int idx = indexInParent(target.remove);
                if (!p) return;
                p->removeChild(target.remove);
                caretNode = p;
                caretOff = idx < 0 ? 0 : idx;
            } else {
                target.text->deleteData(target.start,
                                        target.end - target.start);
                caretNode = target.text;
                caretOff = target.start;
            }
            if (!sameNodeSplice)
                pruneAndMerge(c.host, caretNode, caretOff);
            if (caretNode) c.sel->collapse(caretNode, caretOff);
            undo.commit();
        }, told);
    uiDirty_ = true;
    return true;
}

bool Engine::Impl::editDeleteWord(bool backward) {
    const EditCaret at = activeTextControlOf(document_.get()) ? EditCaret{} : editCaretOf(document_.get());
    if (!at || !textMetrics_) return false;
    if (!at.sel->isCollapsed()) return editDeleteAtCaret(backward);
    const dom::TargetRange target = wordTargetAt(at, *textMetrics_, backward);
    EditTold told;
    told.target = &target;
    runEditableMutation(document_.get(), at.node, backward ? "deleteWordBackward" : "deleteWordForward", "", [&] {
        const EditCaret c = editCaretOf(document_.get());
        if (!c) return;
        const dom::TargetRange r = c.sel->isCollapsed() ? wordTargetAt(c, *textMetrics_, backward) : selectedTarget(c.host);
        if (!r.start || !r.end || (r.start == r.end && r.startOffset == r.endOffset)) return;
        EditUndoScope undo(editUndo_.get(), document_.get(), c.host, nullptr, DomUndoStack::Kind::Discrete);
        const dom::NodeHandle<dom::Node> otherEnd(document_.get(), backward ? r.end : r.start);
        c.sel->setRange(r.start, r.startOffset, r.end, r.endOffset);
        editDeleteSelected();
        // The inline element whose text all went goes too.
        dom::Node* emptied = otherEnd.get();
        if (emptied && emptied != c.sel->focusNode() && edit::asText(emptied) && edit::asText(emptied)->length() == 0) {
            while (emptied->parentNode() && emptied->parentNode() != c.host && emptied->parentNode()->childNodes().size() == 1 &&
                   !edit::isBlock(emptied->parentNode()))
                emptied = emptied->parentNode();
            if (emptied->parentNode()) emptied->parentNode()->removeChild(emptied);
        }
        dom::Node* node = c.sel->focusNode();
        int offset = c.sel->focusOffset();
        pruneAndMerge(c.host, node, offset);
        if (node) c.sel->collapse(node, offset);
        if (auto* text = edit::asText(node)) rebalanceAfterEdit(document_.get(), text, offset);
        undo.commit();
    }, told);
    uiDirty_ = true;
    return true;
}

bool Engine::Impl::editInsertLineBreak() { return editInsertLineBreak(/*typed=*/false); }

bool Engine::Impl::editInsertLineBreak(bool typed) {
    if (const auto tc = activeTextControlOf(document_.get())) {
        if (!tc.editable || !tc.textarea) return false;
        if (!editAllowed(tc.el, "insertLineBreak", "\n", typed)) return true;
        auto r = tc.textarea->handleKeyDown(tc.el, platform::kc::Return, 0);
        if (r.handled) applyKeyResult(tc.el, r);
        return r.handled;
    }
    const EditCaret asked = editCaretOf(document_.get());
    if (!asked) return false;
    runEditableMutation(document_.get(), asked.node,
        "insertLineBreak", "\n",
        [&] {
            const EditCaret c = editCaretOf(document_.get());
            if (!c) return;
            EditUndoScope undo(editUndo_.get(), document_.get(), c.host,
                               nullptr, DomUndoStack::Kind::Discrete);
            auto* range = c.sel->getRangeAt(0);
            if (!range) return;
            if (!range->collapsed()) {
                dom::Node* after = nullptr; int afterOff = 0;
                deleteRangeContents(document_.get(), *range, after, afterOff);
                if (after) c.sel->collapse(after, afterOff);
            }
            auto* br = document_->createElement("BR");
            range = c.sel->getRangeAt(0);
            if (range) range->insertNode(br);
            if (br->parentNode()) {
                auto* p = br->parentNode();
                const auto& kids = p->childNodes();
                for (size_t i = 0; i < kids.size(); ++i) {
                    if (kids[i] == br) {
                        c.sel->collapse(p, static_cast<int>(i + 1));
                        break;
                    }
                }
                // A break at the very end of a line shows no new row: one more does.
                if (edit::blockOf(br, c.host) && !edit::leafBeside(edit::blockOf(br, c.host), edit::after(br), false))
                    p->insertBefore(document_->createElement("BR"),
                                    edit::indexOf(br) + 1 < static_cast<int>(kids.size()) ? kids[static_cast<size_t>(edit::indexOf(br) + 1)] : nullptr);
            }
            undo.commit();
        },
        typed);
    uiDirty_ = true;
    return true;
}

bool Engine::Impl::editInsertTextAtSelection(const std::string& text, bool typed) {
    if (activeTextControlOf(document_.get())) {
        dom::Element* const el = document_->activeElement();
        if (!activeTextControlOf(document_.get()).editable) return false;
        if (!editAllowed(el, "insertText", text, typed)) return true;
        // A listener may have moved the focus, or made the control anew.
        const auto tc = activeTextControlOf(document_.get());
        if (tc.el != el || !tc.editable) return true;
        auto r = tc.input ? tc.input->handleTextInput(tc.el, text)
                          : tc.textarea->handleTextInput(tc.el, text);
        if (r.handled) applyKeyResult(tc.el, r);
        return r.handled;
    }
    const EditCaret asked = editCaretOf(document_.get());
    if (!asked) return false;
    runEditableMutation(document_.get(), asked.node,
        "insertText", text,
        [&] {
            const EditCaret c = editCaretOf(document_.get());
            if (!c) return;
            auto* r = c.sel->getRangeAt(0);
            if (!r) return;
            // Over a selection, several lines, or in a format chosen for what is typed next.
            const bool formats = editPendingAt(r->startContainer(), r->startOffset()) != nullptr;
            if (!r->collapsed() || formats || text.find('\n') != std::string::npos) {
                EditUndoScope undo(editUndo_.get(), document_.get(), c.host,
                                   nullptr, DomUndoStack::Kind::Discrete);
                editInsertPlain(c.host, text);
                undo.commit();
                return;
            }
            dom::Node* filler = edit::fillerAt(c.host, {r->startContainer(), r->startOffset()});
            int off = 0;
            bool created = false;
            auto* tn = selectionCaretTextPosition(document_.get(), off, created);
            if (!tn) return;
            EditUndoScope undo(editUndo_.get(), document_.get(), c.host, tn,
                               DomUndoStack::Kind::Typing);
            if (filler && edit::indexOf(filler) == edit::indexOf(tn) + 1 && filler->parentNode() == tn->parentNode()) {
                filler->parentNode()->removeChild(filler);
                undo.tookFiller();
            }
            tn->insertData(static_cast<size_t>(off), text);
            const int caret = off + static_cast<int>(text.size());
            document_->selection()->collapse(tn, caret);
            rebalanceAfterEdit(document_.get(), tn, caret);
            undo.commit();
        },
        typed);
    uiDirty_ = true;
    return true;
}

bool Engine::Impl::editHistoryStep(bool redo) {
    // A focused <input>/<textarea> keeps its own history (typing and
    // setRangeText both record into it); execCommand('undo'/'redo') steps
    // that one, as primary+Z / primary+Y do.
    if (dom::Element* active = document_ ? document_->activeElement() : nullptr) {
        layout::KeyHandleResult r;
        const int keycode = redo ? platform::kc::Y : platform::kc::Z;
        if (auto* in = getElInput(active); in && in->isFocused())
            r = in->handleKeyDown(active, keycode, platform::kmod::Ctrl);
        else if (auto* ta = getElTextarea(active); ta && ta->isFocused())
            r = ta->handleKeyDown(active, keycode, platform::kmod::Ctrl);
        else
            r.handled = false;
        if (r.handled) {
            const bool stepped = r.dispatchInput;
            applyKeyResult(active, r);
            return stepped;
        }
    }
    const EditCaret c = editCaretOf(document_.get());
    if (!c) return false;
    auto* stack = editUndo_->find(c.host);
    if (!stack) return false;
    if (redo ? !stack->canRedo() : !stack->canUndo()) return false;
    const char* inputType = redo ? "historyRedo" : "historyUndo";
    runEditableMutation(document_.get(), c.node, inputType, "",
        [&] {
            if (redo) stack->redo(document_.get(), c.host);
            else stack->undo(document_.get(), c.host);
        });
    uiDirty_ = true;
    return true;
}

bool Engine::Impl::editSelectAll() {
    if (!document_) return false;
    if (const auto tc = activeTextControlOf(document_.get())) {
        if (tc.input) tc.input->selectAll();
        else tc.textarea->selectAll();
        markAppBaseDirty();
        uiDirty_ = true;
        return true;
    }
    auto* sel = document_->selection();
    if (!sel) return false;
    dom::Node* host = (sel->rangeCount() > 0) ? sel->focusNode() : nullptr;
    while (host && host->nodeType() != dom::NodeType::Element)
        host = host->parentNode();
    auto* el = static_cast<dom::Element*>(host);
    while (el && !el->hasAttribute("contenteditable"))
        el = el->parentElement();
    dom::Node* target = el ? static_cast<dom::Node*>(el)
                           : static_cast<dom::Node*>(document_->body());
    if (!target) return false;
    sel->selectAllChildren(target);
    uiDirty_ = true;
    return true;
}

} // namespace bro::engine
