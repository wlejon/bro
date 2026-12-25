// document.execCommand and its queries, and the edits that make paragraphs,
// lists and formats. What they do to the tree is in edit_inline.cpp and
// edit_blocks.cpp; typing and deleting are in input_editable.cpp.

#include "engine/edit_blocks.h"
#include "engine/edit_inline.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/input_common.h"
#include "engine/input_editable.h"
#include "layout/control_text.h"
#include "platform/clipboard.h"
#include "platform/keys.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace bro::engine {

using edit::Place;

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

struct BlockCommand {
    const char *name, *inputType;
};
constexpr BlockCommand kBlockCommands[] = {
    {"insertunorderedlist", "insertUnorderedList"}, {"insertorderedlist", "insertOrderedList"},
    {"formatblock", "formatBlock"},                 {"indent", "formatIndent"},
    {"outdent", "formatOutdent"},                   {"justifyleft", "formatJustifyLeft"},
    {"justifycenter", "formatJustifyCenter"},       {"justifyright", "formatJustifyRight"},
    {"justifyfull", "formatJustifyFull"},
};

const BlockCommand* blockCommand(const std::string& name) {
    for (const BlockCommand& c : kBlockCommands)
        if (name == c.name) return &c;
    return nullptr;
}

bool isPlainCommand(const std::string& c) {
    static constexpr std::array names = {"inserttext", "insertlinebreak", "insertparagraph", "delete", "forwarddelete", "undo",
                                         "redo", "selectall", "copy", "cut", "paste"};
    return std::find(names.begin(), names.end(), c) != names.end();
}

/// Those that want a host with formats and paragraphs.
bool isRichCommand(const std::string& c) {
    return edit::formatOf(c) || blockCommand(c) || c == "unlink" || c == "removeformat" || c == "inserthtml" ||
           c == "inserthorizontalrule" || c == "insertimage";
}

std::string alignOf(const std::string& command) {
    return command == "justifyfull" ? "justify" : command.substr(7);
}

/// "h1", "<H1>": a block's name; empty for what formatBlock does not make.
std::string blockTag(std::string v) {
    v = lower(v);
    if (v.size() > 2 && v.front() == '<' && v.back() == '>') v = v.substr(1, v.size() - 2);
    for (const char* t : {"p", "div", "h1", "h2", "h3", "h4", "h5", "h6", "pre", "blockquote", "address", "article", "aside",
                          "section", "header", "footer", "main", "nav", "dd", "dt", "figcaption"})
        if (v == t) return v;
    return "";
}

/// fontSize takes 1 to 7, as <font size> did, or a CSS size.
std::string fontSize(const std::string& v) {
    static constexpr const char* sizes[] = {"x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large"};
    return v.size() == 1 && v[0] >= '1' && v[0] <= '7' ? sizes[v[0] - '1'] : v;
}

std::string escaped(const std::string& s) {
    std::string out;
    for (char c : s) out += c == '&' ? "&amp;" : c == '"' ? "&quot;" : c == '<' ? "&lt;" : std::string(1, c);
    return out;
}

/// The selection's two ends in the order of the tree.
struct Span {
    Place from, to;
};
Span spanOf(const EditCaret& c) {
    const dom::Range* r = c.sel->getRangeAt(0);
    return {{r->startContainer(), r->startOffset()}, {r->endContainer(), r->endOffset()}};
}

edit::Lines linesIn(dom::Document* doc, const EditCaret& c, const std::string& separator) {
    const Span s = spanOf(c);
    edit::Lines lines = edit::linesOf(doc, c.host, s.from, s.to, separator);
    // A selection that ends before the first letter of a line is not in that line.
    if (lines.size() > 1 && edit::blockOf(s.to.node, c.host) == lines.back() && edit::atStart(lines.back(), s.to)) lines.pop_back();
    return lines;
}

}  // namespace

bool isRichHost(dom::Element* host) {
    if (!host || lower(host->getAttribute("contenteditable")) == "plaintext-only") return false;
    const auto it = host->computedStyle().find("display");
    return it == host->computedStyle().end() || it->second != "inline";
}

Engine::Impl::EditPending* Engine::Impl::editPendingAt(dom::Node* node, int offset) {
    return !editPending_.formats.empty() && editPending_.node == node && editPending_.offset == offset ? &editPending_ : nullptr;
}

