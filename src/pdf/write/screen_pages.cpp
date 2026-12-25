#include "pdf/write/screen_pages.h"

#include "dom/element.h"
#include "dom/element_scroll.h"
#include "dom/paged_content.h"
#include "dom/text_node.h"
#include "pdf/write/page_content.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string>
#include <string_view>

namespace bro::pdf::write {

namespace {

constexpr float kNear = 0.1f;

std::string_view valueOf(const dom::Element* el, std::string_view name) {
    const auto& s = el->computedStyle();
    const auto it = s.find(name);
    return it == s.end() ? std::string_view() : std::string_view(it->second);
}

// Goes through what an element shows, in document order, and finds for each of
// some heights the first thing whose middle is there or below.
class Finder {
public:
    // `from`: from above to below, and at least one.
    Finder(const dom::Element* root, const ScreenPages::Elements& gaps, std::vector<float> from)
        : root_(root), gaps_(gaps), from_(std::move(from)), places(from_.size()) {}

private:
    const dom::Element* root_;
    const ScreenPages::Elements& gaps_;
    std::vector<float> from_;
    size_t next_ = 0;   // the height looked for
    size_t seen_ = 0;

public:
    std::vector<ScreenPages::Place> places;
    float middle = 0;   // of what was found last

    // True once all are found. `content`: where the content box of `el` begins.
    bool in(const dom::Element* el, float content) {
        const size_t before = seen_;
        bool gap = false;
        for (const dom::Node* child : el->composedChildNodes()) {
            if (child->nodeType() == dom::NodeType::Text) {
                if (text(static_cast<const dom::TextNode*>(child), content)) return true;
            } else if (child->nodeType() == dom::NodeType::Element) {
                const auto* c = static_cast<const dom::Element*>(child);
                if (gaps_.count(c)) gap = true;
                else if (element(c, content)) return true;
            }
        }
        // A line with nothing in it: an empty paragraph, or after a last <br>.
        const auto& lines = el->layoutBox().lineBoxes;
        if (gap || lines.empty()) return false;
        const int offset = seen_ == before ? 0 : int(el->childNodes().size());
        ++seen_;
        return found({el, offset}, content + lines.back().top + lines.back().height / 2);
    }

private:
    // Something at `at`; true when nothing is left to look for.
    bool found(ScreenPages::Place place, float at) {
        for (; next_ < from_.size() && at >= from_[next_]; ++next_) {
            places[next_] = place;
            middle = at;
        }
        return next_ == from_.size();
    }

    bool text(const dom::TextNode* node, float content) {
        const auto& runs = node->layoutBox().textRuns;
        for (const auto& run : runs) {
            if (run.text.empty()) continue;
            ++seen_;
            const float at = content + run.y + run.height / 2;
            if (at < from_[next_]) continue;
            // Of a line written from the right, or both ways, the first in the text.
            int first = run.srcStart;
            for (const auto& other : runs)
                if (!other.text.empty() && std::abs(other.y - run.y) < 1) first = std::min(first, other.srcStart);
            if (found({node, std::max(0, first)}, at)) return true;
        }
        return false;
    }

