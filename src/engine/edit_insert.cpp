#include "engine/edit_insert.h"

#include "engine/edit_blocks.h"

#include <algorithm>
#include <vector>

namespace bro::engine::edit {

namespace {

using Nodes = std::vector<dom::Node*>;

dom::Node* childAt(dom::Node* parent, int i) {
    const auto& kids = parent->childNodes();
    return i >= 0 && i < static_cast<int>(kids.size()) ? kids[static_cast<size_t>(i)] : nullptr;
}

dom::Node* nextOf(dom::Node* n) { return childAt(n->parentNode(), indexOf(n) + 1); }
dom::Node* previousOf(dom::Node* n) { return childAt(n->parentNode(), indexOf(n) - 1); }

void remove(dom::Node* n) { n->parentNode()->removeChild(n); }

bool isCell(const dom::Node* n) { return isTag(n, {"TD", "TH", "CAPTION"}); }

bool hasBlockIn(const dom::Node* n) {
    const auto& kids = n->childNodes();
    return std::any_of(kids.begin(), kids.end(), [](const dom::Node* k) { return isBlock(k) || hasBlockIn(k); });
}

/// A paragraph, heading or item: its text can go on another line. The lists under an item go along.
bool isLine(const dom::Node* n) {
    if (!isTag(n, {"P", "DIV", "H1", "H2", "H3", "H4", "H5", "H6", "LI"})) return false;
    const auto& kids = n->childNodes();
    return std::none_of(kids.begin(), kids.end(), [&](dom::Node* k) { return isBlock(k) && !(isTag(n, {"LI"}) && isList(k)); });
}

bool isBlank(dom::Node* n) {
    dom::TextNode* t = asText(n);
    return t && t->data().find_first_not_of(" \t\r\n") == std::string::npos;
}

/// Elements that only stand round paragraphs go, and text among blocks gets one of its own.
void arrange(dom::Document* doc, dom::Node* fragment, const std::string& separator) {
    for (int i = 0; dom::Node* n = childAt(fragment, i);) {
        const auto& kids = n->childNodes();
        const bool group = isTag(n, {"DIV", "SECTION", "ARTICLE", "ASIDE", "MAIN", "NAV", "HEADER", "FOOTER"}) &&
                           std::any_of(kids.begin(), kids.end(), [](dom::Node* k) { return isBlock(k) || hasBlockIn(k); });
        if (group || (asElement(n) && !isBlock(n) && hasBlockIn(n))) unwrap(asElement(n));
        else if (isBlank(n) && ((i > 0 && isBlock(childAt(fragment, i - 1))) || isBlock(childAt(fragment, i + 1)))) fragment->removeChild(n);
        else ++i;
    }
    if (!hasBlockIn(fragment)) return;
    dom::Element* line = nullptr;
    for (dom::Node* n : Nodes(fragment->childNodes())) {
        if (isBlock(n)) {
            line = nullptr;
            continue;
        }
        if (!line) {
            line = doc->createElement(separator);
            fragment->insertBefore(line, n);
        }
        fragment->removeChild(n);
        line->appendChild(n);
    }
}

/// The lines as items of a list.
void makeItems(dom::Document* doc, dom::Node* fragment) {
    for (dom::Node* n : Nodes(fragment->childNodes())) {
        if (isTag(n, {"LI"})) continue;
        if (isList(n)) {
            for (dom::Node* k : Nodes(n->childNodes())) {
                n->removeChild(k);
                if (isTag(k, {"LI"})) fragment->insertBefore(k, n);
            }
            fragment->removeChild(n);
        } else if (isTag(n, {"P", "DIV"}) && isLine(n)) {
            rename(doc, asElement(n), "li");
        } else {
            dom::Element* item = doc->createElement("li");
            fragment->insertBefore(item, n);
            fragment->removeChild(n);
            item->appendChild(n);
        }
    }
}

/// Where a caret can be put after `n`, there being no line below.
bool typable(const dom::Node* n) { return isBlock(n) && !isTag(n, {"HR"}); }

}  // namespace

Place insertNodes(dom::Document* doc, dom::Element* host, Place at, dom::Node* fragment, const std::string& separator) {
    const Nodes nodes = fragment->childNodes();
    if (nodes.empty()) return at;
    const bool blocks = std::any_of(nodes.begin(), nodes.end(), [](dom::Node* n) { return isBlock(n); });
    dom::Element* line = holderOf(at.node, host);
    dom::Element* rest = nullptr;
    dom::Node* filler = fillerAt(host, at);
    if (blocks) {
        // Between what stands before the caret and what stands after it.
        rest = blockOf(newParagraph(doc, host, at, separator).node, host);
    } else if (dom::TextNode* t = asText(at.node)) {
        if (at.offset > 0 && at.offset < static_cast<int>(t->length())) {
            dom::TextNode* tail = doc->createTextNode(t->data().substr(static_cast<size_t>(at.offset)));
            t->deleteData(static_cast<size_t>(at.offset), t->length() - static_cast<size_t>(at.offset));
            at = after(t);
            at.node->insertBefore(tail, childAt(at.node, at.offset));
        } else {
            at = at.offset > 0 ? after(t) : before(t);
        }
    }
    for (dom::Node* n : nodes) {
        fragment->removeChild(n);
        if (rest) rest->parentNode()->insertBefore(n, rest);
        else at.node->insertBefore(n, childAt(at.node, at.offset++));
    }
    Place caret;
    if (rest) {
        // An empty line the insertion took the place of goes; under a rule or a picture one stays to type in.
        if (line != host && fillerOf(line)) remove(line);
        if (typable(nodes.back()) && fillerOf(rest)) {
            remove(rest);
            caret = backOf(nodes.back());
        } else {
            caret = frontOf(rest);
        }
    } else {
        if (filler) remove(filler);
        caret = asText(nodes.back()) ? backOf(nodes.back()) : after(nodes.back());
    }
    tidy(host, {&caret});
    return caret;
}

Place pasteNodes(dom::Document* doc, dom::Element* host, Place at, dom::Node* fragment, const std::string& separator) {
    arrange(doc, fragment, separator);
    dom::Element* line = holderOf(at.node, host);
    const bool item = isTag(line, {"LI"}) && line != host;
    if (!hasBlockIn(fragment)) return insertNodes(doc, host, at, fragment, separator);
    if (item) makeItems(doc, fragment);
    const Nodes nodes = fragment->childNodes();
    if (nodes.empty()) return at;
    dom::Node *first = nodes.front(), *last = nodes.back();

    if (line != host && !isCell(line) && fillerOf(line)) {
        // An empty line: they take its place.
        for (dom::Node* n : nodes) {
            fragment->removeChild(n);
            line->parentNode()->insertBefore(n, line);
        }
        Place caret;
        if (typable(last)) {
            remove(line);
            caret = backOf(last);
        } else {
            caret = frontOf(line);
        }
        tidy(host, {&caret});
        return caret;
    }

    dom::Element* rest = blockOf(newParagraph(doc, host, at, separator).node, host);
    dom::Node* prev = previousOf(rest);
    for (dom::Node* n : nodes) {
        fragment->removeChild(n);
        rest->parentNode()->insertBefore(n, rest);
    }
    bool loose = false;  // the last line went on one that is in no block of its own
    if (isBlock(prev) && fillerOf(asElement(prev))) {
        remove(prev);
    } else if (prev && isLine(first)) {
        if (isLine(prev)) {
            join(doc, host, asElement(prev), asElement(first));
            if (first == last) last = prev;
        } else if (!isBlock(prev) && !isTag(prev, {"BR"})) {
            dom::Node* end = childAt(first, static_cast<int>(first->childNodes().size()) - 1);
            unwrap(asElement(first));
            if (first == last && end) {
                last = end;
                loose = true;
            }
        }
    }

    Place caret;
    const bool nothing = fillerOf(rest) || !hasContent(rest);
    if (loose) {
        caret = asText(last) ? backOf(last) : after(last);
        dom::Node* next = nextOf(rest);
        if (nothing) {
            remove(rest);
        } else {
            unwrap(rest);
        }
        // What came after the line stays below it.
        if (next && !isBlock(next) && hasContent(next)) next->parentNode()->insertBefore(doc->createElement("BR"), next);
    } else if (nothing && typable(last)) {
        remove(rest);
        caret = backOf(last);
    } else if (!nothing && isLine(last) && isLine(rest) && isTag(last, {"LI"}) == isTag(rest, {"LI"})) {
        caret = join(doc, host, asElement(last), rest);
    } else {
        caret = nothing || !typable(last) ? frontOf(rest) : backOf(last);
    }
    tidy(host, {&caret});
    return caret;
}

}  // namespace bro::engine::edit
