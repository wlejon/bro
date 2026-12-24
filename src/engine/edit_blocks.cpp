#include "engine/edit_blocks.h"

#include <algorithm>
#include <cctype>

namespace bro::engine::edit {

namespace {

bool isHeading(const dom::Node* n) { return isTag(n, {"H1", "H2", "H3", "H4", "H5", "H6"}); }
bool isCell(const dom::Node* n) { return isTag(n, {"TD", "TH", "CAPTION"}); }

bool holds(const dom::Node* outer, const dom::Node* n) {
    for (; n; n = n->parentNode())
        if (n == outer) return true;
    return false;
}

void remove(dom::Node* n) {
    if (n->parentNode()) n->parentNode()->removeChild(n);
}

void putBefore(dom::Node* n, dom::Node* ref) { ref->parentNode()->insertBefore(n, ref); }

void putAfter(dom::Node* n, dom::Node* ref) {
    const auto& kids = ref->parentNode()->childNodes();
    const size_t i = static_cast<size_t>(indexOf(ref) + 1);
    ref->parentNode()->insertBefore(n, i < kids.size() ? kids[i] : nullptr);
}

void moveTo(dom::Node* n, dom::Element* to) {
    remove(n);
    to->appendChild(n);
}

/// Inline elements a cut left with nothing in them.
void dropShells(dom::Element* block) {
    if (!hasContent(block)) return;
    for (dom::Node* k : std::vector<dom::Node*>(block->childNodes())) {
        dom::Element* el = asElement(k);
        if (!el || isBlock(el)) continue;
        if (!hasContent(el)) remove(el);
        else dropShells(el);
    }
}

/// Removes `n` and, up to the host, what then holds nothing.
void removeEmptied(dom::Node* n, dom::Element* host) {
    while (n && n != host) {
        dom::Node* p = n->parentNode();
        remove(n);
        if (hasContent(p)) return;
        n = p;
    }
}

/// An item leaves its list: one level up in a list of lists, else a plain line. Returns the line.
dom::Element* leaveList(dom::Document* doc, dom::Element* host, dom::Element* item, const std::string& separator) {
    dom::Element* list = asElement(item->parentNode());
    if (!list || !isList(list) || list == host) return item;
    dom::Element* rest = nullptr;
    if (indexOf(item) + 1 < static_cast<int>(list->childNodes().size())) {
        rest = splitAt(list, after(item));
        if (!hasContent(rest)) {
            remove(rest);
            rest = nullptr;
        }
    }
    dom::Element* up = asElement(list->parentNode());
    dom::Element* line = item;
    if (isTag(up, {"LI"}) && up != host) {
        remove(item);
        putAfter(item, up);
        if (rest) moveTo(rest, item);
    } else if (isList(up)) {
        remove(item);
        putAfter(item, list);
    } else {
        remove(item);
        dom::Node* at = list;
        line = nullptr;
        for (dom::Node* k : std::vector<dom::Node*>(item->childNodes())) {
            item->removeChild(k);
            if (isBlock(k)) {
                putAfter(k, at);
                at = k;
                if (!line) line = asElement(k);
                continue;
            }
            if (!line || at != line || line->tagName() == "UL" || line->tagName() == "OL") {
                if (!hasContent(k)) continue;
                dom::Element* p = doc->createElement(separator);
                putAfter(p, at);
                at = p;
                if (!line) line = p;
            }
            asElement(at)->appendChild(k);
        }
        if (!line) {
            line = doc->createElement(separator);
            putAfter(line, at);
        }
        keepOpen(doc, line);
    }
    if (!hasContent(list)) remove(list);
    return line;
}

/// Lists of one kind side by side are one.
void joinLists(dom::Element* list) {
    auto beside = [&](int by) -> dom::Element* {
        const auto& kids = list->parentNode()->childNodes();
        for (int i = indexOf(list) + by; i >= 0 && i < static_cast<int>(kids.size()); i += by) {
            dom::Node* k = kids[static_cast<size_t>(i)];
            if (dom::TextNode* t = asText(k); t && t->data().find_first_not_of(" \t\r\n") == std::string::npos) continue;
            dom::Element* el = asElement(k);
            return el && el->tagName() == list->tagName() ? el : nullptr;
        }
        return nullptr;
    };
    if (dom::Element* next = beside(1)) {
        moveChildren(next, list);
        remove(next);
    }
    if (dom::Element* prev = beside(-1)) {
        moveChildren(list, prev);
        remove(list);
    }
}

dom::Element* itemOf(dom::Element* line, dom::Element* host) {
    for (dom::Node* n = line; n && n != host; n = n->parentNode())
        if (isTag(n, {"LI"})) return asElement(n);
    return nullptr;
}

/// The caret in a line lying among blocks, or in the host itself.
Place newLooseLine(dom::Document* doc, dom::Element* box, Place at, const std::string& separator) {
    // Cut down to the box, so that the line after the place begins at a child of it.
    int index = at.offset;
    if (at.node != box) {
        dom::Node* top = at.node;
        while (top->parentNode() != box) top = top->parentNode();
        if (dom::TextNode* t = asText(top)) {
            dom::TextNode* tail = doc->createTextNode(t->data().substr(static_cast<size_t>(at.offset)));
            t->deleteData(static_cast<size_t>(at.offset), t->length() - static_cast<size_t>(at.offset));
            putAfter(tail, t);
            index = indexOf(tail);
        } else {
            index = indexOf(splitAt(asElement(top), at));
        }
    }
    auto child = [&](int i) -> dom::Node* {
        const auto& kids = box->childNodes();
        return i >= 0 && i < static_cast<int>(kids.size()) ? kids[static_cast<size_t>(i)] : nullptr;
    };
    int first = index;
    bool any = false;
    while (child(first - 1) && !isBlock(child(first - 1)) && !isTag(child(first - 1), {"BR"})) any = hasContent(child(--first)) || any;
    if (!any && !isTag(child(first - 1), {"BR"})) {
        dom::Element* empty = doc->createElement(separator);
        box->insertBefore(empty, child(index));
        keepOpen(doc, empty);
        ++index;
    }
    dom::Element* line = doc->createElement(separator);
    box->insertBefore(line, child(index));
    while (dom::Node* k = child(index + 1)) {
        if (isBlock(k)) break;
        remove(k);
        if (isTag(k, {"BR"})) break;
        line->appendChild(k);
    }
    dropShells(line);
    keepOpen(doc, line);
    return frontOf(line);
}

}  // namespace

Mark::Mark(Place at) {
    if (asText(at.node)) {
        leaf_ = at.node;
        offset_ = at.offset;
        how_ = Text;
        return;
    }
    const auto& kids = at.node->childNodes();
    leaf_ = at.node;
    if (kids.empty()) return;
    const bool end = at.offset >= static_cast<int>(kids.size());
    leaf_ = end ? kids.back() : kids[static_cast<size_t>(std::max(0, at.offset))];
    while (!leaf_->childNodes().empty()) leaf_ = end ? leaf_->childNodes().back() : leaf_->childNodes().front();
    how_ = end ? After : Before;
    if (dom::TextNode* t = asText(leaf_)) {
        how_ = Text;
        offset_ = end ? static_cast<int>(t->length()) : 0;
    }
}

Place Mark::place() const {
    switch (how_) {
        case Text: return {leaf_, offset_};
        case Before: return before(leaf_);
        case After: return after(leaf_);
        case Inside: break;
    }
    return {leaf_, 0};
}

Place newParagraph(dom::Document* doc, dom::Element* host, Place at, const std::string& separator) {
    dom::Element* block = blockOf(at.node, host);
    const bool loose = !block || isCell(block) || std::any_of(block->childNodes().begin(), block->childNodes().end(), [&](dom::Node* k) {
        return isBlock(k) && !(isTag(block, {"LI"}) && isList(k));
    });
    if (loose) return newLooseLine(doc, block ? block : host, at, separator);
    if (isTag(block, {"LI"}) && (!hasContent(block) || fillerOf(block))) return frontOf(leaveList(doc, host, block, separator));

    const bool ends = atEnd(block, at);
    dom::Element* tail = splitAt(block, at);
    if (ends) {
        // The line's own closing break goes; what is typed next is in no link, and under a heading is plain.
        if (dom::Node* br = fillerOf(tail)) remove(br);
        for (dom::Node* n = tail; !n->childNodes().empty() && !isList(n->childNodes().front());) {
            dom::Element* in = asElement(n->childNodes().front());
            if (in && isTag(in, {"A"})) unwrap(in);
            else n = n->childNodes().front();
        }
        if (isHeading(tail)) {
            dom::Element* plain = doc->createElement(separator);
            putBefore(plain, tail);
            remove(tail);
            tail = plain;
        }
    }
    dropShells(block);
    dropShells(tail);
    keepOpen(doc, block);
    // An item with nothing but a list under it still has a line of its own.
    if (isTag(tail, {"LI"}) && !tail->childNodes().empty() && isList(tail->childNodes().front()))
        tail->insertBefore(doc->createElement("BR"), tail->childNodes().front());
    keepOpen(doc, tail);
    return frontOf(tail);
}

bool deleteAcross(dom::Document* doc, dom::Element* host, Place& at, bool backward, const std::string& separator) {
    dom::Element* here = holderOf(at.node, host);
    // A line lying among blocks starts after the one before it.
    dom::Node* leaf = leafBeside(host, at, backward);
    // The break that keeps an empty line open is no neighbour.
    if (!backward && isTag(leaf, {"BR"}) && holderOf(leaf, host) == here && atEnd(here, at)) leaf = leafBeside(host, after(leaf), false);
    dom::Element* item = here != host ? itemOf(here, host) : nullptr;
    if (backward && item && atStart(item, at)) {
        dom::Node* before = leaf;
        const bool first = !before || !holds(item->parentNode(), before);
        if (first || !hasContent(item) || fillerOf(item)) {
            at = frontOf(leaveList(doc, host, item, separator));
            return true;
        }
    }
    if (!leaf) return false;
    if (here != host && !(backward ? atStart(here, at) : atEnd(here, at))) return false;
    dom::Element* there = holderOf(leaf, host);
    if (there == here) return false;
    if (isCell(here) || isCell(there)) return true;  // cells stay apart
    if (isTag(leaf, {"HR"})) {
        Mark mark(at);
        remove(leaf);
        at = mark.place();
        return true;
    }

    dom::Element* first = backward ? there : here;
    dom::Element* second = backward ? here : there;
    if (holds(first, second)) {
        // The second's line goes up into the text that lies before its block.
        dom::Node* top = second;
        while (top->parentNode() != first) top = top->parentNode();
        const auto& kids = first->childNodes();
        if (dom::Node* br = indexOf(top) > 0 ? kids[static_cast<size_t>(indexOf(top) - 1)] : nullptr; isTag(br, {"BR"})) remove(br);
        Mark mark(backward && hasContent(second) && !fillerOf(second) ? frontOf(second) : at);
        const Place end = before(top);
        if (dom::Node* br = fillerOf(second)) remove(br);
        for (dom::Node* k : std::vector<dom::Node*>(second->childNodes())) {
            if (isBlock(k)) break;
            second->removeChild(k);
            putBefore(k, top);
        }
        const bool moved = hasContent(first);
        if (!hasContent(second)) removeEmptied(second, host);
        at = moved && holds(host, mark.place().node) ? mark.place() : end;
        tidy(first, {&at});
        return true;
    }
    if (holds(second, first)) {
        // Text lying after a block goes into it, its own line only.
        const std::vector<dom::Element*> lines = linesOf(doc, host, backward ? at : before(leaf), backward ? at : before(leaf), separator);
        if (lines.empty()) return false;
        second = lines.front();
        Mark mark(at);
        at = join(doc, host, first, second);
        return true;
    }
    if (backward && (fillerOf(first) || !hasContent(first))) {
        removeEmptied(first, host);  // the caret's own line stays as it is
        return true;
    }
    at = join(doc, host, first, second);
    return true;
}

Place closeGap(dom::Document* doc, dom::Element* host, dom::Element* first, dom::Element* second, Place at) {
    if (first != second && holds(host, second) && !isCell(first) && !isCell(second)) {
        dom::Node* next = leafBeside(host, at, false);
        if (!holds(second, first) && !hasContent(second)) {
            for (dom::Node* n = second; n != host && !holds(n, first) && !hasContent(n);) {
                dom::Node* p = n->parentNode();
                remove(n);
                n = p;
            }
        } else if (next && holderOf(next, host) == second && atEnd(first, at)) {
            deleteAcross(doc, host, at, false, "div");
        }
    }
    dom::Element* block = blockOf(at.node, host);
    if (block && !hasContent(block)) {
        keepOpen(doc, block);
        return frontOf(block);
    }
    tidy(block ? block : host, {&at});
    return at;
}

std::string listOf(const Lines& lines, dom::Element* host) {
    std::string kind;
    for (dom::Element* line : lines) {
        dom::Element* item = itemOf(line, host);
        if (!item || !isList(item->parentNode())) return "";
        const std::string k = isTag(item->parentNode(), {"UL"}) ? "ul" : "ol";
        if (!kind.empty() && kind != k) return "";
        kind = k;
    }
    return kind;
}

void toggleList(dom::Document* doc, dom::Element* host, const Lines& lines, const std::string& kind,
                const std::string& separator) {
    if (listOf(lines, host) == kind) {
        for (dom::Element* line : lines) leaveList(doc, host, itemOf(line, host), separator);
        return;
    }
    dom::Element* last = nullptr;
    for (dom::Element* line : lines) {
        if (isCell(line)) continue;
        if (dom::Element* item = itemOf(line, host)) {
            dom::Element* list = asElement(item->parentNode());
            if (isList(list) && list != host && !isTag(list, {kind == "ul" ? "UL" : "OL"})) last = rename(doc, list, kind);
            continue;
        }
        dom::Element* item = rename(doc, line, "li");
        dom::Element* list = last && last->parentNode() == item->parentNode() && indexOf(last) + 1 == indexOf(item) ? last : nullptr;
        if (!list) {
            list = doc->createElement(kind);
            putBefore(list, item);
        }
        moveTo(item, list);
        last = list;
        joinLists(list);
        if (!list->parentNode()) last = asElement(item->parentNode());
    }
    if (last && last->parentNode()) joinLists(last);
}

void setBlock(dom::Document* doc, const Lines& lines, const std::string& tag) {
    for (dom::Element* line : lines) {
        if (!isTag(line, {"LI", "TD", "TH", "DD", "DT"})) {
            rename(doc, line, tag);
            continue;
        }
        dom::Element* in = doc->createElement(tag);
        for (dom::Node* k : std::vector<dom::Node*>(line->childNodes())) {
            if (isBlock(k)) break;
            moveTo(k, in);
        }
        line->insertBefore(in, line->childNodes().empty() ? nullptr : line->childNodes().front());
    }
}

void setAlign(const Lines& lines, const std::string& align) {
    for (dom::Element* line : lines) line->style().setProperty("text-align", align);
}

void indent(dom::Document* doc, const Lines& lines) {
    dom::Element* made = nullptr;
    for (dom::Element* line : lines) {
        if (isTag(line, {"LI"})) {
            dom::Element* list = asElement(line->parentNode());
            dom::Element* prev = nullptr;
            for (int i = indexOf(line) - 1; i >= 0 && !prev; --i) prev = asElement(list->childNodes()[static_cast<size_t>(i)]);
            if (!isTag(prev, {"LI"})) continue;
            dom::Node* tail = prev->childNodes().empty() ? nullptr : prev->childNodes().back();
            if (!isList(tail)) {
                tail = doc->createElement(isTag(list, {"UL"}) ? "ul" : "ol");
                prev->appendChild(tail);
            }
            moveTo(line, asElement(tail));
            continue;
        }
        if (!(made && made->parentNode() == line->parentNode() && indexOf(made) + 1 == indexOf(line))) {
            made = doc->createElement("blockquote");
            made->style().setCssText("margin: 0 0 0 40px; border: none; padding: 0");
            putBefore(made, line);
        }
        moveTo(line, made);
    }
}

void outdent(dom::Document* doc, dom::Element* host, const Lines& lines, const std::string& separator) {
    for (dom::Element* line : lines) {
        if (dom::Element* item = itemOf(line, host)) {
            leaveList(doc, host, item, separator);
            continue;
        }
        dom::Node* quote = line->parentNode();
        while (quote && quote != host && !isTag(quote, {"BLOCKQUOTE"})) quote = quote->parentNode();
        if (!quote || quote == host || line->parentNode() != quote) continue;
        dom::Element* rest = splitAt(asElement(quote), after(line));
        if (!hasContent(rest)) remove(rest);
        remove(line);
        putAfter(line, quote);
        if (!hasContent(quote)) remove(quote);
    }
}

}  // namespace bro::engine::edit
