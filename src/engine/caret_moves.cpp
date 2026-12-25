#include "engine/caret_moves.h"

#include "dom/element_geometry.h"
#include "layout/control_text.h"
#include "layout/selection_geometry.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace bro::engine::edit {

namespace {

std::string styleOf(const dom::Element* el, const char* name) {
    const auto it = el->computedStyle().find(name);
    return it == el->computedStyle().end() ? std::string() : it->second;
}

float number(const std::string& v, float otherwise) {
    char* end = nullptr;
    const float f = std::strtof(v.c_str(), &end);
    return end == v.c_str() ? otherwise : f;
}

bool isSpace(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }

/// White space that shows as one space, or as none.
bool collapses(const dom::Node* text) {
    const dom::Element* el = text->parentElement();
    const std::string v = el ? styleOf(el, "white-space") : "";
    return v.empty() || v == "normal" || v == "nowrap" || v == "pre-line";
}

/// The leaf beside the place, if it is in the same line of the document.
dom::Node* beside(dom::Element* root, Place at, bool back) {
    dom::Node* leaf = leafBeside(root, at, back);
    return leaf && holderOf(leaf, root) == holderOf(at.node, root) ? leaf : nullptr;
}

enum class Letter { Word, Space, Mark, End };

Letter letterAt(const std::string& s, size_t i) {
    const auto c = static_cast<unsigned char>(s[i]);
    if (isSpace(s[i])) return Letter::Space;
    if (c < 0x80) return std::isalnum(c) || c == '_' ? Letter::Word : Letter::Mark;
    const auto next = i + 1 < s.size() ? static_cast<unsigned char>(s[i + 1]) : 0;
    if (c == 0xC2) return next == 0xA0 ? Letter::Space : Letter::Mark;  // Latin-1's signs
    if (c == 0xE2 && next == 0x80) {                                    // dashes, quotes, dots
        const auto third = i + 2 < s.size() ? static_cast<unsigned char>(s[i + 2]) : 0;
        return third == 0x99 ? Letter::Word : third <= 0x8A ? Letter::Space : Letter::Mark;  // an apostrophe is in its word
    }
    if (c == 0xE3 && next == 0x80) return Letter::Mark;  // ideographic punctuation
    return Letter::Word;
}

/// What stands on one side of the place, in its line.
Letter letterBy(dom::Element* root, Place at, bool back) {
    for (;;) {
        dom::TextNode* t = asText(at.node);
        if (t && (back ? at.offset > 0 : at.offset < static_cast<int>(t->length()))) {
            const int i = back ? layout::utf8Prev(t->data(), at.offset) : at.offset;
            const std::string& s = t->data();
            // An apostrophe between letters is one of them.
            if (s[static_cast<size_t>(i)] == '\'' && i > 0 && i + 1 < static_cast<int>(s.size()) &&
                letterAt(s, static_cast<size_t>(layout::utf8Prev(s, i))) == Letter::Word &&
                letterAt(s, static_cast<size_t>(i + 1)) == Letter::Word)
                return Letter::Word;
            return letterAt(s, static_cast<size_t>(i));
        }
        dom::Node* leaf = beside(root, at, back);
        if (!leaf) return Letter::End;
        if (isTag(leaf, {"BR"})) return Letter::End;
        if (!asText(leaf)) return Letter::Mark;
        at = back ? backOf(leaf) : frontOf(leaf);
    }
}

/// The first place in a line when it is come to from before, its last from after.
Place edgeOf(dom::Node* leaf, bool back) {
    dom::TextNode* t = asText(leaf);
    if (!t) return back && !isTag(leaf, {"BR"}) ? after(leaf) : before(leaf);
    const std::string& s = t->data();
    int i = back ? static_cast<int>(s.size()) : 0;
    if (collapses(t)) {
        if (back) while (i > 0 && isSpace(s[static_cast<size_t>(i - 1)])) --i;
        else while (i < static_cast<int>(s.size()) && isSpace(s[static_cast<size_t>(i)])) ++i;
    }
    return {t, i};
}

Place byLetter(dom::Element* root, Place at, bool forward) {
    const bool back = !forward;
    for (;;) {
        if (dom::TextNode* t = asText(at.node); t && (back ? at.offset > 0 : at.offset < static_cast<int>(t->length()))) {
            const std::string& s = t->data();
            int i = back ? layout::utf8Prev(s, at.offset) : layout::utf8Next(s, at.offset);
            const auto space = [&](int k) { return isSpace(s[static_cast<size_t>(k)]); };
            if (collapses(t) && space(back ? i : at.offset)) {
                // The run of it is one space, or, at the end of the line, nothing.
                if (back) while (i > 0 && space(i - 1)) --i;
                else while (i < static_cast<int>(s.size()) && space(i)) ++i;
                const bool edge = back ? i == 0 : i == static_cast<int>(s.size());
                if (edge && letterBy(root, {t, i}, back) == Letter::End) {
                    at = {t, i};
                    continue;
                }
            }
            return {t, i};
        }
        dom::Node* leaf = leafBeside(root, at, back);
        if (!leaf) return {};
        if (holderOf(leaf, root) != holderOf(at.node, root)) return edgeOf(leaf, back);
        if (isTag(leaf, {"BR"})) {
            const Place over = back ? before(leaf) : after(leaf);
            if (forward) {
                // The last break of a line is its end; what follows is the next line.
                dom::Node* next = beside(root, over, false);
                if (!next) {
                    at = over;
                    continue;
                }
                return edgeOf(next, false);
            }
            dom::Node* prev = beside(root, over, true);
            return prev && !isTag(prev, {"BR"}) ? edgeOf(prev, true) : over;
        }
        if (!asText(leaf)) return back ? before(leaf) : after(leaf);
        at = back ? backOf(leaf) : frontOf(leaf);
    }
}

Place byWord(dom::Element* root, Place at, bool forward) {
    const Place start = at;
    auto step = [&] {
        const Place next = byLetter(root, at, forward);
        if (!next.node) return false;
        at = next;
        return true;
    };
    auto here = [&] { return letterBy(root, at, !forward); };
    // To the end of the next word on a Mac, to the start of the one after elsewhere; back, to the start of one.
#ifdef __APPLE__
    const bool wordFirst = false;
#else
    const bool wordFirst = forward;
#endif
    if (wordFirst && here() == Letter::Word)
        while (here() == Letter::Word && step()) {}
    bool crossed = false;
    while (here() != Letter::Word) {
        if (here() == Letter::End) {
            if (crossed || (wordFirst && (at.node != start.node || at.offset != start.offset))) return at;
            crossed = true;
        }
        if (!step()) return at;
    }
    if (!wordFirst)
        while (here() == Letter::Word && step()) {}
    return at;
}

float lineHeight(const dom::Element* el, float size) {
    const std::string v = styleOf(el, "line-height");
    const float n = number(v, 1.2f);
    return v.find("px") != std::string::npos ? n : n * size;
}

/// The lines with nothing on them, by the break that holds each open.
void emptyLines(dom::Element* root, dom::Node* n, std::vector<Place>& out) {
    for (dom::Node* k : n->childNodes()) {
        if (isTag(k, {"BR"})) {
            const Place at = before(k);
            dom::Node* prev = beside(root, at, true);
            if (!prev || isTag(prev, {"BR"})) out.push_back(at);
        } else {
            emptyLines(root, k, out);
        }
    }
}

}  // namespace