/// Text at the selection, in place of what is selected: a line for each line
/// of it, in the formats chosen at the caret.
void Engine::Impl::editInsertPlain(dom::Element* host, const std::string& text) {
    dom::Document* doc = document_.get();
    dom::Selection* sel = doc->selection();
    EditPending pending;
    if (const dom::Range* r = sel->getRangeAt(0))
        if (const EditPending* p = editPendingAt(r->startContainer(), r->startOffset())) pending = *p;
    editPending_ = {};

    auto put = [&](const std::string& line) {
        if (line.empty()) return;
        // Typed over a selection, the text takes the look of what it replaces, whose line stays.
        int off = 0;
        bool created = false;
        dom::TextNode* tn = selectionCaretTextPosition(doc, off, created);
        if (!tn) return;
        if (dom::Node* br = edit::fillerAt(host, {tn, off})) br->parentNode()->removeChild(br);
        sel->collapse(tn, off);
        selectionInsertText(doc, line);
    };

    const bool lines = isRichHost(host) && text.find('\n') != std::string::npos;
    if (!lines) {
        put(text);
    } else {
        for (size_t at = 0;;) {
            const size_t end = text.find('\n', at);
            std::string line = text.substr(at, end == std::string::npos ? end : end - at);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() && at == 0 && !sel->isCollapsed()) editDeleteSelected();
            put(line);
            if (end == std::string::npos) break;
            const Place to = edit::newParagraph(doc, host, {sel->focusNode(), sel->focusOffset()}, editSeparator_);
            sel->collapse(to.node, to.offset);
            at = end + 1;
        }
    }

    if (pending.formats.empty() || text.empty() || lines) return;
    Place to{sel->focusNode(), sel->focusOffset()};
    dom::TextNode* tn = edit::asText(to.node);
    if (!tn) return;
    // White space may have been written otherwise than it was typed, a no-break space being two bytes.
    int start = to.offset;
    for (size_t n = static_cast<size_t>(std::count_if(text.begin(), text.end(), [](char ch) { return (ch & 0xC0) != 0x80; })); n > 0 && start > 0; --n) start = layout::utf8Prev(tn->data(), start);
    Place from{tn, start};
    const std::vector<dom::Node*> leaves = edit::leavesOf(host, from, to, true);
    if (leaves.empty()) return;
    for (const auto& [command, value] : pending.formats) {
        const edit::Format& f = *edit::formatOf(command);
        if (value) edit::setFormat(doc, host, leaves, f, *value);
        else edit::clearFormat(doc, host, leaves, f);
    }
    Place caret = edit::backOf(leaves.back());
    edit::tidy(edit::holderOf(caret.node, host), {&caret});
    sel->collapse(caret.node, caret.offset);
}

void Engine::Impl::editDeleteSelected() {
    dom::Range* r = document_->selection()->getRangeAt(0);
    if (!r || r->collapsed()) return;
    dom::Node* after = nullptr;
    int off = 0;
    deleteRangeContents(document_.get(), *r, after, off);
    if (after) document_->selection()->collapse(after, off);
}

bool Engine::Impl::editInsertParagraph() { return editInsertParagraph(/*typed=*/false); }

bool Engine::Impl::editInsertParagraph(bool typed) {
    const EditCaret c = activeTextControlOf(document_.get()) ? EditCaret{} : editCaretOf(document_.get());
    // In a textarea, a host of one line, or preformatted text, Enter is a line break.
    const auto& style = c ? edit::holderOf(c.node, c.host)->computedStyle() : htmlayout::css::ComputedStyle{};
    const auto space = style.find("white-space");
    if (!c || !isRichHost(c.host) || (space != style.end() && space->second == "pre")) return editInsertLineBreak(typed);
    runEditableMutation(document_.get(), c.node, "insertParagraph", "", [&] {
        const EditCaret now = editCaretOf(document_.get());
        if (!now) return;
        EditUndoScope undo(editUndo_.get(), document_.get(), now.host, nullptr, DomUndoStack::Kind::Discrete);
        editDeleteSelected();
        const Place at = edit::newParagraph(document_.get(), now.host, {now.sel->focusNode(), now.sel->focusOffset()}, editSeparator_);
        now.sel->collapse(at.node, at.offset);
        undo.commit();
    }, typed);
    uiDirty_ = true;
    return true;
}

