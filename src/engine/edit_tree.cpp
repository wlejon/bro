#include "engine/edit_tree.h"

#include <algorithm>
#include <cstring>

namespace bro::engine::edit {

dom::Element* asElement(dom::Node* n) {
    return n && n->nodeType() == dom::NodeType::Element ? static_cast<dom::Element*>(n) : nullptr;
}

dom::TextNode* asText(dom::Node* n) {
    return n && n->nodeType() == dom::NodeType::Text ? static_cast<dom::TextNode*>(n) : nullptr;
}

bool isTag(const dom::Node* n, std::initializer_list<const char*> tags) {
    if (!n || n->nodeType() != dom::NodeType::Element) return false;
    const std::string& tag = static_cast<const dom::Element*>(n)->tagName();
    return std::any_of(tags.begin(), tags.end(), [&](const char* t) { return tag == t; });
}

bool isList(const dom::Node* n) { return isTag(n, {"UL", "OL"}); }

bool isFrame(const dom::Node* n) {
    return isTag(n, {"UL", "OL", "DL", "TABLE", "TBODY", "THEAD", "TFOOT", "TR"});
}

bool isBlock(const dom::Node* n) {
    return isFrame(n) || isTag(n, {"P", "DIV", "H1", "H2", "H3", "H4", "H5", "H6", "LI", "BLOCKQUOTE", "PRE", "TD", "TH",
                                   "CAPTION", "DT", "DD", "HR", "ARTICLE", "SECTION", "ASIDE", "MAIN", "NAV", "HEADER",
                                   "FOOTER", "ADDRESS", "FIGURE", "FIGCAPTION", "DETAILS", "SUMMARY", "FORM", "FIELDSET"});
}

int indexOf(const dom::Node* n) {
    const dom::Node* p = n ? n->parentNode() : nullptr;
    if (!p) return -1;
    const auto& kids = p->childNodes();
    const auto it = std::find(kids.begin(), kids.end(), n);
    return it == kids.end() ? -1 : static_cast<int>(it - kids.begin());
}

Place before(dom::Node* n) { return {n->parentNode(), indexOf(n)}; }
Place after(dom::Node* n) { return {n->parentNode(), indexOf(n) + 1}; }

dom::Element* blockOf(dom::Node* n, dom::Element* host) {
    for (; n && n != host; n = n->parentNode())
        if (isBlock(n)) return asElement(n);
    return nullptr;
}

dom::Element* holderOf(dom::Node* n, dom::Element* host) {
    dom::Element* b = blockOf(n, host);
    return b ? b : host;
}

namespace {

bool holdsBlock(const dom::Node* n) {
    const auto& kids = n->childNodes();
    return std::any_of(kids.begin(), kids.end(), [](const dom::Node* k) { return isBlock(k); });
}

}  // namespace

bool hasContent(const dom::Node* n) {
    if (!n) return false;
    if (n->nodeType() == dom::NodeType::Text) {
        // The white space a page is written with between its blocks is no line of anyone's.
        const std::string& s = static_cast<const dom::TextNode*>(n)->data();
        if (s.find_first_not_of(" \t\r\n") != std::string::npos) return true;
        return !s.empty() && !(n->parentNode() && (isFrame(n->parentNode()) || holdsBlock(n->parentNode())));
    }
    if (n->nodeType() != dom::NodeType::Element) return false;
    if (isTag(n, {"BR", "IMG", "HR", "INPUT", "BUTTON", "SELECT", "TEXTAREA", "VIDEO", "AUDIO", "CANVAS", "IFRAME", "SVG", "svg"}))
        return true;
    const auto& kids = n->childNodes();
    return std::any_of(kids.begin(), kids.end(), [](const dom::Node* k) { return hasContent(k); });
}

bool atStart(dom::Element* holder, Place at) {
    for (dom::Node* n = at.node; n; n = n->parentNode()) {
        if (n == at.node && n->nodeType() == dom::NodeType::Text) {
            if (at.offset > 0) return false;
        } else if (n == at.node) {
            for (int i = 0; i < at.offset && i < static_cast<int>(n->childNodes().size()); ++i)
                if (hasContent(n->childNodes()[i])) return false;
        }
        if (n == holder) return true;
        const auto& sibs = n->parentNode() ? n->parentNode()->childNodes() : n->childNodes();
        for (const dom::Node* s : sibs) {
            if (s == n) break;
            if (hasContent(s)) return false;
        }
    }
    return true;
}

bool atEnd(dom::Element* holder, Place at) {
    // One break at the very end is the line's own end, not a line after it.
    bool brk = false;
    auto stops = [&](const dom::Node* s) {
        if (!hasContent(s)) return false;
        if (isTag(s, {"BR"}) && !brk) {
            brk = true;
            return false;
        }
        return true;
    };
    for (dom::Node* n = at.node; n; n = n->parentNode()) {
        const auto& kids = n->childNodes();
        if (dom::TextNode* t = n == at.node ? asText(n) : nullptr) {
            if (at.offset < static_cast<int>(t->length())) return false;
        } else if (n == at.node) {
            for (size_t i = static_cast<size_t>(std::max(0, at.offset)); i < kids.size() && !isList(kids[i]); ++i)
                if (stops(kids[i])) return false;
        }
        if (n == holder) return true;
        if (!n->parentNode()) return true;
        const auto& sibs = n->parentNode()->childNodes();
        for (size_t i = static_cast<size_t>(indexOf(n) + 1); i < sibs.size() && !isList(sibs[i]); ++i)
            if (stops(sibs[i])) return false;
    }
    return true;
}

void keepOpen(dom::Document* doc, dom::Element* block) {
    if (!block || isFrame(block) || isTag(block, {"HR"}) || hasContent(block)) return;
    // In the innermost of what is left, so that what is typed there looks as it did.
    dom::Element* in = block;
    while (!in->childNodes().empty()) {
        dom::Element* next = asElement(in->childNodes().front());
        if (!next) break;
        in = next;
    }
    in->insertBefore(doc->createElement("BR"), in->childNodes().empty() ? nullptr : in->childNodes().front());
}

dom::Node* fillerOf(dom::Element* block) {
    dom::Node* only = nullptr;
    auto walk = [&](auto& self, dom::Node* n) -> bool {
        for (dom::Node* k : n->childNodes()) {
            if (isTag(k, {"BR"}) && !only) only = k;
            else if (k->childNodes().empty() ? hasContent(k) : !self(self, k)) return false;
        }
        return true;
    };
    return block && walk(walk, block) ? only : nullptr;
}

dom::Node* leafBeside(dom::Element* host, Place at, bool backward) {
    auto inner = [&](auto& self, dom::Node* n) -> dom::Node* {
        if (!hasContent(n)) return nullptr;
        const auto& kids = n->childNodes();
        if (kids.empty()) return n;
        for (size_t i = 0; i < kids.size(); ++i)
            if (dom::Node* k = self(self, kids[backward ? kids.size() - 1 - i : i])) return k;
        return n;
    };
    dom::Node* n = at.node;
    int i = asText(n) ? 0 : at.offset;
    if (asText(n)) {
        i = indexOf(n) + (backward ? 0 : 1);
        n = n->parentNode();
    }
    while (n) {
        const auto& kids = n->childNodes();
        for (int k = backward ? i - 1 : i; k >= 0 && k < static_cast<int>(kids.size()); k += backward ? -1 : 1)
            if (dom::Node* leaf = inner(inner, kids[static_cast<size_t>(k)])) return leaf;
        if (n == host) break;
        i = indexOf(n) + (backward ? 0 : 1);
        n = n->parentNode();
    }
    return nullptr;
}

dom::Node* fillerAt(dom::Element* host, Place at) {
    dom::Element* line = holderOf(at.node, host);
    auto mine = [&](dom::Node* n) { return n && holderOf(n, host) == line ? n : nullptr; };
    if (dom::TextNode* t = asText(at.node); t && t->length() > 0 && (at.offset > 0 || at.offset < static_cast<int>(t->length()))) return nullptr;
    dom::Node* next = mine(leafBeside(host, at, false));
    if (!isTag(next, {"BR"}) || mine(leafBeside(host, after(next), false))) return nullptr;
    dom::Node* prev = mine(leafBeside(host, at, true));
    return !prev || isTag(prev, {"BR"}) ? next : nullptr;
}

Place frontOf(dom::Node* n) {
    while (n) {
        if (asText(n)) return {n, 0};
        if (n->childNodes().empty()) break;
        dom::Node* k = n->childNodes().front();
        if (!asText(k) && k->childNodes().empty()) return {n, 0};
        n = k;
    }
    return {n, 0};
}

Place inLine(Place at) {
    if (dom::TextNode* t = asText(at.node); t && t->length() > 0 && !hasContent(t) && t->parentNode()) at = before(t);
    while (at.node && !asText(at.node) && (isFrame(at.node) || holdsBlock(at.node))) {
        const auto& kids = at.node->childNodes();
        auto beside = [&](int i, int by) -> dom::Node* {
            for (; i >= 0 && i < static_cast<int>(kids.size()); i += by)
                if (dom::Node* k = kids[static_cast<size_t>(i)]; !asText(k) || hasContent(k)) return k;
            return nullptr;
        };
        dom::Node* next = beside(at.offset, 1);
        dom::Node* prev = beside(at.offset - 1, -1);
        auto line = [](dom::Node* k) { return k && (isBlock(k) || isFrame(k)) && !k->childNodes().empty(); };
        // Beside words that are in no block of their own, it is in their line.
        if ((prev && !isBlock(prev) && !isFrame(prev)) || (next && !isBlock(next) && !isFrame(next))) break;
        const bool forward = line(next);
        dom::Node* into = forward ? next : prev;
        if (!line(into)) break;
        if (!isFrame(into) && !holdsBlock(into)) return forward ? frontOf(into) : backOf(into);
        at = {into, forward ? 0 : static_cast<int>(into->childNodes().size())};
    }
    return at;
}

Place backOf(dom::Node* n) {
    while (n) {
        if (dom::TextNode* t = asText(n)) return {n, static_cast<int>(t->length())};
        if (n->childNodes().empty()) break;
        dom::Node* k = n->childNodes().back();
        const int count = static_cast<int>(n->childNodes().size());
        if (isTag(k, {"BR"})) return {n, count - 1};
        if (!asText(k) && k->childNodes().empty()) return {n, count};
        n = k;
    }
    return {n, 0};
}

void moveChildren(dom::Node* from, dom::Element* to) {
    const std::vector<dom::Node*> kids = from->childNodes();
    for (dom::Node* k : kids) {
        from->removeChild(k);
        to->appendChild(k);
    }
}

void unwrap(dom::Element* el) {
    dom::Node* p = el->parentNode();
    if (!p) return;
    const std::vector<dom::Node*> kids = el->childNodes();
    for (dom::Node* k : kids) {
        el->removeChild(k);
        p->insertBefore(k, el);
    }
    p->removeChild(el);
}

dom::Element* rename(dom::Document* doc, dom::Element* el, const std::string& tag) {
    dom::Element* to = doc->createElement(tag);
    for (const auto& [name, value] : el->attributes()) to->setAttribute(name, value);
    if (!el->style().empty()) to->style().setCssText(el->style().cssText());
    moveChildren(el, to);
    dom::Node* p = el->parentNode();
    p->insertBefore(to, el);
    p->removeChild(el);
    return to;
}

namespace {

dom::Element* shellOf(dom::Element* el) {
    dom::Element* to = el->document()->createElement(el->tagName());
    for (const auto& [name, value] : el->attributes())
        if (name != "id") to->setAttribute(name, value);
    if (!el->style().empty()) to->style().setCssText(el->style().cssText());
    return to;
}

void putAfter(dom::Node* n, dom::Node* ref) {
    dom::Node* p = ref->parentNode();
    const size_t i = static_cast<size_t>(indexOf(ref) + 1);
    p->insertBefore(n, i < p->childNodes().size() ? p->childNodes()[i] : nullptr);
}

}  // namespace

dom::Element* splitAt(dom::Element* top, Place at) {
    dom::Node* node = at.node;
    int offset = at.offset;
    if (dom::TextNode* t = asText(node)) {
        const int len = static_cast<int>(t->length());
        const Place p = offset <= 0 ? before(t) : offset >= len ? after(t) : Place{};
        if (p.node) {
            node = p.node;
            offset = p.offset;
        } else {
            dom::TextNode* tail = t->document()->createTextNode(t->data().substr(static_cast<size_t>(offset)));
            t->deleteData(static_cast<size_t>(offset), static_cast<size_t>(len - offset));
            putAfter(tail, t);
            node = t->parentNode();
            offset = indexOf(tail);
        }
    }
    for (;;) {
        dom::Element* el = asElement(node);
        dom::Element* tail = shellOf(el);
        const std::vector<dom::Node*> kids = el->childNodes();
        for (size_t i = static_cast<size_t>(offset); i < kids.size(); ++i) {
            el->removeChild(kids[i]);
            tail->appendChild(kids[i]);
        }
        putAfter(tail, el);
        if (el == top) return tail;
        offset = indexOf(tail);
        node = el->parentNode();
    }
}

void tidy(dom::Node* root, std::vector<Place*> marks) {
    if (!root) return;
    for (size_t i = 0; i < root->childNodes().size();) {
        dom::Node* n = root->childNodes()[i];
        dom::TextNode* t = asText(n);
        if (!t) {
            tidy(n, marks);
            ++i;
            continue;
        }
        dom::TextNode* left = i > 0 ? asText(root->childNodes()[i - 1]) : nullptr;
        if (!left && t->length() > 0) {
            ++i;
            continue;
        }
        // Into the text before it, or away.
        const int at = left ? static_cast<int>(left->length()) : 0, index = static_cast<int>(i);
        for (Place* m : marks) {
            if (m->node == t) *m = left ? Place{left, at + m->offset} : Place{root, index};
            else if (m->node == root && m->offset > index) --m->offset;
            else if (m->node == root && m->offset == index && left) *m = {left, at};
        }
        if (left && t->length() > 0) left->appendData(t->data());
        root->removeChild(t);
    }
}

Place join(dom::Document* doc, dom::Element* host, dom::Element* first, dom::Element* second) {
    // The break that kept the first open, or ended its last line, goes.
    if (Place end = backOf(first); end.node && end.offset < static_cast<int>(end.node->childNodes().size()))
        if (dom::Node* br = end.node->childNodes()[static_cast<size_t>(end.offset)]; isTag(br, {"BR"}))
            end.node->removeChild(br);
    if (dom::Node* br = fillerOf(second); br && hasContent(first)) br->parentNode()->removeChild(br);
    Place at = hasContent(first) ? backOf(first) : Place{first, static_cast<int>(first->childNodes().size())};
    // Of the second, its line only: a list under an item stays with it by moving along.
    const std::vector<dom::Node*> kids = second->childNodes();
    for (dom::Node* k : kids) {
        if (isBlock(k) && !isList(k)) break;
        second->removeChild(k);
        first->appendChild(k);
    }
    dom::Node* gone = second;
    while (gone && gone != host && gone != first && !hasContent(gone)) {
        dom::Node* p = gone->parentNode();
        const int i = indexOf(gone);
        if (at.node == p && at.offset > i) --at.offset;
        p->removeChild(gone);
        gone = p;
    }
    tidy(first, {&at});
    if (!hasContent(first)) {
        keepOpen(doc, first);
        at = frontOf(first);
    }
    return at;
}

namespace {

/// -1, 0 or 1: how the place lies to `n` (0: inside it, or at its edge).
int placeAgainst(Place at, dom::Node* n) {
    std::vector<int> a, b;
    a.push_back(at.offset);
    for (dom::Node* x = at.node; x->parentNode(); x = x->parentNode()) a.push_back(indexOf(x));
    for (dom::Node* x = n; x->parentNode(); x = x->parentNode()) b.push_back(indexOf(x));
    std::reverse(a.begin(), a.end());
    std::reverse(b.begin(), b.end());
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
        const bool last = i + 1 == a.size();  // an offset lies between children
        if (last) return a[i] <= b[i] ? -1 : 1;
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

}  // namespace

std::vector<dom::Element*> linesOf(dom::Document* doc, dom::Element* host, Place from, Place to,
                                   const std::string& separator) {
    std::vector<dom::Element*> out;
    auto touched = [&](dom::Node* n) { return placeAgainst(from, n) <= 0 && placeAgainst(to, n) >= 0; };
    auto walk = [&](auto& self, dom::Element* box) -> void {
        const std::vector<dom::Node*> kids = box->childNodes();
        for (size_t i = 0; i < kids.size(); ++i) {
            if (isBlock(kids[i])) {
                dom::Element* b = asElement(kids[i]);
                if (!touched(b)) continue;
                // An item with a list under it is a line, its own, and the list has more.
                if (isTag(b, {"LI"}) || !(isFrame(b) || holdsBlock(b))) {
                    bool own = !holdsBlock(b);
                    for (dom::Node* k : b->childNodes())
                        if (!isBlock(k) && hasContent(k) && touched(k)) own = true;
                    if (own && !isTag(b, {"HR"})) out.push_back(b);
                    if (holdsBlock(b))
                        for (dom::Node* k : std::vector<dom::Node*>(b->childNodes()))
                            if (isBlock(k) && touched(k)) self(self, asElement(k));
                } else {
                    self(self, b);
                }
                continue;
            }
            // A line lying among blocks.
            size_t end = i;
            bool any = false, content = false;
            while (end < kids.size() && !isBlock(kids[end])) {
                any = any || touched(kids[end]);
                content = content || hasContent(kids[end]);
                const bool br = isTag(kids[end], {"BR"});
                ++end;
                if (br) break;
            }
            if (!doc) any = false;
            if (any && content && !isFrame(box)) {
                dom::Element* line = doc->createElement(separator);
                box->insertBefore(line, kids[i]);
                for (size_t k = i; k < end; ++k) {
                    box->removeChild(kids[k]);
                    if (!(k > i && isTag(kids[k], {"BR"}))) line->appendChild(kids[k]);
                }
                out.push_back(line);
            }
            i = end - 1;
        }
    };
    walk(walk, host);
    return out;
}

std::vector<dom::Node*> leavesOf(dom::Element* host, Place& from, Place& to, bool cutting) {
    auto cut = [](dom::TextNode* t, int at) {
        dom::TextNode* tail = t->document()->createTextNode(t->data().substr(static_cast<size_t>(at)));
        t->deleteData(static_cast<size_t>(at), t->length() - static_cast<size_t>(at));
        putAfter(tail, t);
        return tail;
    };
    if (dom::TextNode* t = cutting ? asText(to.node) : nullptr; t && to.offset > 0 && to.offset < static_cast<int>(t->length())) cut(t, to.offset);
    if (dom::TextNode* t = cutting ? asText(from.node) : nullptr; t && from.offset > 0 && from.offset < static_cast<int>(t->length())) {
        dom::TextNode* tail = cut(t, from.offset);
        if (to.node == t) to = {tail, to.offset - from.offset};
        else if (to.node == t->parentNode() && to.offset > indexOf(t)) ++to.offset;
        from = {tail, 0};
    }
    std::vector<dom::Node*> out;
    auto walk = [&](auto& self, dom::Node* n) -> void {
        if (dom::TextNode* t = asText(n)) {
            if (t->length() == 0) return;
            const bool in = (t == from.node ? from.offset < static_cast<int>(t->length()) : placeAgainst(from, t) < 0) &&
                            (t == to.node ? to.offset > 0 : placeAgainst(to, t) > 0);
            if (in && hasContent(t)) out.push_back(t);
            return;
        }
        if (n->childNodes().empty()) {
            if (hasContent(n) && !isBlock(n) && placeAgainst(from, n) < 0 && placeAgainst(to, n) > 0) out.push_back(n);
            return;
        }
        for (dom::Node* k : std::vector<dom::Node*>(n->childNodes())) self(self, k);
    };
    walk(walk, host);
    return out;
}

}  // namespace bro::engine::edit
