#include "dom/range.h"
#include "dom/custom_registry.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/text_node.h"
#include "dom/comment_node.h"
#include "dom/document_fragment.h"
#include "dom/insertion.h"
#include "dom/text_offsets.h"
#include "dom/xml_nodes.h"
#include "layout/math/math_chars.h"
#include <algorithm>

namespace bro::dom {

// ---------------------------------------------------------------------------
// Lifecycle + basic state
// ---------------------------------------------------------------------------

Range::Range() = default;

Range::~Range() {
    if (document_) document_->unregisterRange(this);
}

void Range::setDocument(Document* doc) {
    if (document_ == doc) return;
    if (document_) document_->unregisterRange(this);
    document_ = doc;
    if (document_) document_->registerRange(this);
}

bool Range::collapsed() const {
    return startContainer_ == endContainer_ && startOffset_ == endOffset_;
}

// ---------------------------------------------------------------------------
// Tree helpers
// ---------------------------------------------------------------------------

namespace {

// Index of `child` within `parent`'s children, or -1 if not found.
int indexOf(Node* parent, Node* child) {
    if (!parent || !child) return -1;
    const auto& kids = parent->childNodes();
    for (size_t i = 0; i < kids.size(); ++i)
        if (kids[i] == child) return static_cast<int>(i);
    return -1;
}

int childCountOrLen(Node* node) {
    if (!node) return 0;
    if (node->nodeType() == NodeType::Text) {
        return static_cast<int>(static_cast<TextNode*>(node)->length());
    }
    if (node->nodeType() == NodeType::Comment) {
        return static_cast<int>(static_cast<CommentNode*>(node)->data().size());
    }
    return static_cast<int>(node->childNodes().size());
}

// Ancestor chain root→node (inclusive).
std::vector<Node*> ancestorsInclusive(Node* node) {
    std::vector<Node*> out;
    for (Node* n = node; n; n = treeParent(n)) out.push_back(n);
    std::reverse(out.begin(), out.end());
    return out;
}

Node* rootOf(Node* node) {
    while (Node* p = node ? treeParent(node) : nullptr) node = p;
    return node;
}

// True when `ancestor` is `node` or one of its ancestors.
bool isAncestorOf(Node* ancestor, Node* node) {
    for (Node* n = node; n; n = treeParent(n))
        if (n == ancestor) return true;
    return false;
}

bool isCharData(const Node* n) {
    return n && (n->nodeType() == NodeType::Text || n->nodeType() == NodeType::Comment);
}

// Return -1 / 0 / +1 for (a,aOff) vs (b,bOff) in tree order. Returns 0 if
// either side is null or the nodes aren't in the same tree.
int comparePositions(Node* a, int aOff, Node* b, int bOff) {
    if (!a || !b) return 0;
    if (a == b) {
        if (aOff < bOff) return -1;
        if (aOff > bOff) return 1;
        return 0;
    }
    auto pa = ancestorsInclusive(a);
    auto pb = ancestorsInclusive(b);
    if (pa.front() != pb.front()) return 0; // disjoint trees

    size_t i = 0;
    while (i < pa.size() && i < pb.size() && pa[i] == pb[i]) ++i;
    if (i == pa.size()) {
        // a is an ancestor of b: compare aOff (child index in a) against the
        // position of b's ancestor-within-a.
        Node* bBranch = pb[i];
        int idx = indexOf(a, bBranch);
        if (aOff <= idx) return -1;
        return 1;
    }
    if (i == pb.size()) {
        Node* aBranch = pa[i];
        int idx = indexOf(b, aBranch);
        if (idx < bOff) return -1;
        return 1;
    }
    // Diverged at common parent pa[i-1]; compare child indices.
    Node* common = pa[i-1];
    int aIdx = indexOf(common, pa[i]);
    int bIdx = indexOf(common, pb[i]);
    if (aIdx < bIdx) return -1;
    if (aIdx > bIdx) return 1;
    return 0;
}

// Deepest common ancestor of two nodes.
Node* commonAncestor(Node* a, Node* b) {
    if (!a || !b) return nullptr;
    auto pa = ancestorsInclusive(a);
    auto pb = ancestorsInclusive(b);
    if (pa.empty() || pb.empty() || pa.front() != pb.front()) return nullptr;
    Node* c = nullptr;
    size_t n = std::min(pa.size(), pb.size());
    for (size_t i = 0; i < n; ++i) {
        if (pa[i] == pb[i]) c = pa[i];
        else break;
    }
    return c;
}

} // namespace

// ---------------------------------------------------------------------------
// Boundary setters
// ---------------------------------------------------------------------------

void Range::setStart(Node* node, int offset) {
    if (!node) return;
    if (document_ && node->document()) setDocument(node->document());
    startContainer_ = node;
    startOffset_ = std::max(0, std::min(offset, childCountOrLen(node)));
    if (misordered()) collapse(true);
}

void Range::setEnd(Node* node, int offset) {
    if (!node) return;
    if (document_ && node->document()) setDocument(node->document());
    endContainer_ = node;
    endOffset_ = std::max(0, std::min(offset, childCountOrLen(node)));
    if (misordered()) collapse(false);
}

void Range::setStartBefore(Node* node) {
    Node* parent = node ? treeParent(node) : nullptr;
    int idx = indexOf(parent, node);
    if (idx >= 0) setStart(parent, idx);
}

void Range::setStartAfter(Node* node) {
    Node* parent = node ? treeParent(node) : nullptr;
    int idx = indexOf(parent, node);
    if (idx >= 0) setStart(parent, idx + 1);
}

void Range::setEndBefore(Node* node) {
    Node* parent = node ? treeParent(node) : nullptr;
    int idx = indexOf(parent, node);
    if (idx >= 0) setEnd(parent, idx);
}

void Range::setEndAfter(Node* node) {
    Node* parent = node ? treeParent(node) : nullptr;
    int idx = indexOf(parent, node);
    if (idx >= 0) setEnd(parent, idx + 1);
}

void Range::collapse(bool toStart) {
    if (toStart) {
        endContainer_ = startContainer_;
        endOffset_ = startOffset_;
    } else {
        startContainer_ = endContainer_;
        startOffset_ = endOffset_;
    }
}

void Range::selectNode(Node* node) {
    Node* parent = node ? treeParent(node) : nullptr;
    int idx = indexOf(parent, node);
    if (idx < 0) return;
    if (document_ && parent->document()) setDocument(parent->document());
    startContainer_ = endContainer_ = parent;
    startOffset_ = idx;
    endOffset_ = idx + 1;
}

void Range::selectNodeContents(Node* node) {
    if (!node) return;
    if (document_ && node->document()) setDocument(node->document());
    startContainer_ = endContainer_ = node;
    startOffset_ = 0;
    endOffset_ = childCountOrLen(node);
}

bool Range::misordered() const {
    if (!startContainer_ || !endContainer_) return true;
    if (startContainer_ == endContainer_) return startOffset_ > endOffset_;
    return rootOf(startContainer_) != rootOf(endContainer_) ||
           comparePositions(startContainer_, startOffset_, endContainer_, endOffset_) > 0;
}

// ---------------------------------------------------------------------------
// Comparisons
// ---------------------------------------------------------------------------

Node* Range::commonAncestorContainer() const {
    return commonAncestor(startContainer_, endContainer_);
}

int Range::comparePoint(Node* node, int offset) const {
    if (comparePositions(node, offset, startContainer_, startOffset_) < 0) return -1;
    if (comparePositions(node, offset, endContainer_, endOffset_) > 0)     return  1;
    return 0;
}

bool Range::isPointInRange(Node* node, int offset) const {
    return comparePoint(node, offset) == 0;
}

bool Range::sameTree(Node* node) const {
    return node && startContainer_ && rootOf(node) == rootOf(startContainer_);
}

int Range::compareBoundaryPoints(int how, const Range& other) const {
    const bool mineIsStart = how == 0 || how == 3;
    const bool otherIsStart = how == 0 || how == 1;
    return comparePositions(mineIsStart ? startContainer_ : endContainer_, mineIsStart ? startOffset_ : endOffset_,
                            otherIsStart ? other.startContainer_ : other.endContainer_,
                            otherIsStart ? other.startOffset_ : other.endOffset_);
}

bool Range::intersectsNode(Node* node) const {
    if (!node || !startContainer_ || !endContainer_ || !sameTree(node)) return false;
    Node* parent = treeParent(node);
    if (!parent) return true;
    int idx = indexOf(parent, node);
    if (idx < 0) return false;
    return comparePositions(parent, idx, endContainer_, endOffset_) < 0 &&
           comparePositions(parent, idx + 1, startContainer_, startOffset_) > 0;
}

// ---------------------------------------------------------------------------
// toString
// ---------------------------------------------------------------------------

namespace {

// data()[from, from + count) as it is shown.
std::string pieceShown(TextNode* tn, size_t from, size_t count) {
    std::string piece = tn->data().substr(from, count);
    Node* parent = tn->parentNode();
    if (!parent || parent->nodeType() != NodeType::Element || piece.empty()) return piece;
    const auto* el = static_cast<const Element*>(parent);
    if (el->ns() != Element::Namespace::MathML || el->childNodes().size() != 1) return piece;
    const auto& style = el->computedStyle();
    const auto transform = style.find("text-transform");
    if (transform == style.end() || transform->second != "math-auto") return piece;
    constexpr const char* kSpace = " \t\n\r\f";
    const std::string& data = tn->data();
    const size_t first = data.find_first_not_of(kSpace);
    if (first == std::string::npos) return piece;
    const size_t length = data.find_last_not_of(kSpace) + 1 - first;
    namespace math = htmlayout::layout::math;
    const std::u32string letters = math::decodeUtf8(std::string_view(data).substr(first, length));
    if (letters.size() != 1 || first < from || first + length > from + piece.size()) return piece;
    std::string italic;
    math::appendUtf8(italic, math::mathVariant(letters[0], "italic"));
    return piece.replace(first - from, length, italic);
}

void collectRangeText(Node* startC, int startOff, Node* endC, int endOff,
                      Node* node, bool& started, bool& done, std::string& out, bool shown) {
    const auto take = [&](TextNode* tn, size_t from, size_t count) {
        if (shown) out += pieceShown(tn, from, count);
        else out.append(tn->data(), from, count);
    };
    if (done) return;
    if (!started && node == startC && isCharData(node)) {
        started = true;
        if (node == endC) done = true;
        if (node->nodeType() == NodeType::Text) {
            auto* tn = static_cast<TextNode*>(node);
            int from = std::min(startOff, static_cast<int>(tn->length()));
            if (node == endC) {
                int to = std::min(endOff, static_cast<int>(tn->length()));
                take(tn, static_cast<size_t>(from), static_cast<size_t>(std::max(0, to - from)));
            } else {
                take(tn, static_cast<size_t>(from), std::string::npos);
            }
        }
        return;
    }

    if (!isCharData(node)) {
        // Handle "startContainer is this element, offset = N → start at child N".
        size_t first = 0;
        if (!started && node == startC) {
            started = true;
            first = static_cast<size_t>(std::max(0, startOff));
        }
        auto& kids = node->childNodes();
        for (size_t i = first; i < kids.size() && !done; ++i) {
            if (node == endC && static_cast<int>(i) >= endOff) {
                done = true; break;
            }
            collectRangeText(startC, startOff, endC, endOff, kids[i], started, done, out, shown);
        }
        if (!done && node == endC) done = true;
        return;
    }

    if (started && node->nodeType() == NodeType::Text) {
        auto* tn = static_cast<TextNode*>(node);
        if (node == endC) {
            int to = std::min(endOff, static_cast<int>(tn->length()));
            take(tn, 0, static_cast<size_t>(to));
        } else {
            take(tn, 0, std::string::npos);
        }
    }
    if (node == endC) done = true;
}

std::string rangeText(const Range& range, bool shown) {
    Node* root = range.commonAncestorContainer();
    if (!root) return {};
    std::string out;
    bool started = false, done = false;
    collectRangeText(range.startContainer(), range.startOffset(), range.endContainer(), range.endOffset(),
                     root, started, done, out, shown);
    return out;
}

} // namespace

std::string Range::toString() const { return rangeText(*this, false); }
std::string Range::shownText() const { return rangeText(*this, true); }

// ---------------------------------------------------------------------------
// Content manipulation
//
// The DOM standard's "clone the contents", "extract" and "delete" algorithms
// (https://dom.spec.whatwg.org/#concept-range-clone), written the way the
// spec writes them: split the common ancestor's children into the first
// partially contained child, the fully contained ones, and the last partially
// contained child, and recurse into the partial ones through a sub-range. A
// partially selected element is therefore cloned SHALLOW into the fragment
// with just its selected descendants inside — `ect any <em>live</em>` for a
// range from inside a text node into an <em> — which the old
// "collect-the-whole-nodes" walk could not express at all.
// ---------------------------------------------------------------------------

namespace {

// "Replace data": through the node's own mutator, so live ranges (this one
// included) and mutation observers see it the way they see a script's edit.
void deleteCharData(Node* n, int offset, int count) {
    if (count <= 0) return;
    if (n->nodeType() == NodeType::Text)
        static_cast<TextNode*>(n)->deleteData(static_cast<size_t>(offset),
                                              static_cast<size_t>(count));
    else if (n->nodeType() == NodeType::Comment)
        static_cast<CommentNode*>(n)->deleteData(static_cast<size_t>(offset),
                                                 static_cast<size_t>(count));
}

// A same-type node holding data[from, to).
Node* cloneCharSubstring(Document* doc, Node* n, int from, int to) {
    const std::string& data = *characterDataOf(n);
    int lo = std::clamp(from, 0, static_cast<int>(data.size()));
    int hi = std::clamp(to, lo, static_cast<int>(data.size()));
    std::string piece = data.substr(lo, hi - lo);
    if (isCDataSection(n)) return doc->createCDataSection(piece);
    if (isProcessingInstruction(n)) return doc->createProcessingInstruction(n->nodeName(), piece);
    if (n->nodeType() == NodeType::Text) return doc->createTextNode(piece);
    return doc->createComment(piece);
}

// "Contained": (node, 0) is after the start and (node, length) before the end.
bool isContained(Node* n, Node* sC, int sO, Node* eC, int eO) {
    return comparePositions(n, 0, sC, sO) > 0 &&
           comparePositions(n, childCountOrLen(n), eC, eO) < 0;
}

// Clone (extract == false) or extract the contents of [(sC,sO), (eC,eO)] into
// `out` — the fragment, or the shallow clone of a partially contained element
// one level up. Offsets are UTF-8 byte offsets for character data.
void contentsInto(Document* doc, Node* out, Node* sC, int sO, Node* eC, int eO,
                  bool extract) {
    if (sC == eC && sO == eO) return;

    if (sC == eC && isCharData(sC)) {
        out->appendChild(cloneCharSubstring(doc, sC, sO, eO));
        if (extract) deleteCharData(sC, sO, eO - sO);
        return;
    }

    Node* common = sC;
    while (common && !isAncestorOf(common, eC)) common = treeParent(common);
    if (!common) return;

    Node* firstPartial = nullptr;
    if (!isAncestorOf(sC, eC)) {
        for (Node* c : common->childNodes())
            if (isAncestorOf(c, sC)) { firstPartial = c; break; }
    }
    Node* lastPartial = nullptr;
    if (!isAncestorOf(eC, sC)) {
        const auto& kids = common->childNodes();
        for (auto it = kids.rbegin(); it != kids.rend(); ++it)
            if (isAncestorOf(*it, eC)) { lastPartial = *it; break; }
    }
    std::vector<Node*> contained;
    for (Node* c : common->childNodes())
        if (isContained(c, sC, sO, eC, eO)) contained.push_back(c);

    if (firstPartial) {
        if (isCharData(firstPartial)) {
            // firstPartial is the start node itself.
            int len = childCountOrLen(sC);
            out->appendChild(cloneCharSubstring(doc, sC, sO, len));
            if (extract) deleteCharData(sC, sO, len - sO);
        } else {
            Node* clone = doc->cloneNode(firstPartial, /*deep=*/false);
            if (clone) {
                out->appendChild(clone);
                contentsInto(doc, clone, sC, sO, firstPartial,
                             childCountOrLen(firstPartial), extract);
            }
        }
    }

    for (Node* c : contained) {
        if (extract) {
            detachNode(c);
            out->appendChild(c);
        } else if (Node* clone = doc->cloneNode(c, /*deep=*/true)) {
            out->appendChild(clone);
        }
    }

    if (lastPartial) {
        if (isCharData(lastPartial)) {
            out->appendChild(cloneCharSubstring(doc, eC, 0, eO));
            if (extract) deleteCharData(eC, 0, eO);
        } else {
            Node* clone = doc->cloneNode(lastPartial, /*deep=*/false);
            if (clone) {
                out->appendChild(clone);
                contentsInto(doc, clone, lastPartial, 0, eC, eO, extract);
            }
        }
    }
}

// Where the range collapses after extract/delete: the start, when the start
// node contains the end; otherwise just after the start's topmost ancestor
// that does not contain the end.
void collapsePointAfterRemoval(Node* sC, int sO, Node* eC, Node*& node, int& off) {
    if (isAncestorOf(sC, eC)) { node = sC; off = sO; return; }
    Node* ref = sC;
    while (treeParent(ref) && !isAncestorOf(treeParent(ref), eC)) ref = treeParent(ref);
    node = treeParent(ref);
    off = indexOf(node, ref) + 1;
}

// Split `tn` at `offset` (the Text.splitText algorithm): the tail becomes a new
// sibling right after it, and live-range endpoints past the split move with
// the characters they sat between.
TextNode* splitTextNode(Document* doc, TextNode* tn, int offset) {
    int len = static_cast<int>(tn->length());
    offset = std::clamp(offset, 0, len);
    auto* tail = doc->createTextNode(tn->data().substr(offset));
    if (Node* parent = tn->parentNode()) {
        const auto& kids = parent->childNodes();
        int idx = indexOf(parent, tn);
        if (idx + 1 < static_cast<int>(kids.size()))
            parent->insertBefore(tail, kids[idx + 1]);
        else
            parent->appendChild(tail);
    }
    doc->notifyTextSplit(tn, offset, tail);
    tn->deleteData(static_cast<size_t>(offset), static_cast<size_t>(len - offset));
    return tail;
}

} // namespace

bool Range::containsDoctype() const {
    Node* common = commonAncestorContainer();
    if (!common || common->nodeType() != NodeType::Document) return false;
    for (Node* c : common->childNodes()) {
        if (c->nodeType() == NodeType::DocumentType &&
            isContained(c, startContainer_, startOffset_, endContainer_, endOffset_))
            return true;
    }
    return false;
}

void Range::deleteContents() {
    if (!document_ || !startContainer_ || !endContainer_ || collapsed()) return;
    // Extract into a scratch fragment: the source-tree effect of "delete" is
    // exactly extract's (trim the partial character data, detach the contained
    // nodes, empty the partial elements' selected descendants). Then the
    // scratch fragment and what it holds are freed, except the nodes a script
    // may still hold (as it may after removeChild): those stay, detached.
    Node* scratch = extractContents();
    if (scratch) document_->freeUnlessRetained(scratch);
}

Node* Range::cloneContents() const {
    if (!document_) return nullptr;
    auto* frag = document_->createElement("#DOCUMENT-FRAGMENT");
    if (!startContainer_ || !endContainer_ || collapsed()) return frag;
    contentsInto(document_, frag, startContainer_, startOffset_,
                 endContainer_, endOffset_, /*extract=*/false);
    return frag;
}

Node* Range::extractContents() {
    if (!document_) return nullptr;
    auto* frag = document_->createElement("#DOCUMENT-FRAGMENT");
    if (!startContainer_ || !endContainer_ || collapsed()) return frag;

    Node* sC = startContainer_;
    int sO = startOffset_;
    Node* eC = endContainer_;
    int eO = endOffset_;
    Node* newNode = sC;
    int newOff = sO;
    if (!(sC == eC && isCharData(sC)))
        collapsePointAfterRemoval(sC, sO, eC, newNode, newOff);

    contentsInto(document_, frag, sC, sO, eC, eO, /*extract=*/true);

    startContainer_ = endContainer_ = newNode;
    startOffset_ = endOffset_ = std::clamp(newOff, 0, childCountOrLen(newNode));
    return frag;
}

Range::Error Range::insertNode(Node* node) {
    if (!node || !startContainer_ || !document_) return Error::None;
    Node* start = startContainer_;
    if (start->nodeType() == NodeType::Comment ||
        (start->nodeType() == NodeType::Text && !start->parentNode()) ||
        start->nodeType() == NodeType::DocumentType ||
        start == node)
        return Error::HierarchyRequest;

    Node* reference = nullptr;
    if (start->nodeType() == NodeType::Text) {
        reference = start;
    } else {
        const auto& kids = start->childNodes();
        if (startOffset_ < static_cast<int>(kids.size())) reference = kids[startOffset_];
    }
    Node* parent = reference ? treeParent(reference) : start;
    if (checkInsertion(parent, node, reference, false) != InsertError::None) return Error::HierarchyRequest;

    if (start->nodeType() == NodeType::Text)
        reference = splitTextNode(document_, static_cast<TextNode*>(start), startOffset_);
    if (node == reference) reference = siblingAfter(reference);
    detachNode(node);

    int newOffset = reference ? indexOf(parent, reference)
                              : static_cast<int>(parent->childNodes().size());
    const bool isFragment = node->nodeType() == NodeType::DocumentFragment;
    newOffset += isFragment ? static_cast<int>(node->childNodes().size()) : 1;

    if (isFragment) {
        auto kids = node->childNodes();
        for (Node* k : kids) insertUnder(parent, k, reference);
    } else {
        insertUnder(parent, node, reference);
    }
    if (collapsed()) {
        endContainer_ = parent;
        endOffset_ = newOffset;
    }
    return Error::None;
}

Range::Error Range::surroundContents(Node* newParent) {
    if (!newParent || !document_ || !startContainer_ || !endContainer_) return Error::None;
    // A non-Text node partially contained in the range cannot be wrapped: the
    // result would have to split it.
    Node* common = commonAncestorContainer();
    for (Node* n = startContainer_; n && n != common; n = treeParent(n))
        if (n->nodeType() != NodeType::Text && !isAncestorOf(n, endContainer_))
            return Error::InvalidState;
    for (Node* n = endContainer_; n && n != common; n = treeParent(n))
        if (n->nodeType() != NodeType::Text && !isAncestorOf(n, startContainer_))
            return Error::InvalidState;
    if (newParent->nodeType() == NodeType::DocumentFragment || newParent->nodeType() == NodeType::Document ||
        newParent->nodeType() == NodeType::DocumentType)
        return Error::InvalidNodeType;
    if (containsDoctype()) return Error::HierarchyRequest;

    Node* fragment = extractContents();
    auto oldKids = newParent->childNodes();
    for (Node* k : oldKids) newParent->removeChild(k);
    if (Error e = insertNode(newParent); e != Error::None) return e;
    if (fragment) {
        if (newParent->nodeType() != NodeType::Element) return Error::HierarchyRequest;
        auto kids = fragment->childNodes();
        for (Node* k : kids) newParent->appendChild(k);
        document_->freeUnlessRetained(fragment);   // the emptied scratch
    }
    selectNode(newParent);
    return Error::None;
}

Node* Range::createContextualFragment(const std::string& html) {
    // A range no boundary was set on is collapsed at the start of its
    // document (document.createRange), whose context parses as the body's.
    if (!document_) return nullptr;
    auto* frag = document_->createElement("#DOCUMENT-FRAGMENT");
    const Node* context = startContainer_;
    if (context && context->nodeType() != NodeType::Element && context->parentNode()) context = context->parentNode();
    standInForRegistry(context, frag);
    document_->parseInnerHTML(frag, html);
    // Unlike innerHTML's, a contextual fragment's scripts run when inserted.
    std::vector<Element*> scripts;
    Element::querySelectorAllUnder(frag, "script", scripts);
    for (Element* s : scripts) s->setScriptStarted(false);
    return frag;
}

Range* Range::cloneRange() const {
    auto* r = new Range();
    r->startContainer_ = startContainer_;
    r->startOffset_ = startOffset_;
    r->endContainer_ = endContainer_;
    r->endOffset_ = endOffset_;
    r->setDocument(document_);
    return r;
}

// ---------------------------------------------------------------------------
// Live-mutation updates
// ---------------------------------------------------------------------------

namespace {

bool inSubtree(Node* root, Node* n) {
    for (Node* p = n; p; p = p->parentNode())
        if (p == root) return true;
    return false;
}

} // namespace

void Range::onNodeRemoved(Node* removed, Node* parent, int indexInParent) {
    auto adjust = [&](Node*& c, int& off) {
        if (!c) return;
        if (inSubtree(removed, c)) {
            c = parent;
            off = indexInParent;
            return;
        }
        // If endpoint is in the removed node's former parent and tracks a
        // child index after `removed`, shift left by one.
        if (c == parent && off > indexInParent) off--;
    };
    adjust(startContainer_, startOffset_);
    adjust(endContainer_, endOffset_);
}

void Range::onTextDataChanged(Node* node, int offset, int count, int newLen) {
    auto adjust = [&](Node* c, int& off) {
        if (c != node) return;
        int delta = newLen - count;
        if (off > offset + count) off += delta;
        else if (off > offset) off = offset;
    };
    adjust(startContainer_, startOffset_);
    adjust(endContainer_, endOffset_);
}

void Range::onTextSplit(Node* node, int offset, Node* tail) {
    auto adjust = [&](Node*& c, int& off) {
        if (c != node) return;
        if (off > offset) { c = tail; off -= offset; }
    };
    adjust(startContainer_, startOffset_);
    adjust(endContainer_, endOffset_);
}

void Range::onTextMerged(Node* from, int index, Node* into, int offset) {
    auto adjust = [&](Node*& c, int& off) {
        if (c == from) { c = into; off += offset; }
        else if (c == from->parentNode() && off == index) { c = into; off = offset; }
    };
    adjust(startContainer_, startOffset_);
    adjust(endContainer_, endOffset_);
}

// DOM "insert" step: a boundary point in `parent` AFTER the insertion index
// shifts right; one exactly AT it stays put, so it now sits before the
// inserted node (which is what keeps a collapsed caret ahead of text a script
// inserts at it — insertNode then moves the end explicitly).
void Range::onChildInserted(Node* parent, int index) {
    auto adjust = [&](Node* c, int& off) {
        if (c == parent && off > index) off++;
    };
    adjust(startContainer_, startOffset_);
    adjust(endContainer_, endOffset_);
}

void Range::onNodeDestroyed(Node* destroyed) {
    if (startContainer_ == destroyed) {
        startContainer_ = nullptr;
        startOffset_ = 0;
    }
    if (endContainer_ == destroyed) {
        endContainer_ = nullptr;
        endOffset_ = 0;
    }
}

} // namespace bro::dom