bool Engine::Impl::editFormat(const std::string& command, const std::string& given) {
    const EditCaret c = editCaretOf(document_.get());
    if (!c || !isRichHost(c.host)) return false;
    const edit::Format* f = edit::formatOf(command);
    const bool takesValue = f && !f->off;
    if (takesValue && given.empty()) return false;
    const std::string value = command == "fontsize" ? fontSize(given) : given;

    if (c.sel->isCollapsed()) {
        if (command == "createlink" || command == "unlink" || !f) return command == "removeformat";
        // For what is typed next here.
        if (!editPendingAt(c.node, c.offset)) editPending_ = {c.node, c.offset, {}};
        if (takesValue) editPending_.formats[command] = value;
        else if (editState(command, false) == "true") editPending_.formats[command] = std::nullopt;
        else editPending_.formats[command] = "";
        document_->selection()->schedulePendingChange();
        uiDirty_ = true;
        return true;
    }

    const bool on = f && !takesValue && editState(command, false) == "true";
    const char* type = f ? f->inputType : command == "unlink" ? "unlink" : "formatRemove";
    runEditableMutation(document_.get(), c.node, type, takesValue ? value : "", [&] {
        const EditCaret now = editCaretOf(document_.get());
        if (!now) return;
        dom::Document* doc = document_.get();
        EditUndoScope undo(editUndo_.get(), doc, now.host, nullptr, DomUndoStack::Kind::Discrete);
        const bool backward = now.sel->getRangeAt(0)->startContainer() == now.sel->focusNode() &&
                              now.sel->getRangeAt(0)->startOffset() == now.sel->focusOffset();
        Span s = spanOf(now);
        const std::vector<dom::Node*> leaves = edit::leavesOf(now.host, s.from, s.to, true);
        if (leaves.empty()) return;
        if (command == "unlink") {
            edit::clearFormat(doc, now.host, leaves, *edit::formatOf("createlink"));
        } else if (!f) {
            edit::clearAll(doc, now.host, leaves);
        } else if (on) {
            edit::clearFormat(doc, now.host, leaves, *f);
        } else {
            edit::setFormat(doc, now.host, leaves, *f, value);
        }
        // The same letters stay selected.
        dom::Node *a = leaves.front(), *b = leaves.back();
        Place from = edit::asText(a) ? Place{a, 0} : edit::before(a);
        Place to = edit::asText(b) ? edit::backOf(b) : edit::after(b);
        edit::tidy(now.host, {&from, &to});
        if (backward) std::swap(from, to);
        now.sel->setRange(from.node, from.offset, to.node, to.offset, backward ? dom::Selection::Backward : dom::Selection::Forward);
        undo.commit();
    });
    uiDirty_ = true;
    return true;
}

bool Engine::Impl::editBlocks(const std::string& command, const std::string& value) {
    const EditCaret c = editCaretOf(document_.get());
    if (!c || !isRichHost(c.host)) return false;
    const std::string tag = command == "formatblock" ? blockTag(value) : "";
    if (command == "formatblock" && tag.empty()) return false;
    runEditableMutation(document_.get(), c.node, blockCommand(command)->inputType, tag, [&] {
        const EditCaret now = editCaretOf(document_.get());
        if (!now) return;
        dom::Document* doc = document_.get();
        EditUndoScope undo(editUndo_.get(), doc, now.host, nullptr, DomUndoStack::Kind::Discrete);
        const Place anchor{now.sel->anchorNode(), now.sel->anchorOffset()}, focus{now.node, now.offset};
        const edit::Mark a(anchor), b(focus);
        edit::Lines lines = linesIn(doc, now, editSeparator_);
        Place from, to;
        if (lines.empty()) {
            // Nothing there yet: the line is made.
            if (edit::hasContent(edit::holderOf(now.node, now.host))) return;
            dom::Element* holder = edit::holderOf(now.node, now.host);
            if (holder == now.host) {
                dom::Element* line = doc->createElement(editSeparator_);
                now.host->appendChild(line);
                holder = line;
            }
            edit::keepOpen(doc, holder);
            from = edit::frontOf(holder);
            const edit::Mark mark(from);
            lines = {holder};
            editApplyBlocks(now.host, lines, command, tag);
            from = to = mark.place();
        } else {
            editApplyBlocks(now.host, lines, command, tag);
            from = a.place();
            to = b.place();
        }
        edit::tidy(now.host, {&from, &to});
        now.sel->collapse(from.node, from.offset);
        if (from.node != to.node || from.offset != to.offset) now.sel->extend(to.node, to.offset);
        undo.commit();
    });
    uiDirty_ = true;
    return true;
}

