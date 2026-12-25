#include "dom/highlight_registry.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/range.h"
#include "dom/shadow_root.h"
#include "dom/text_node.h"
#include "dom/text_offsets.h"

#include <algorithm>
#include <utility>

namespace bro::dom {

namespace {

constexpr const char* kSlot = "highlights";

// Every registry alive: a highlight may be registered in several documents,
// and a changed one tells each. Empty for a program that uses none, which is
// what the per-frame calls test first.
std::vector<HighlightRegistry*>& liveRegistries() {
    static auto* v = new std::vector<HighlightRegistry*>();
    return *v;
}

size_t indexInParent(const Node* child) {
    const auto& kids = child->parentNode()->childNodes();
    return static_cast<size_t>(std::find(kids.begin(), kids.end(), child) - kids.begin());
}

struct TextSpan {
    const TextNode* node;
    int start, end;
};

// The text between two boundary points in tree order, node by node. Nothing
// when the points are in different trees or `end` is not after `start`.
std::vector<TextSpan> textBetween(const Range& r) {
    std::vector<TextSpan> out;
    Node* const start = r.startContainer();
    Node* const end = r.endContainer();
    if (!start || !end || r.collapsed()) return out;

    const auto add = [&out](const Node* n, int from, int to) {
        if (n->nodeType() != NodeType::Text) return;
        const auto* t = static_cast<const TextNode*>(n);
        to = std::min(to, static_cast<int>(t->length()));
        if (from < to) out.push_back({t, from, to});
    };
    const bool startIsText = characterDataOf(start) != nullptr;
    const bool endIsText = characterDataOf(end) != nullptr;
    if (start == end && startIsText) {
        add(start, r.startOffset(), r.endOffset());
        return out;
    }

    // Where the walk stands in each ancestor, the root first.
    struct Place {
        const Node* parent;
        size_t next;
    };
    std::vector<Place> places;
    for (const Node* n = start; n->parentNode(); n = n->parentNode())
        places.push_back({n->parentNode(), indexInParent(n) + 1});
    std::reverse(places.begin(), places.end());
    if (startIsText) add(start, r.startOffset(), static_cast<int>(characterDataOf(start)->size()));
    else places.push_back({start, static_cast<size_t>(std::max(0, r.startOffset()))});

    while (!places.empty()) {
        Place& at = places.back();
        if (!endIsText && at.parent == end && at.next >= static_cast<size_t>(std::max(0, r.endOffset()))) return out;
        const auto& kids = at.parent->childNodes();
        if (at.next >= kids.size()) {
            places.pop_back();
            continue;
        }
        const Node* child = kids[at.next++];
        if (child == end && endIsText) {
            add(child, 0, r.endOffset());
            return out;
        }
        if (child->nodeType() == NodeType::Text) add(child, 0, static_cast<int>(static_cast<const TextNode*>(child)->length()));
        else if (!child->childNodes().empty() || child == end) places.push_back({child, 0});
    }
    return {};  // the end was never met
}

// The element a text node paints in: its parent, or the host of the shadow
// root it is a direct child of.
Element* paintingElement(const Node* text) {
    Node* p = text->parentNode();
    if (!p) return nullptr;
    if (p->nodeType() == NodeType::Element) return static_cast<Element*>(p);
    if (auto* sr = dynamic_cast<ShadowRoot*>(p)) return sr->host();
    return nullptr;
}

}  // namespace

// ---------------------------------------------------------------------------
// Highlight
// ---------------------------------------------------------------------------

void Highlight::setType(HighlightType t) {
    if (type_ == t) return;
    type_ = t;
    changed();
}

void Highlight::setPriority(int p) {
    if (priority_ == p) return;
    priority_ = p;
    changed();
}

uint32_t Highlight::addLive(std::shared_ptr<Range> range) {
    const uint32_t key = nextKey_++;
    entries_[key].live = std::move(range);
    changed();
    return key;
}

uint32_t Highlight::addStatic(Node* start, int startOffset, Node* end, int endOffset) {
    const uint32_t key = nextKey_++;
    Entry& e = entries_[key];
    if (start) e.start.assign(start->document(), start);
    if (end) e.end.assign(end->document(), end);
    e.startOffset = startOffset;
    e.endOffset = endOffset;
    changed();
    return key;
}

void Highlight::remove(uint32_t key) {
    if (entries_.erase(key)) changed();
}

void Highlight::clear() {
    if (entries_.empty()) return;
    entries_.clear();
    changed();
}

void Highlight::changed() {
    for (HighlightRegistry* reg : liveRegistries())
        if (reg->contains(this)) reg->touch();
}

// ---------------------------------------------------------------------------
// HighlightRegistry
// ---------------------------------------------------------------------------

HighlightRegistry::HighlightRegistry(Document* doc) : doc_(doc) { liveRegistries().push_back(this); }

HighlightRegistry::~HighlightRegistry() { std::erase(liveRegistries(), this); }

HighlightRegistry& HighlightRegistry::of(Document* doc) {
    auto& slot = doc->hostSlots()[kSlot];
    if (!slot) slot = std::make_shared<HighlightRegistry>(doc);
    return *static_cast<HighlightRegistry*>(slot.get());
}

HighlightRegistry* HighlightRegistry::find(Document* doc) {
    if (!doc || liveRegistries().empty()) return nullptr;
    const auto& slots = doc->hostSlots();
    const auto it = slots.find(kSlot);
    return it == slots.end() ? nullptr : static_cast<HighlightRegistry*>(it->second.get());
}

void HighlightRegistry::set(const std::string& name, std::shared_ptr<Highlight> highlight) {
    if (!highlight) return;
    const auto it = std::find_if(named_.begin(), named_.end(), [&](const Named& n) { return n.name == name; });
    // A name given another highlight keeps its place, as a Map entry does.
    if (it != named_.end()) it->highlight = std::move(highlight);
    else named_.push_back({name, std::move(highlight), nextOrder_++});
    touch();
}

void HighlightRegistry::erase(const std::string& name) {
    if (std::erase_if(named_, [&](const Named& n) { return n.name == name; })) touch();
}

void HighlightRegistry::clear() {
    if (named_.empty()) return;
    named_.clear();
    touch();
}

void HighlightRegistry::touch() {
    stale_ = true;
    doc_->markPaintDirty();
}

bool HighlightRegistry::contains(const Highlight* h) const {
    return std::any_of(named_.begin(), named_.end(), [h](const Named& n) { return n.highlight.get() == h; });
}

void HighlightRegistry::noteRangeMoved(const Range* range) {
    for (HighlightRegistry* reg : liveRegistries())
        if (!reg->named_.empty() && (!range->document() || range->document() == reg->doc_)) reg->touch();
}

const std::vector<HighlightRegistry::Span>* HighlightRegistry::spansOf(const TextNode* text) const {
    const auto it = index_.find(text);
    return it != index_.end() && it->second.nodeId == text->nodeId() ? &it->second.spans : nullptr;
}

void HighlightRegistry::refresh(Document* doc) {
    HighlightRegistry* reg = find(doc);
    if (!reg || (reg->named_.empty() && reg->index_.empty())) return;
    const uint64_t sheets = doc->cascade().generation();
    if (!reg->stale_ && reg->builtEpoch_ == doc->mutationEpoch() && reg->builtSheets_ == sheets) return;
    // The rules are part of what a highlight paints: another set of them
    // repaints all the highlighted text.
    const bool restyled = reg->builtSheets_ != sheets;

    const Index before = std::move(reg->index_);
    const std::vector<Layer> layersBefore = std::move(reg->layers_);
    reg->rebuild();
    reg->stale_ = false;
    reg->builtEpoch_ = doc->mutationEpoch();
    reg->builtSheets_ = sheets;

    const bool all = restyled || layersBefore != reg->layers_;
    const auto same = [](const Index& in, const TextNode* text, const Covered& c) {
        const auto it = in.find(text);
        return it != in.end() && it->second.nodeId == c.nodeId && it->second.spans == c.spans;
    };
    const auto stamp = [&](const TextNode* text, uint32_t id) {
        Node* n = doc->resolveNode(text, id);
        if (Element* el = n ? paintingElement(n) : nullptr) el->notePaintChanged();
    };
    for (const auto& [text, c] : before)
        if (all || !same(reg->index_, text, c)) stamp(text, c.nodeId);
    for (const auto& [text, c] : reg->index_)
        if (all || !same(before, text, c)) stamp(text, c.nodeId);
}

void HighlightRegistry::rebuild() {
    index_.clear();
    layers_.clear();
    std::vector<const Named*> order;
    for (const Named& n : named_) order.push_back(&n);
    std::sort(order.begin(), order.end(), [](const Named* a, const Named* b) {
        return std::pair(a->highlight->priority(), a->order) < std::pair(b->highlight->priority(), b->order);
    });

    for (const Named* n : order) {
        const auto layer = static_cast<uint32_t>(layers_.size());
        layers_.push_back({n->name, n->highlight->type()});
        const auto cover = [&](const Range& r) {
            for (const TextSpan& t : textBetween(r)) {
                if (t.node->document() != doc_) continue;
                Covered& c = index_[t.node];
                c.nodeId = t.node->nodeId();
                c.spans.push_back({t.start, t.end, layer});
            }
        };
        for (const auto& [key, e] : n->highlight->entries_) {
            if (e.live) {
                cover(*e.live);
                continue;
            }
            Node* const start = e.start.get();
            Node* const end = e.end.get();
            if (!start || !end) continue;
            // A static range the tree has moved from under covers what its
            // points still name, and nothing once they are out of order.
            Range r;
            r.setStart(start, nodeOffsetToBytes(start, e.startOffset));
            r.setEnd(end, nodeOffsetToBytes(end, e.endOffset));
            cover(r);
        }
    }
}

} // namespace bro::dom
