#include "layout/child_index.h"

#include "dom/element.h"
#include "dom/text_node.h"
#include "layout/draw_traversal_internal.h"

#include <limits>
#include <string>
#include <utility>

namespace bro::layout {

bool ChildIndex::wanted(const dom::Element* elem) {
    return elem->childNodes().size() >= kMinChildren && !elem->hasShadow();
}

void ChildIndex::take(Row& row, const dom::Node* child, bool fresh) {
    const dom::NodeType type = child->nodeType();
    if (type == dom::NodeType::Text) {
        // Its box changes with its parent's stamp, having none of its own.
        row.kind = static_cast<const dom::TextNode*>(child)->layoutBox().textRuns.empty() ? Kind::Never : Kind::Always;
        return;
    }
    if (type != dom::NodeType::Element) {
        row.kind = Kind::Never;
        return;
    }
    const auto* e = static_cast<const dom::Element*>(child);
    if (!fresh && e->paintStamp() < epoch_) return;

    if (fresh || e->styleStamp() >= epoch_) {
        const auto& style = e->computedStyle();
        const auto is = [&style](const char* prop, const char* value) {
            auto it = style.find(prop);
            return it != style.end() && it->second == value;
        };
        const auto differs = [&style](const char* prop, const char* initial) {
            auto it = style.find(prop);
            return it != style.end() && !it->second.empty() && it->second != initial;
        };
        if (is("display", "none")) row.kind = Kind::Never;
        else if (differs("float", "none")) row.kind = Kind::Float;
        else if (differs("position", "static") || is("display", "contents") || hasAnyTransform(style))
            row.kind = Kind::Always;
        else row.kind = Kind::Plain;
    }
    const auto& box = e->layoutBox();
    row.top = box.contentRect.y - box.padding.top - box.border.top;
    row.bottom = row.top + box.fullHeight();
}

bool ChildIndex::refresh(const dom::Element* elem) {
    const auto& kids = elem->childNodes();
    if (epoch_ != 0 && elem->paintStamp() < epoch_ && rows_.size() == kids.size()) return slots_ == 0;

    // The rows of the children still here, found by node id near where they
    // were: past the ones that left, and before the ones that came.
    std::swap(rows_, last_);
    rows_.clear();
    rows_.reserve(kids.size());
    slots_ = 0;
    size_t from = 0;
    for (size_t i = 0; i < kids.size(); ++i) {
        const dom::Node* child = kids[i];
        const uint32_t id = child->nodeId();
        size_t at = last_.size();
        for (size_t k = from; k < last_.size() && k < from + 8; ++k)
            if (last_[k].id == id) { at = k; break; }
        if (at == last_.size()) {
            // One run taken out leaves the tails the same length.
            const size_t left = kids.size() - i;
            if (left <= last_.size() && last_.size() - left > from && last_[last_.size() - left].id == id)
                at = last_.size() - left;
        }
        const bool fresh = epoch_ == 0 || at == last_.size();
        Row row;
        if (!fresh) {
            row = last_[at];
            from = at + 1;
        }
        row.id = id;
        take(row, child, fresh);
        if (child->nodeType() == dom::NodeType::Element &&
            static_cast<const dom::Element*>(child)->tagName() == "SLOT")
            ++slots_;
        rows_.push_back(row);
    }
    last_.clear();
    epoch_ = dom::Element::paintEpoch();

    constexpr float kInf = std::numeric_limits<float>::infinity();
    const size_t n = rows_.size();
    maxBottom_.resize(n);
    minTop_.resize(n);
    always_.clear();
    floats_.clear();
    float bottom = -kInf, top = kInf;
    for (size_t i = 0; i < n; ++i) {
        const Row& r = rows_[i];
        if (r.kind == Kind::Plain) bottom = std::max(bottom, r.bottom);
        else if (r.kind == Kind::Always) always_.push_back(static_cast<uint32_t>(i));
        else if (r.kind == Kind::Float) floats_.push_back(static_cast<uint32_t>(i));
        maxBottom_[i] = bottom;
    }
    for (size_t i = n; i-- > 0;) {
        if (rows_[i].kind == Kind::Plain) top = std::min(top, rows_[i].top);
        minTop_[i] = top;
    }
    return slots_ == 0;
}

}  // namespace bro::layout