void Engine::Impl::editApplyBlocks(dom::Element* host, const std::vector<dom::Element*>& lines, const std::string& command,
                                   const std::string& tag) {
    dom::Document* doc = document_.get();
    if (command == "formatblock") edit::setBlock(doc, lines, tag);
    else if (command == "insertunorderedlist") edit::toggleList(doc, host, lines, "ul", editSeparator_);
    else if (command == "insertorderedlist") edit::toggleList(doc, host, lines, "ol", editSeparator_);
    else if (command == "indent") edit::indent(doc, lines);
    else if (command == "outdent") edit::outdent(doc, host, lines, editSeparator_);
    else edit::setAlign(lines, alignOf(command));
}

bool Engine::Impl::editInsertHtml(const std::string& html, const char* inputType) {
    const EditCaret c = editCaretOf(document_.get());
    if (!c || !isRichHost(c.host)) return false;
    runEditableMutation(document_.get(), c.node, inputType, "", [&] {
        const EditCaret now = editCaretOf(document_.get());
        if (!now) return;
        dom::Document* doc = document_.get();
        EditUndoScope undo(editUndo_.get(), doc, now.host, nullptr, DomUndoStack::Kind::Discrete);
        editDeleteSelected();
        dom::Range* r = now.sel->getRangeAt(0);
        dom::Node* fragment = r ? r->createContextualFragment(html) : nullptr;
        if (!fragment || fragment->childNodes().empty()) return;
        const std::vector<dom::Node*> nodes = fragment->childNodes();
        const bool blocks = std::any_of(nodes.begin(), nodes.end(), [](dom::Node* n) { return edit::isBlock(n); });
        Place at{now.sel->focusNode(), now.sel->focusOffset()};
        dom::Element* line = edit::holderOf(at.node, now.host);
        dom::Element* rest = nullptr;
        dom::Node* filler = edit::fillerAt(now.host, at);
        if (blocks) {
            // Between what stands before the caret and what stands after it.
            rest = edit::blockOf(edit::newParagraph(doc, now.host, at, editSeparator_).node, now.host);
        } else if (dom::TextNode* t = edit::asText(at.node)) {
            if (at.offset > 0 && at.offset < static_cast<int>(t->length())) {
                dom::TextNode* tail = doc->createTextNode(t->data().substr(static_cast<size_t>(at.offset)));
                t->deleteData(static_cast<size_t>(at.offset), t->length() - static_cast<size_t>(at.offset));
                const Place p = edit::after(t);
                at = p;
                const auto& kids = p.node->childNodes();
                p.node->insertBefore(tail, p.offset < static_cast<int>(kids.size()) ? kids[static_cast<size_t>(p.offset)] : nullptr);
            } else {
                at = at.offset > 0 ? edit::after(t) : edit::before(t);
            }
        }
        for (dom::Node* n : nodes) {
            fragment->removeChild(n);
            if (rest) {
                rest->parentNode()->insertBefore(n, rest);
            } else {
                const auto& kids = at.node->childNodes();
                at.node->insertBefore(n, at.offset < static_cast<int>(kids.size()) ? kids[static_cast<size_t>(at.offset)] : nullptr);
                ++at.offset;
            }
        }
        Place caret;
        if (rest) {
            // An empty line the insertion took the place of goes; under a rule or a picture one stays to type in.
            if (line != now.host && edit::fillerOf(line)) line->parentNode()->removeChild(line);
            const bool typable = edit::isBlock(nodes.back()) && !edit::isTag(nodes.back(), {"HR"});
            if (typable && edit::fillerOf(rest)) {
                rest->parentNode()->removeChild(rest);
                caret = edit::backOf(nodes.back());
            } else {
                caret = edit::frontOf(rest);
            }
        } else {
            if (filler) filler->parentNode()->removeChild(filler);
            caret = edit::asText(nodes.back()) ? edit::backOf(nodes.back()) : edit::after(nodes.back());
        }
        edit::tidy(now.host, {&caret});
        now.sel->collapse(caret.node, caret.offset);
        undo.commit();
    });
    uiDirty_ = true;
    return true;
}