    bool element(const dom::Element* el, float originY) {
        const auto& box = el->layoutBox();
        const float content = originY + box.contentRect.y;
        const float top = content - box.padding.top - box.border.top, height = box.fullHeight();
        if (el->layoutParent() == root_ && height > 0 && top + height <= from_[next_] && valueOf(el, "display") != "inline") {
            ++seen_;
            return false;
        }
        const std::string_view display = valueOf(el, "display");
        if (display == "none" || box.clampHidden || valueOf(el, "position") == "fixed" || !valueOf(el, dom::kPagedRole).empty()) return false;
        if (isWhole(el)) {
            ++seen_;
            return found({el, 0}, top + height / 2);
        }
        return in(el, content - (dom::elementClipsOverflow(el) ? el->scrollTopValue() : 0.0f));
    }
};

// Where the content box of `el` begins below the border box of `root`, which it
// is in; none where it is not.
std::optional<float> contentTop(const dom::Element* root, const dom::Element* el) {
    float y = 0;
    for (; el && el != root; el = el->layoutParent()) {
        y += el->layoutBox().contentRect.y;
        if (const dom::Element* up = el->layoutParent(); up && up != root && dom::elementClipsOverflow(up)) y -= up->scrollTopValue();
    }
    if (!el) return std::nullopt;
    return y + root->layoutBox().padding.top + root->layoutBox().border.top;
}

bool equalPx(float a, float b) { return std::abs(a - b) <= kNear; }

// Whether a sheet is the one it was, `moved` further down.
bool alike(const Sheet& a, const Sheet& b, float moved) {
    if (a.kind.name != b.kind.name || a.kind.first != b.kind.first || a.kind.left != b.kind.left || a.kind.blank != b.kind.blank) return false;
    const PageStyle &p = a.style, &q = b.style;
    if (p.width != q.width || p.height != q.height || p.top != q.top || p.right != q.right || p.bottom != q.bottom || p.left != q.left) return false;
    if (a.pieces.size() != b.pieces.size() || a.notes.size() != b.notes.size()) return false;
    if (!a.kind.blank && (!equalPx(a.from + moved, b.from) || !equalPx(a.to + moved, b.to))) return false;
    for (size_t i = 0; i < a.pieces.size(); ++i) {
        const Piece &m = a.pieces[i], &n = b.pieces[i];
        if (m.repeated != n.repeated || m.figure != n.figure || !equalPx(m.at, n.at) || !equalPx(m.to - m.from, n.to - n.from) || m.scale != n.scale) return false;
    }
    for (size_t i = 0; i < a.notes.size(); ++i)
        if (a.notes[i].element != b.notes[i].element || !equalPx(a.notes[i].at, b.notes[i].at) || a.notes[i].scale != b.notes[i].scale) return false;
    return a.notes.empty() || equalPx(a.notesAt, b.notesAt);
}

}  // namespace

void ScreenPages::setRules(PageRules rules, const PageDefaults& defaults) {
    rules_.emplace(std::move(rules));
    defaults_ = defaults;
    styles_.clear();
    cache_ = FlowCache();
}

const PageStyle& ScreenPages::styleOf(const PageKind& kind) {
    std::tuple<std::string, bool, bool, bool> key{kind.name, kind.first, kind.left, kind.blank};
    const auto known = styles_.find(key);
    if (known != styles_.end()) return known->second;
    PageStyle style;
    if (rules_) style = rules_->of(kind, defaults_);
    return styles_.emplace(std::move(key), std::move(style)).first->second;
}

ScreenPages::Change ScreenPages::update(dom::Element* root, Elements gaps, Notes notes) {
    const std::vector<Sheet> were = std::move(sheets_);
    const std::vector<Beginning> began = std::move(beginnings_);
    sheets_.clear();
    starts_.clear();

    gaps_ = std::move(gaps);
    const FlowView view{gaps_, std::move(notes), &cache_};
    flow_ = screenFlowOf(root, view);
    Carried carried;
    const auto style = [this](const PageKind& kind) { return styleOf(kind); };
    for (size_t k = 0; k < flow_.names.size(); ++k) {
        const bool final = k + 1 == flow_.names.size();
        const float from = k == 0 ? 0 : flow_.names[k].top, to = final ? std::max(flow_.bottom, from) : flow_.names[k + 1].top;
        const size_t begin = sheets_.size();
        paginate(flow_, from, to, 0, flow_.names[k].name, sideAt(flow_, from), style, sheets_);
        carried.give(flow_, k == 0 ? -1e30f : from, final ? 1e30f : to, sheets_, begin);
    }
    std::vector<float> tops;
    for (size_t i = 0; i < sheets_.size(); ++i) {
        if (sheets_[i].kind.blank) continue;
        starts_.emplace_back(sheets_[i].from, i);
        tops.push_back(flow_.onScreen(sheets_[i].from));
    }
    beginnings_.assign(sheets_.size(), Beginning{});
    if (!tops.empty()) {
        const auto& box = root->layoutBox();
        Finder find(root, gaps_, std::move(tops));
        find.in(root, box.padding.top + box.border.top);
        for (size_t k = 0; k < starts_.size(); ++k) {
            const Place& place = find.places[k];
            if (!place.node) continue;
            auto* node = const_cast<dom::Node*>(place.node);
            beginnings_[starts_[k].second] = {{node->document(), node}, node, node->nodeId(), place.offset};
        }
    }

    Change out;
    const auto same = [&](size_t i, size_t j, float moved) {
        const Beginning &a = began[i], &b = beginnings_[j];
        return a.is == b.is && a.id == b.id && a.offset == b.offset && alike(were[i], sheets_[j], moved);
    };
    const size_t least = std::min(were.size(), sheets_.size());
    while (out.from < least && same(out.from, out.from, 0)) ++out.from;
    out.to = sheets_.size();
    if (were.empty() || sheets_.empty()) return out;
    out.moved = sheets_.back().to - were.back().to;
    if (out.from == least && were.size() == sheets_.size()) return {out.from, out.from, 0};
    for (size_t k = 1; k <= least - out.from && same(were.size() - k, sheets_.size() - k, out.moved); ++k) --out.to;
    return out;
}

std::optional<ScreenPages::Place> ScreenPages::beginning(size_t i) const {
    const dom::Node* node = i < beginnings_.size() ? beginnings_[i].node.get() : nullptr;
    if (!node) return std::nullopt;
    return Place{node, beginnings_[i].offset};
}

std::optional<size_t> ScreenPages::sheetOf(const dom::Element* root, Place place) const {
    if (starts_.empty() || !place.node) return std::nullopt;
    float y = 0;
    if (place.node->nodeType() == dom::NodeType::Text) {
        const auto* text = static_cast<const dom::TextNode*>(place.node);
        const dom::Node* up = text->parentNode();
        if (!up || up->nodeType() != dom::NodeType::Element) return std::nullopt;
        const std::optional<float> content = contentTop(root, static_cast<const dom::Element*>(up));
        if (!content) return std::nullopt;
        y = *content;
        for (const auto& run : text->layoutBox().textRuns) {
            if (run.text.empty()) continue;
            y = *content + run.y + run.height / 2;
            if (run.srcEnd > place.offset) break;
        }
    } else if (place.node->nodeType() == dom::NodeType::Element) {
        const auto* el = static_cast<const dom::Element*>(place.node);
        const std::optional<float> content = contentTop(root, el);
        if (!content) return std::nullopt;
        // Where the first thing in it is: its own edge may be a little above the page's.
        const auto& box = el->layoutBox();
        Finder find(root, gaps_, std::vector<float>{-1e30f});
        y = isWhole(el) || !find.in(el, *content) ? *content - box.padding.top - box.border.top + box.fullHeight() / 2 : find.middle;
    } else {
        return std::nullopt;
    }
    y = flow_.withoutGaps(y);
    for (size_t i = 0; !flow_.floats.empty() && i < sheets_.size(); ++i)
        for (const Piece& piece : sheets_[i].pieces)
            if (piece.figure && y >= piece.from && y < piece.to) return i;
    const auto after = std::upper_bound(starts_.begin(), starts_.end(), y + kNear,
                                        [](float at, const std::pair<float, size_t>& s) { return at < s.first; });
    return after == starts_.begin() ? starts_.front().second : std::prev(after)->second;
}

}  // namespace bro::pdf::write