bool caretBox(dom::Document* doc, htmlayout::layout::TextMetrics& metrics, dom::Element* root, Place at, CaretBox& out) {
    if (!at.node) return false;
    if (!root) root = doc->body();
    at = inLine(at);
    dom::TextNode* t = asText(at.node);
    int offset = at.offset;
    if (!t || t->length() == 0) {
        // Beside a text of the same row, there.
        dom::Node* prev = beside(root, at, true);
        dom::Node* next = beside(root, at, false);
        if ((t = asText(prev))) offset = static_cast<int>(t->length());
        else if ((t = asText(next)) && !isTag(prev, {"BR"})) offset = 0;
        else if (t) offset = 0;
    }
    if (t && layout::getCaretRect(doc, t, offset, metrics, out.x, out.y, out.height)) {
        out.in = t->parentElement();
        out.ofElement = false;
        return true;
    }

    dom::Element* line = holderOf(at.node, root);
    if (!line) return false;
    const dom::AbsoluteFrame frame = dom::computeAbsoluteFrame(line);
    const float size = number(styleOf(line, "font-size"), 16.0f), row = lineHeight(line, size);
    const float width = line->layoutBox().contentRect.width;
    const std::string align = styleOf(line, "text-align");
    out.in = line;
    out.ofElement = true;
    out.x = frame.ox + (align == "center" ? width / 2 : align == "right" || align == "end" ? width - 1 : 0.0f);
    out.height = std::min(row, size * 1.2f);
    out.y = frame.oy + (row - out.height) / 2;
    // Under the rows before it: a break ends each.
    int breaks = 0;
    for (dom::Node* leaf = beside(root, at, true); leaf; leaf = beside(root, before(leaf), true)) {
        if (isTag(leaf, {"BR"})) {
            ++breaks;
        } else if (dom::TextNode* text = asText(leaf)) {
            float x = 0, y = 0, h = 0;
            if (!layout::getCaretRect(doc, text, static_cast<int>(text->length()), metrics, x, y, h)) continue;
            out.y = y;
            break;
        }
    }
    out.y += static_cast<float>(breaks) * row;
    return true;
}