/// queryCommandState ("true" or "false") and queryCommandValue, at the selection.
std::string Engine::Impl::editState(const std::string& command, bool value) {
    const std::string none = value ? "" : "false";
    const EditCaret c = editCaretOf(document_.get(), true);
    if (!c) return none;
    if (const edit::Format* f = edit::formatOf(command)) {
        if (const EditPending* p = editPendingAt(c.node, c.offset); p && c.sel->isCollapsed()) {
            if (const auto it = p->formats.find(command); it != p->formats.end())
                return value ? it->second.value_or("") : it->second ? "true" : "false";
        }
        Span s = spanOf(c);
        std::vector<dom::Node*> leaves;
        if (c.sel->isCollapsed()) leaves = {c.node};
        else leaves = edit::leavesOf(c.host, s.from, s.to, false);
        if (leaves.empty()) return none;
        if (value) return f->off ? (edit::hasFormat(*f, leaves.front(), c.host) ? "true" : "false") : edit::formatValue(*f, leaves.front(), c.host);
        return std::all_of(leaves.begin(), leaves.end(), [&](dom::Node* n) { return edit::hasFormat(*f, n, c.host); }) ? "true" : "false";
    }
    if (!blockCommand(command)) return none;
    if (command == "formatblock") {
        for (dom::Node* n = c.node; n && n != c.host; n = n->parentNode())
            if (const dom::Element* el = edit::asElement(n); el && !blockTag(el->tagName()).empty()) return lower(el->tagName());
        return "";
    }
    const edit::Lines lines = linesIn(nullptr, c, editSeparator_);
    dom::Element* first = lines.empty() ? edit::holderOf(c.node, c.host) : lines.front();
    bool on = false;
    if (command == "insertunorderedlist" || command == "insertorderedlist") {
        on = edit::listOf(lines.empty() ? edit::Lines{first} : lines, c.host) == (command == "insertunorderedlist" ? "ul" : "ol");
    } else if (command.rfind("justify", 0) == 0) {
        const auto it = first->computedStyle().find("text-align");
        std::string align = it == first->computedStyle().end() ? "" : it->second;
        if (align.empty() || align == "start") align = "left";
        on = align == alignOf(command);
    }
    return on ? "true" : "false";
}

// ---- execCommand ---------------------------------------------------------------

bool Engine::queryCommandSupported(const std::string& name) const {
    const std::string cmd = lower(name);
    return isPlainCommand(cmd) || isRichCommand(cmd) || cmd == "defaultparagraphseparator";
}

bool Engine::queryCommandEnabled(const std::string& name) {
    if (!queryCommandSupported(name)) return false;
    const std::string cmd = lower(name);
    if (cmd == "defaultparagraphseparator") return true;
    if (const auto tc = activeTextControlOf(impl_->document_.get())) {
        if (cmd == "selectall") return true;
        if (isRichCommand(cmd)) return false;
        if (cmd == "copy") return tc.input ? tc.input->hasSelection() : tc.textarea->hasSelection();
        if (!tc.editable) return false;
        if (cmd == "cut") return tc.input ? tc.input->hasSelection() : tc.textarea->hasSelection();
        if (cmd == "undo") return tc.input ? tc.input->canUndo() : tc.textarea->canUndo();
        if (cmd == "redo") return tc.input ? tc.input->canRedo() : tc.textarea->canRedo();
        if (cmd == "insertlinebreak" || cmd == "insertparagraph") return tc.textarea != nullptr;
        return true;
    }
    if (cmd == "selectall") return impl_->document_ && impl_->document_->body() != nullptr;
    const EditCaret c = editCaretOf(impl_->document_.get(), true);
    if (!c) return false;
    if (cmd == "undo" || cmd == "redo") {
        auto* stack = impl_->editUndo_->find(c.host);
        if (!stack) return false;
        return (cmd == "redo") ? stack->canRedo() : stack->canUndo();
    }
    if (cmd == "copy" || cmd == "cut" || cmd == "createlink") return !c.sel->isCollapsed();
    return !isRichCommand(cmd) || isRichHost(c.host);
}

bool Engine::queryCommandState(const std::string& name) {
    if (!impl_->document_) return false;
    flushLayoutForRead(impl_->document_.get());  // it is told from the styles
    return impl_->editState(lower(name), false) == "true";
}

bool Engine::queryCommandIndeterm(const std::string& name) {
    if (!impl_->document_) return false;
    const std::string command = lower(name);
    const edit::Format* f = edit::formatOf(command);
    if (!f) return false;
    flushLayoutForRead(impl_->document_.get());
    const EditCaret c = editCaretOf(impl_->document_.get(), true);
    if (!c || c.sel->isCollapsed()) return false;
    Span s = spanOf(c);
    const std::vector<dom::Node*> leaves = edit::leavesOf(c.host, s.from, s.to, false);
    return std::any_of(leaves.begin(), leaves.end(), [&](dom::Node* n) {
        if (f->off) return edit::hasFormat(*f, n, c.host) != edit::hasFormat(*f, leaves.front(), c.host);
        return edit::formatValue(*f, n, c.host) != edit::formatValue(*f, leaves.front(), c.host);
    });
}

std::string Engine::queryCommandValue(const std::string& name) {
    if (!impl_->document_) return "";
    const std::string cmd = lower(name);
    if (cmd == "defaultparagraphseparator") return impl_->editSeparator_;
    flushLayoutForRead(impl_->document_.get());
    return impl_->editState(cmd, true);
}

bool Engine::execCommand(const std::string& name, bool /*showUI*/, const std::string& value) {
    if (!impl_->document_) return false;
    const std::string cmd = lower(name);

    if (cmd == "defaultparagraphseparator") {
        const std::string tag = lower(value);
        if (tag != "p" && tag != "div") return false;
        impl_->editSeparator_ = tag;
        return true;
    }
    if (isRichCommand(cmd)) {
        if (activeTextControlOf(impl_->document_.get())) return false;
        flushLayoutForRead(impl_->document_.get());
        if (cmd == "inserthtml") return impl_->editInsertHtml(value, "insertHTML");
        if (cmd == "inserthorizontalrule") return impl_->editInsertHtml("<hr>", "insertHorizontalRule");
        if (cmd == "insertimage") return !value.empty() && impl_->editInsertHtml("<img src=\"" + escaped(value) + "\">", "insertImage");
        return blockCommand(cmd) ? impl_->editBlocks(cmd, value) : impl_->editFormat(cmd, value);
    }
    if (cmd == "inserttext") {
        if (value.empty()) {
            if (const auto tc = activeTextControlOf(impl_->document_.get())) {
                if (!tc.editable) return false;
                if (tc.input ? tc.input->hasSelection() : tc.textarea->hasSelection())
                    return impl_->editDeleteAtCaret(/*backward=*/true);
                return true;
            }
            return editCaretOf(impl_->document_.get(), true) ? true : false;
        }
        return impl_->editInsertTextAtSelection(value);
    }
    if (cmd == "insertlinebreak") return impl_->editInsertLineBreak();
    if (cmd == "insertparagraph") return impl_->editInsertParagraph();
    if (cmd == "delete") return impl_->editDeleteAtCaret(/*backward=*/true);
    if (cmd == "forwarddelete") return impl_->editDeleteAtCaret(/*backward=*/false);
    if (cmd == "undo") return impl_->editHistoryStep(/*redo=*/false);
    if (cmd == "redo") return impl_->editHistoryStep(/*redo=*/true);
    if (cmd == "selectall") return impl_->editSelectAll();
    if (cmd == "copy" || cmd == "cut") {
        bool stored = false;
        if (cmd == "copy") simulateCopy(&stored);
        else simulateCut(&stored);
        return stored;
    }
    if (cmd == "paste") {
        const std::string text = platform::getClipboardText();
        if (text.empty()) return false;
        if (const auto tc = activeTextControlOf(impl_->document_.get()); tc ? !tc.editable : !editCaretOf(impl_->document_.get(), true))
            return false;
        simulatePaste(text);
        return true;
    }
    return false;
}

}  // namespace bro::engine