Place placeAt(dom::Document* doc, htmlayout::layout::TextMetrics& metrics, dom::Element* root, float x, float y) {
    const layout::TextHit hit = layout::hitTestText(doc, x, y, metrics, root);
    Place best{hit.textNode, hit.srcOffset};
    if (!root) return best;
    CaretBox box;
    auto distance = [&](Place at) {
        if (!at.node || !caretBox(doc, metrics, root, at, box)) return 1e9f;
        return std::max({0.0f, box.y - y, y - box.y - box.height});
    };
    std::vector<Place> empty;
    emptyLines(root, root, empty);
    if (empty.empty()) return best;
    layout::toLayoutPoint(doc, root, x, y);
    float least = distance(best);
    for (const Place& at : empty)
        if (const float d = distance(at); d < least) {
            least = d;
            best = at;
        }
    return best;
}

Place moved(dom::Document* doc, htmlayout::layout::TextMetrics& metrics, dom::Element* root, Place at, Step step, bool forward,
            std::optional<float>& x) {
    if (!root) root = doc->body();
    if (!at.node || !root) return at;
    at = inLine(at);
    Place to;
    switch (step) {
        case Step::Character: to = byLetter(root, at, forward); break;
        case Step::Word: to = byWord(root, at, forward); break;
        case Step::Document: {
            dom::Node* leaf = leafBeside(root, {root, forward ? static_cast<int>(root->childNodes().size()) : 0}, forward);
            if (leaf) to = edgeOf(leaf, forward);
            break;
        }
        case Step::Paragraph: {
            auto edge = [&](Place p) {
                const Stretch line = lineAround(root, p);
                return forward ? line.to : line.from;
            };
            to = edge(at);
            // At this one's already: the next one's.
            if (to.node == at.node && to.offset == at.offset)
                if (const Place over = byLetter(root, at, forward); over.node) to = edge(over);
            break;
        }
        case Step::LineEnd: {
            // As long as the letters are on the same row.
            CaretBox from, box;
            if (!caretBox(doc, metrics, root, at, from)) return at;
            to = at;
            dom::Element* line = holderOf(at.node, root);
            for (;;) {
                const Place next = byLetter(root, to, forward);
                if (!next.node || holderOf(next.node, root) != line || !caretBox(doc, metrics, root, next, box)) break;
                if (std::abs(box.y + box.height / 2 - from.y - from.height / 2) > from.height / 2) break;
                to = next;
            }
            break;
        }
        case Step::Line: {
            CaretBox from, box;
            if (!caretBox(doc, metrics, root, at, from)) return at;
            if (!x) x = from.x;
            const float by = std::max(4.0f, from.height / 2);
            for (int i = 1; i <= 200; ++i) {
                const float y = forward ? from.y + from.height + by * static_cast<float>(i - 1) + 1 : from.y - by * static_cast<float>(i - 1) - 1;
                const Place near = placeAt(doc, metrics, root, *x, y);
                if (!near.node || !caretBox(doc, metrics, root, near, box)) continue;
                const float moved = box.y + box.height / 2 - from.y - from.height / 2;
                if (forward ? moved > from.height * 0.4f : moved < -from.height * 0.4f) return near;
                if (forward ? y > from.y + 4000 : y < -4000) break;
            }
            // No line there: the end of this one.
            return moved(doc, metrics, root, at, Step::Document, forward, x);
        }
    }
    return to.node ? to : at;
}

Stretch wordAround(dom::Element* root, Place at) {
    Letter kind = letterBy(root, at, false);
    if (kind != Letter::Word && letterBy(root, at, true) == Letter::Word) kind = Letter::Word;
    else if (kind == Letter::End) kind = letterBy(root, at, true);
    Stretch s{at, at};
    if (kind == Letter::End) return s;
    auto widen = [&](Place& p, bool forward) {
        while (letterBy(root, p, !forward) == kind) {
            const Place next = byLetter(root, p, forward);
            if (!next.node) break;
            p = next;
        }
    };
    widen(s.from, false);
    widen(s.to, true);
    // Each end in the text the word is in.
    if (asText(s.from.node) && s.from.offset == static_cast<int>(asText(s.from.node)->length()))
        if (dom::Node* next = beside(root, s.from, false); asText(next) && s.from.node != s.to.node) s.from = {next, 0};
    return s;
}

Stretch lineAround(dom::Element* root, Place at) {
    Stretch s{at, at};
    for (dom::Node* leaf = beside(root, at, true); leaf && !isTag(leaf, {"BR"}); leaf = beside(root, before(leaf), true))
        s.from = edgeOf(leaf, false);
    for (dom::Node* leaf = beside(root, at, false); leaf && !isTag(leaf, {"BR"}); leaf = beside(root, after(leaf), false))
        s.to = edgeOf(leaf, true);
    if (asText(at.node)) {
        if (s.from.node == at.node) s.from = edgeOf(at.node, false);
        if (s.to.node == at.node) s.to = edgeOf(at.node, true);
    }
    return s;
}

}  // namespace bro::engine::edit
