#include "pdf/write/paginate.h"

#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "dom/paged_content.h"
#include "dom/text_node.h"
#include "layout/draw_traversal.h"
#include "pdf/write/page_content.h"
#include "pdf/write/page_floats.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <sstream>
#include <utility>

namespace bro::pdf::write {

namespace {

constexpr float kEps = 0.05f;

using Style = htmlayout::css::ComputedStyle;

std::string_view valueOf(const Style& s, std::string_view name) {
    const auto it = s.find(name);
    return it == s.end() ? std::string_view() : std::string_view(it->second);
}

// A break property, under its old name too.
std::string_view breakOf(const Style& s, std::string_view name, std::string_view old) {
    const std::string_view v = valueOf(s, name);
    return v.empty() || v == "auto" ? valueOf(s, old) : v;
}

std::optional<Side> forced(std::string_view v) {
    if (v == "page" || v == "always" || v == "all") return Side::Any;
    if (v == "left" || v == "verso") return Side::Left;
    if (v == "right" || v == "recto") return Side::Right;
    return std::nullopt;
}

bool avoids(std::string_view v) { return v == "avoid" || v == "avoid-page"; }

bool isHeading(const dom::Element* el) {
    const std::string& t = el->tagName();
    return t.size() == 2 && t[0] == 'H' && t[1] >= '1' && t[1] <= '6';
}

bool isReplaced(const dom::Element* el) {
    return el->controlKind() != dom::ControlKind::None || el->tagName() == "IMG" || el->sceneGraph() || el->canvasScene() ||
           el->webglContext() || el->kernelCanvas() || el->webgpuContext() || el->iframeDoc();
}

bool decorated(const dom::Element* el, const Style& s) {
    if (el->tagName() == "HTML" || el->tagName() == "BODY") return false;
    const auto& b = el->layoutBox().border;
    if (b.top > 0 || b.right > 0 || b.bottom > 0 || b.left > 0) return true;
    const std::string_view image = valueOf(s, "background-image");
    if (!image.empty() && image != "none") return true;
    const std::string colour(valueOf(s, "background-color"));
    bromath::Color c{0, 0, 0, 0};
    return !colour.empty() && layout::DrawTraversal::tryParseColor(colour, c) && c.a > 0;
}

// The number an inherited property counts lines by.
int linesOf(const dom::Element* el, std::string_view name) {
    for (const dom::Element* e = el; e; e = e->layoutParent())
        if (const std::string_view v = valueOf(e->computedStyle(), name); !v.empty() && v != "inherit")
            return std::max(1, std::atoi(std::string(v).c_str()));
    return 2;
}

class Walker {
public:
    /// `view`: it is on the screen, and its border box's top is 0.
    Walker(Flow& flow, const dom::Element* root, const FlowView* view = nullptr) : f_(flow), root_(root), view_(view) {
        if (!view) return;
        above_ = dom::absoluteBorderBox(root).y - (dom::elementClipsOverflow(root) ? root->scrollTopValue() : 0.0f);
        if (view->cache) epoch_ = dom::Element::advancePaintEpoch();
    }

    void element(const dom::Element* el, float originY) {
        if (!view_ || !view_->cache || el->layoutParent() != root_ || view_->gaps.count(el) || view_->notes.count(el)) return walk(el, originY);
        // What a figure leaves behind is of its neighbours too.
        if (!valueOf(el->computedStyle(), dom::kPageFloat).empty()) return walk(el, originY);
        // A block right in the root, which leaves nothing behind for the next
        // nor has anything from the one before, is as it was the last time.
        FlowCache& cache = *view_->cache;
        const float top = originY + el->layoutBox().contentRect.y;
        if (!settled()) return walk(el, originY);
        const auto called = [&](const Flow::Note& n) { return view_->notes.count(n.element) > 0; };
        if (const auto known = cache.blocks.find(el); known != cache.blocks.end() && el->paintStamp() < known->second.epoch &&
                                                      std::all_of(known->second.part.notes.begin(), known->second.part.notes.end(), called)) {
            known->second.turn = cache.turn;
            const size_t notes = f_.notes.size();
            append(f_, known->second.part, top - known->second.top, Counts{});
            for (size_t i = notes; i < f_.notes.size(); ++i) f_.notes[i].height = view_->notes.at(f_.notes[i].element);
            shifted(glued_, known->second.glued, top - known->second.top, 0);
            for (const float y : known->second.gluedBefore) gluedBefore_.push_back(y + top - known->second.top);
            return;
        }
        const Counts before = counts();
        const size_t glued = glued_.size(), gluedBefore = gluedBefore_.size();
        walk(el, originY);
        const Counts after = counts();
        if (!settled() || after.sets != before.sets || after.names != before.names || after.labels != before.labels) {
            cache.blocks.erase(el);
            return;
        }
        FlowCache::Block& block = cache.blocks[el];
        block = {};
        block.epoch = epoch_;
        block.turn = cache.turn;
        block.top = top;
        append(block.part, f_, 0, before);
        shifted(block.glued, glued_, 0, glued);
        block.gluedBefore.assign(gluedBefore_.begin() + std::ptrdiff_t(gluedBefore), gluedBefore_.end());
    }

    void walk(const dom::Element* el, float originY) {
        const Style& s = el->computedStyle();
        const auto& box = el->layoutBox();
        const std::string_view display = valueOf(s, "display"), position = valueOf(s, "position");
        if (display == "none" || box.clampHidden) return;
        if (view_ && onScreenOnly(el, box, originY)) return;
        if (const std::string_view role = valueOf(s, dom::kPagedRole); !role.empty() && el != root_) return apart(el, role, originY);
        if (position == "fixed" && el != root_) return;
        if (el != root_ && dom::hasAnyTransform(s)) {
            const dom::AbsoluteRect r = dom::absoluteBorderBox(el);
            add(f_.kept, r.y - above_, r.y - above_ + r.height);
            add(f_.boxes, r.y - above_, r.y - above_ + r.height);
            return;
        }
        const float content = originY + box.contentRect.y;
        const float top = content - box.padding.top - box.border.top, bottom = top + box.fullHeight();
        const bool flows = position != "absolute" && display != "inline" && display != "contents";
        const std::string outerName = name_;
        if (flows) enter(el, s, top - std::max(0.0f, box.margin.top), top);
        sets(el, s, top);
        if (el->tagName() == "A")
            if (const std::string& href = el->getAttribute("href"); href.size() > 1 && href[0] == '#')
                f_.mentions.push_back({href.substr(1), dom::absoluteBorderBox(el).y - above_});
        const bool within = within_;
        if (const std::string_view edge = valueOf(s, dom::kPageFloat); !edge.empty() && flows && el != root_ && !within_) {
            figure(el, edge, originY, top, bottom);
            within_ = true;
        }

        if (decorated(el, s)) add(f_.boxes, top, bottom);
        if (isReplaced(el)) {
            line(top, bottom);
            add(f_.pictures, top, bottom);
        } else {
            if (display == "table-row" || avoids(breakOf(s, "break-inside", "page-break-inside"))) add(f_.kept, top, bottom);
            const float clipTop = clipTop_, clipBottom = clipBottom_;
            float inner = content;
            if (dom::elementClipsOverflow(el) && el->tagName() != "BODY" && el->tagName() != "HTML" && !(view_ && el == root_)) {
                clipTop_ = std::max(clipTop_, top);
                clipBottom_ = std::min(clipBottom_, bottom);
                inner -= el->scrollTopValue();
                within_ = true;
            }
            // Where the root itself stands does not matter.
            within_ = within_ || besides(s, display, el == root_ ? std::string_view() : position);
            const bool table = display == "table" || display == "inline-table";
            const size_t at = f_.tables.size();
            if (table) f_.tables.push_back({top, bottom, {}, {}});
            std::vector<Flow::Span> lines = linesIn(el, box, inner);   // none in an inline box: those around it hold
            const bool holds = !lines.empty();
            if (holds) enterLines(lines);
            for (const dom::Node* child : el->composedChildNodes()) {
                if (child->nodeType() == dom::NodeType::Element) element(static_cast<const dom::Element*>(child), inner);
                else if (child->nodeType() == dom::NodeType::Text) text(static_cast<const dom::TextNode*>(child), inner);
            }
            if (table) tableParts(el, inner, f_.tables[at]);
            if (holds) lineBoxes_ = std::move(lines);
            clipTop_ = clipTop;
            clipBottom_ = clipBottom;
        }
        within_ = within;

        if (el->hasPseudo("after")) count(el->pseudoStyle("after"), bottom);
        if (flows) {
            const std::string_view after =breakOf(s, "break-after", "page-break-after");
            const float outer = bottom + std::max(0.0f, box.margin.bottom);
            if (const auto side = forced(after)) pending_ = Flow::Break{outer, outer, *side};
            else if (avoids(after) || isHeading(el)) glued_.push_back({top, bottom});
            if (name_ != outerName) {
                name_ = outerName;
                f_.names.push_back({outer, name_});
            }
        }
    }

    void finish() {
        if (!f_.gaps.empty()) close();
        const auto byTop = [](const Flow::Span& a, const Flow::Span& b) {
            return a.top != b.top ? a.top < b.top : a.bottom < b.bottom;
        };
        std::sort(f_.lines.begin(), f_.lines.end(), byTop);
        // A heading goes with the first line after it.
        for (const Flow::Span& g : glued_) {
            const auto next = from(g.bottom - 1);
            if (next != f_.lines.end()) f_.kept.push_back({g.top, next->bottom});
        }
        for (const float top : gluedBefore_) {
            const auto next = from(top - kEps);
            if (next == f_.lines.end()) continue;
            const Flow::Span* last = nullptr;
            for (auto it = f_.lines.begin(); it != next; ++it)
                if (it->bottom <= top + 1 && (!last || it->bottom >= last->bottom)) last = &*it;
            if (last) f_.kept.push_back({last->top, next->bottom});
        }
        std::sort(f_.kept.begin(), f_.kept.end(), byTop);
        std::sort(f_.boxes.begin(), f_.boxes.end(), byTop);
        std::sort(f_.pictures.begin(), f_.pictures.end(), byTop);
        std::stable_sort(f_.breaks.begin(), f_.breaks.end(),
                         [](const Flow::Break& a, const Flow::Break& b) { return a.cut < b.cut; });
        for (const auto& [list, reach] : {std::pair{&f_.lines, &f_.lineReach}, std::pair{&f_.boxes, &f_.boxReach}}) {
            float most = -1e30f;
            reach->clear();
            for (const Flow::Span& s : *list) reach->push_back(most = std::max(most, s.bottom));
            f_.bottom = std::max(f_.bottom, most);
        }
        settle(f_.bottom - kEps);
        std::stable_sort(f_.floats.begin(), f_.floats.end(),
                         [](const Flow::Float& a, const Flow::Float& b) { return a.box.top < b.box.top; });
        for (Flow::Float& f : f_.floats) {
            f.mention = f.box.top;
            if (!f_.mentions.empty()) mentioned(f, f.element);
        }

        // A name nothing is printed under is none.
        std::vector<Flow::Name> names;
        names.push_back(Flow::Name{});
        for (Flow::Name& n : f_.names) {
            if (!f_.hasContent(names.back().top, n.top)) {
                names.back().name = n.name;
                if (names.size() > 1) names.back().top = n.top;
                if (names.size() > 1 && names[names.size() - 2].name == n.name) names.pop_back();
            } else if (names.back().name != n.name) {
                names.push_back(std::move(n));
            }
        }
        while (names.size() > 1 && !f_.hasContent(names.back().top, 1e30f)) names.pop_back();
        f_.names = std::move(names);
    }

private:
    // ---- On the screen ----------------------------------------------------------

    // How much there is of what blocks add to a flow.
    struct Counts {
        size_t lines = 0, pictures = 0, kept = 0, boxes = 0, tables = 0, breaks = 0, names = 0, sets = 0, notes = 0, gaps = 0, labels = 0,
               floats = 0, mentions = 0;
    };
    Counts counts() const {
        return {f_.lines.size(), f_.pictures.size(), f_.kept.size(), f_.boxes.size(), f_.tables.size(), f_.breaks.size(),
                f_.names.size(), f_.sets.size(), f_.notes.size(), f_.gaps.size(), f_.labels.size(),
                f_.floats.size(), f_.mentions.size()};
    }
    bool settled() const { return !pending_ && waiting_.empty() && name_.empty(); }

    static void shifted(std::vector<Flow::Span>& to, const std::vector<Flow::Span>& from, float by, size_t first) {
        for (size_t i = first; i < from.size(); ++i) to.push_back({from[i].top + by, from[i].bottom + by});
    }
    // What `from` has from `first` on, `by` lower.
    static void append(Flow& to, const Flow& from, float by, const Counts& first) {
        shifted(to.lines, from.lines, by, first.lines);
        shifted(to.pictures, from.pictures, by, first.pictures);
        shifted(to.kept, from.kept, by, first.kept);
        shifted(to.boxes, from.boxes, by, first.boxes);
        shifted(to.gaps, from.gaps, by, first.gaps);
        for (size_t i = first.tables; i < from.tables.size(); ++i) {
            const Flow::Table& t = from.tables[i];
            to.tables.push_back({t.top + by, t.bottom + by, {t.head.top + by, t.head.bottom + by}, {t.foot.top + by, t.foot.bottom + by}});
        }
        for (size_t i = first.breaks; i < from.breaks.size(); ++i)
            to.breaks.push_back({from.breaks[i].cut + by, from.breaks[i].start + by, from.breaks[i].side});
        for (size_t i = first.notes; i < from.notes.size(); ++i) {
            Flow::Note n = from.notes[i];
            n.top += by;
            n.bottom += by;
            if (n.paragraph >= 0) n.paragraph += by;
            to.notes.push_back(n);
        }
        for (size_t i = first.floats; i < from.floats.size(); ++i) {
            Flow::Float f = from.floats[i];
            for (float* y : {&f.box.top, &f.box.bottom, &f.gone.top, &f.gone.bottom}) *y += by;
            to.floats.push_back(f);
        }
        for (size_t i = first.mentions; i < from.mentions.size(); ++i) to.mentions.push_back({from.mentions[i].id, from.mentions[i].top + by});
    }

    // ---- Figures that may stand elsewhere ------------------------------------------

    // Whether what is in an element of this style is beside something else, or
    // has its place in it and no other.
    static bool besides(const Style& s, std::string_view display, std::string_view position) {
        for (const char* kind : {"flex", "grid", "table", "inline-block"})
            if (display.find(kind) != std::string_view::npos) return true;
        const auto set = [&](const char* name, std::string_view none) {
            const std::string_view v = valueOf(s, name);
            return !v.empty() && v != none;
        };
        return position == "absolute" || set("float", "none") || set("column-count", "auto") || set("column-width", "auto");
    }

    void figure(const dom::Element* el, std::string_view edge, float originY, float top, float bottom) {
        struct Beside {
            float edge, margin;
        };
        std::optional<Beside> before, after;
        bool passed = false;
        for (const dom::Node* child : el->layoutParent()->composedChildNodes()) {
            if (child == el) {
                passed = true;
                continue;
            }
            float from = 1e30f, to = -1e30f, over = 0, under = 0;
            if (child->nodeType() == dom::NodeType::Text) {
                for (const auto& run : static_cast<const dom::TextNode*>(child)->layoutBox().textRuns) {
                    if (run.text.empty()) continue;
                    from = std::min(from, originY + run.y);
                    to = std::max(to, originY + run.y + run.height);
                }
            } else if (child->nodeType() == dom::NodeType::Element) {
                const auto* c = static_cast<const dom::Element*>(child);
                const Style& s = c->computedStyle();
                const auto& box = c->layoutBox();
                const std::string_view display = valueOf(s, "display"), position = valueOf(s, "position"), floats = valueOf(s, "float");
                if (display == "none" || display == "contents" || box.clampHidden || position == "absolute" || position == "fixed" ||
                    (!floats.empty() && floats != "none") || (view_ && view_->gaps.count(c)))
                    continue;
                from = originY + box.contentRect.y - box.padding.top - box.border.top;
                to = from + box.fullHeight();
                over = std::max(0.0f, box.margin.top);
                under = std::max(0.0f, box.margin.bottom);
            }
            if (to < from) continue;
            if (passed) {
                after = Beside{from, over};
                break;
            }
            before = Beside{to, under};
        }

        Flow::Float f;
        f.edge = edge == "top" ? Flow::Float::Edge::Top : edge == "bottom" ? Flow::Float::Edge::Bottom : Flow::Float::Edge::Place;
        f.element = el;
        f.box = f.gone = {top, bottom};
        if (passed && before && after) {
            const float space = std::max(before->margin, after->margin);
            f.gone.top = std::min(top, before->edge + space);
            f.gone.bottom = std::max(bottom, f.gone.top + after->edge - before->edge - space);
        } else if (passed && before) {
            f.gone.top = std::min(top, before->edge + std::max(0.0f, before->margin - std::max(0.0f, el->layoutBox().margin.bottom)));
        } else if (passed && after) {
            f.gone.bottom = std::max(bottom, after->edge);
        }
        f_.floats.push_back(f);
        add(f_.kept, top, bottom);
    }

    // The first link before `f` that leads to `el` or into it.
    void mentioned(Flow::Float& f, const dom::Element* el) const {
        if (const std::string& id = el->getAttribute("id"); !id.empty())
            for (const Flow::Mention& m : f_.mentions)
                if (m.id == id) f.mention = std::min(f.mention, m.top);
        for (const dom::Element* child : el->children()) mentioned(f, child);
    }

    // Gaps and the calls of footnotes, which are not gone into.
    bool onScreenOnly(const dom::Element* el, const htmlayout::layout::LayoutBox& box, float originY) {
        const float top = originY + box.contentRect.y - box.padding.top - box.border.top;
        if (view_->gaps.count(el)) {
            f_.gaps.push_back({top, top + box.fullHeight()});
            return true;
        }
        const auto note = view_->notes.find(el);
        if (note == view_->notes.end()) return false;
        f_.notes.push_back({top, top + std::max(1.0f, box.fullHeight()), el, note->second, paragraphOf(el)});
        return true;
    }

    // The middles of the gaps among the lines of `el`.
    void gapsIn(const dom::Element* el, float content, std::vector<float>& out) const {
        for (const dom::Node* child : el->composedChildNodes()) {
            if (child->nodeType() != dom::NodeType::Element) continue;
            const auto* c = static_cast<const dom::Element*>(child);
            const auto& r = c->layoutBox().contentRect;
            if (view_->gaps.count(c)) out.push_back(content + r.y + r.height / 2);
            else if (valueOf(c->computedStyle(), "display") == "inline") gapsIn(c, content + r.y, out);
        }
    }

    // Everything where it would be without the gaps.
    void close() {
        std::sort(f_.gaps.begin(), f_.gaps.end(), [](const Flow::Span& a, const Flow::Span& b) { return a.top < b.top; });
        std::vector<float> before{0};     // how high the gaps before each are together
        for (const Flow::Span& g : f_.gaps) before.push_back(before.back() + std::max(0.0f, g.bottom - g.top));
        const auto firstFrom = [&](float y) {
            return size_t(std::lower_bound(f_.gaps.begin(), f_.gaps.end(), y, [](const Flow::Span& g, float v) { return g.top < v; }) - f_.gaps.begin());
        };
        const auto move = [&](float& y) {
            const size_t i = firstFrom(y);
            y -= i == 0 ? 0.0f : before[i - 1] + std::min(y - f_.gaps[i - 1].top, before[i] - before[i - 1]);
        };
        // A line that has nothing but a gap is none.
        std::erase_if(f_.lines, [&](const Flow::Span& s) {
            const size_t i = firstFrom(s.top - 0.5f);
            return i < f_.gaps.size() && f_.gaps[i].bottom <= s.bottom + 0.5f;
        });
        const auto moveAll = [&](std::vector<Flow::Span>& all) {
            for (Flow::Span& s : all) move(s.top), move(s.bottom);
            std::erase_if(all, [](const Flow::Span& s) { return s.bottom - s.top <= 0.01f; });
        };
        for (auto* all : {&f_.lines, &f_.pictures, &f_.kept, &f_.boxes, &glued_}) moveAll(*all);
        for (float& y : gluedBefore_) move(y);
        for (Flow::Table& t : f_.tables)
            for (float* y : {&t.top, &t.bottom, &t.head.top, &t.head.bottom, &t.foot.top, &t.foot.bottom}) move(*y);
        for (Flow::Break& b : f_.breaks) move(b.cut), move(b.start);
        for (Flow::Name& n : f_.names) move(n.top);
        for (Flow::Set& s : f_.sets) move(s.top);
        for (Flow::Note& n : f_.notes) {
            move(n.top), move(n.bottom);
            if (n.paragraph >= 0) move(n.paragraph);
        }
        for (Flow::Float& f : f_.floats)
            for (float* y : {&f.box.top, &f.box.bottom, &f.gone.top, &f.gone.bottom}) move(*y);
        for (Flow::Mention& m : f_.mentions) move(m.top);
    }

    // Where the paragraph `el` is in begins, if it goes with the note.
    float paragraphOf(const dom::Element* el) const {
        if (valueOf(el->computedStyle(), "footnote-policy") != "block") return -1;
        const dom::Element* in = el->layoutParent();
        while (in && in != root_ && valueOf(in->computedStyle(), "display") == "inline") in = in->layoutParent();
        return in ? std::max(0.0f, dom::absoluteBorderBox(in).y - above_) : -1;
    }

    // ---- The parts of a flow ------------------------------------------------------

    void add(std::vector<Flow::Span>& to, float top, float bottom) const {
        top = std::max(top, clipTop_);
        bottom = std::min(bottom, clipBottom_);
        if (bottom - top > 0.01f) to.push_back({top, bottom});
    }

    void line(float top, float bottom) {
        if (pending_ && bottom > top) {
            f_.breaks.push_back({top, top, pending_->side});
            pending_.reset();
        }
        if (bottom > top) settle(top);
        add(f_.lines, top, bottom);
    }

    // What stands at the next line there is.
    void settle(float top) {
        for (const size_t i : waiting_) f_.sets[i].top = top;
        waiting_.clear();
    }

    // A footnote or a running element, neither of them in the column.
    void apart(const dom::Element* el, std::string_view role, float originY) {
        const auto& box = el->layoutBox();
        if (role == "footnote") {
            const auto& call = el->pseudoBox("footnote-call");
            const float top = originY + call.contentRect.y;
            const float height = std::max(0.0f, box.margin.top) + box.fullHeight() + std::max(0.0f, box.margin.bottom);
            f_.notes.push_back({top, top + std::max(1.0f, call.contentRect.height), el, height, paragraphOf(el)});
            return;
        }
        Flow::Set set;
        set.kind = Flow::Set::Kind::Element;
        set.name = role.substr(role.find(' ') + 1);
        set.element = el;
        waiting_.push_back(f_.sets.size());
        f_.sets.push_back(std::move(set));
    }

    // The counters a style changes, which a page's margins may count by.
    void count(const Style& s, float top) {
        for (const char* property : {"counter-reset", "counter-set", "counter-increment"}) {
            const std::string_view value = valueOf(s, property);
            if (value.empty() || value == "none") continue;
            const bool adds = std::string_view(property) == "counter-increment";
            std::istringstream words{std::string(value)};
            std::string word, name;
            const auto change = [&](int by) {
                if (name.empty()) return;
                if (name != "page") by = counters_[name] = adds ? counters_[name] + by : by;
                if (name != "page" || !adds) {
                    Flow::Set set;
                    set.kind = Flow::Set::Kind::Counter;
                    set.top = top;
                    set.name = name;
                    set.value = by;
                    f_.sets.push_back(std::move(set));
                }
                name.clear();
            };
            while (words >> word) {
                char* end = nullptr;
                const long n = std::strtol(word.c_str(), &end, 10);
                if (end != word.c_str() && *end == '\0') {
                    change(int(n));
                } else {
                    change(adds ? 1 : 0);
                    name = word;
                }
            }
            change(adds ? 1 : 0);
        }
    }

    // Counters and named strings (string-set: name content-list, ...).
    void sets(const dom::Element* el, const Style& s, float top) {
        count(s, top);
        if (el->hasPseudo("before")) count(el->pseudoStyle("before"), top);
        if (const std::string_view label = valueOf(s, "bookmark-label"); !label.empty() && label != "none")
            f_.labels[el] = contentOf(el, label, counters_);
        const std::string_view value = valueOf(s, "string-set");
        if (value.empty() || value == "none") return;
        for (const std::string_view one : partsOf(value)) {
            const size_t end = std::min(one.find_first_of(" \t\n\"'"), one.size());
            if (end == 0) continue;
            Flow::Set set;
            set.top = top;
            set.name = one.substr(0, end);
            set.text = contentOf(el, one.substr(end), counters_);
            f_.sets.push_back(std::move(set));
        }
    }

    void enter(const dom::Element* el, const Style& s, float outerTop, float top) {
        const std::string_view before = breakOf(s, "break-before", "page-break-before");
        std::optional<Side> side = forced(before);
        if (pending_) {
            if (!side || *side == Side::Any) side = pending_->side;
            pending_.reset();
        }
        if (side) f_.breaks.push_back({outerTop, outerTop, *side});
        else if (avoids(before)) gluedBefore_.push_back(top);
        const std::string_view page = valueOf(s, "page");
        if (!page.empty() && page != "auto" && page != name_ && el->layoutParent()) {
            name_ = page;
            f_.names.push_back({outerTop, name_});
        }
    }

    std::vector<Flow::Span> linesIn(const dom::Element* el, const htmlayout::layout::LayoutBox& box, float content) {
        auto lines = box.lineBoxes;
        if (view_ && !view_->gaps.empty() && !lines.empty()) {
            std::vector<float> gaps;
            gapsIn(el, 0, gaps);
            for (const float y : gaps)
                std::erase_if(lines, [&](const auto& l) { return l.top <= y && y <= l.top + l.height; });
        }
        const size_t n = lines.size();
        if (n == 0) return {};
        std::vector<Flow::Span> spans;
        for (const auto& l : lines) {
            line(content + l.top, content + l.top + l.height);
            spans.push_back({content + l.top, content + l.top + l.height});
        }
        if (n < 2) return spans;
        const size_t orphans = std::min(n, size_t(linesOf(el, "orphans")));
        const size_t widows = std::min(n, size_t(linesOf(el, "widows")));
        const auto keep = [&](size_t a, size_t b) {
            if (b > a) add(f_.kept, content + lines[a].top, content + lines[b].top + lines[b].height);
        };
        keep(0, orphans - 1);
        keep(n - widows, n - 1);
        return spans;
    }

    // The lines the text to come stands in; `lines` is then what held before.
    void enterLines(std::vector<Flow::Span>& lines) {
        std::sort(lines.begin(), lines.end(), [](const Flow::Span& a, const Flow::Span& b) { return a.top < b.top; });
        lineBoxes_.swap(lines);
    }

    // A line's box is what a page is cut by: the glyphs of many fonts stand out of
    // it a little, into the lines above and below.
    bool inLine(float top, float bottom) const {
        const float middle = (top + bottom) / 2;
        const auto after = std::upper_bound(lineBoxes_.begin(), lineBoxes_.end(), middle, [](float y, const Flow::Span& s) { return y < s.top; });
        return after != lineBoxes_.begin() && middle <= std::prev(after)->bottom;
    }

    void text(const dom::TextNode* node, float content) {
        const auto& box = node->layoutBox();
        for (const auto& run : box.textRuns)
            if (!run.text.empty() && !inLine(content + run.y, content + run.y + run.height)) line(content + run.y, content + run.y + run.height);
        if (box.textRuns.empty() && box.contentRect.height > 0 &&
            node->data().find_first_not_of(" \t\r\n") != std::string::npos)
            line(content + box.contentRect.y, content + box.contentRect.y + box.contentRect.height);
    }

    void tableParts(const dom::Element* table, float content, Flow::Table& out) {
        for (const dom::Element* part : table->children()) {
            const std::string_view display = valueOf(part->computedStyle(), "display");
            const auto& b = part->layoutBox();
            const float top = content + b.contentRect.y - b.padding.top - b.border.top;
            const Flow::Span span{top, top + b.fullHeight()};
            if (span.bottom - span.top < 0.5f) continue;
            if (display == "table-header-group" && out.head.bottom <= out.head.top) {
                out.head = span;
                glued_.push_back(span);   // no head without a row
            } else if (display == "table-footer-group") {
                out.foot = span;
            }
        }
    }

    std::vector<Flow::Span>::const_iterator from(float top) const {
        return std::lower_bound(f_.lines.begin(), f_.lines.end(), top,
                                [](const Flow::Span& s, float y) { return s.top < y; });
    }

    Flow& f_;
    const dom::Element* root_;
    const FlowView* view_ = nullptr;
    float above_ = 0;                      // of the document, over what is 0 here
    uint64_t epoch_ = 0;
    float clipTop_ = -1e30f, clipBottom_ = 1e30f;
    bool within_ = false;                  // a figure here has no other place to go to
    std::optional<Flow::Break> pending_;   // after what was just left
    std::vector<Flow::Span> lineBoxes_;    // of the block we are in, from above to below
    std::vector<Flow::Span> glued_;
    std::vector<float> gluedBefore_;
    std::string name_;
    std::map<std::string, int, std::less<>> counters_;   // here
    std::vector<size_t> waiting_;          // of the sets, those whose line is to come
};

// The spans that begin in (from, to).
template <typename F>
void beginning(const std::vector<Flow::Span>& spans, float from, float to, F&& each) {
    auto it = std::upper_bound(spans.begin(), spans.end(), from, [](float y, const Flow::Span& s) { return y < s.top; });
    for (; it != spans.end() && it->top < to; ++it) each(*it);
}

// Where to cut a page that begins at `at` and has room to `limit`.
float cutAt(const Flow& flow, float at, float limit, float page) {
    for (const bool soft : {true, false}) {
        float cut = limit;
        for (bool moved = true; moved;) {
            moved = false;
            const auto lower = [&](const Flow::Span& s) {
                if (s.top < cut - kEps && s.bottom > cut + kEps) {
                    cut = s.top;
                    moved = true;
                }
            };
            beginning(flow.lines, at + kEps, cut, lower);
            if (soft)
                beginning(flow.kept, at + kEps, cut, [&](const Flow::Span& s) {
                    if (s.bottom - s.top <= page) lower(s);
                });
        }
        if (flow.hasContent(at, cut)) return cut;
    }
    return limit;
}

// Where the page after a cut at `cut` begins: the space there is dropped,
// unless something goes on across it.
std::optional<float> resumeAt(const Flow& flow, float cut) {
    float next = 1e30f;
    for (const auto& [list, reach] : {std::pair{&flow.lines, &flow.lineReach}, std::pair{&flow.boxes, &flow.boxReach}}) {
        const auto after = std::lower_bound(list->begin(), list->end(), cut - kEps, [](const Flow::Span& s, float y) { return s.top < y; });
        const size_t before = size_t(after - list->begin());
        if (before > 0 && (*reach)[before - 1] > cut + kEps) return cut;
        if (after != list->end()) next = std::min(next, after->top);
    }
    if (next >= 1e30f) return std::nullopt;
    return std::max(cut, next);
}

// The forced break that comes from `at` on before anything begins or ends.
const Flow::Break* breakNext(const Flow& flow, float at, float to) {
    const auto next = std::find_if(flow.breaks.begin(), flow.breaks.end(), [&](const Flow::Break& b) { return b.cut >= at - kEps; });
    if (next == flow.breaks.end() || next->cut >= to - kEps) return nullptr;
    for (const auto* list : {&flow.lines, &flow.boxes})
        for (const Flow::Span& s : *list) {
            if (s.top >= next->cut - kEps) break;
            if (s.top >= at - kEps || (s.bottom > at + kEps && s.bottom <= next->cut + kEps)) return nullptr;
        }
    return &*next;
}

} // namespace

bool Flow::hasContent(float from, float to) const {
    for (const auto* list : {&lines, &boxes}) {
        auto it = std::lower_bound(list->begin(), list->end(), from - kEps, [](const Span& s, float y) { return s.top < y; });
        for (; it != list->end() && it->top < to; ++it)
            if (it->bottom <= to + kEps) return true;
    }
    return false;
}

float Flow::onScreen(float y) const {
    for (const Span& g : gaps)   // from above to below, each found where those before it put it
        if (g.top <= y + 0.5f) y += std::max(0.0f, g.bottom - g.top);
        else break;
    return y;
}

float Flow::withoutGaps(float y) const {
    float above = 0;
    for (const Span& g : gaps) {
        if (g.top >= y) break;
        above += std::max(0.0f, std::min(y, g.bottom) - g.top);
    }
    return y - above;
}

bool isWhole(const dom::Element* el) { return isReplaced(el); }

Side sideAt(const Flow& flow, float from) {
    Side side = Side::Any;
    for (const Flow::Break& b : flow.breaks)
        if (std::abs(b.start - from) < 0.5f && b.side != Side::Any) side = b.side;
    return side;
}

namespace {

bool isLeftFirst(const dom::Element* root) {
    const std::string_view mode = valueOf(root->computedStyle(), "writing-mode");
    return mode == "vertical-rl" || mode == "sideways-rl" ||
           (!mode.starts_with("vertical") && !mode.starts_with("sideways") && valueOf(root->computedStyle(), "direction") == "rtl");
}

} // namespace

Flow flowOf(dom::Element* root, float originY) {
    Flow flow;
    if (root) {
        Walker walker(flow, root);
        walker.element(root, originY);
        walker.finish();
        flow.leftFirst = isLeftFirst(root);
    } else {
        flow.names.push_back({});
    }
    return flow;
}

Flow screenFlowOf(dom::Element* root, const FlowView& view) {
    Flow flow;
    const auto& box = root->layoutBox();
    if (view.cache) ++view.cache->turn;
    Walker walker(flow, root, &view);
    walker.element(root, box.padding.top + box.border.top - box.contentRect.y);
    walker.finish();
    flow.leftFirst = isLeftFirst(root);
    if (view.cache) std::erase_if(view.cache->blocks, [&](const auto& b) { return b.second.turn != view.cache->turn; });
    return flow;
}

namespace {

using BeginSheet = std::function<Sheet(const std::vector<Sheet>& before, bool blank)>;

// One page, as PageCutter::cut says.
PageEnd cutPage(const Flow& flow, float at, float to, Side side, float above, float below, const BeginSheet& begin,
                std::vector<Sheet>& sheets) {
    const bool left = ((sheets.size() + 1) % 2 == 0) != flow.leftFirst;
    if (side != Side::Any && left != (side == Side::Left)) sheets.push_back(begin(sheets, true));
    Sheet sheet = begin(sheets, false);
    const float full = std::max(8.0f, sheet.style.contentHeight() / sheet.scale);
    const float page = std::max(8.0f, full - above - below);   // of it, for the text and its notes
    const bool shared = above + below > 0;
    const auto withoutText = [&] {
        Sheet bare = begin(sheets, false);
        bare.from = bare.to = at;
        sheets.push_back(std::move(bare));
        return PageEnd{at};
    };

    float used = 0;
    for (const Flow::Table& t : flow.tables) {
        const float head = t.head.bottom - t.head.top;
        if (head <= 0 || at < t.head.bottom - kEps || at > t.bottom - 1 || used + head > page * 0.4f) continue;
        if (t.foot.bottom > t.foot.top && at >= t.foot.top - kEps) continue;
        sheet.pieces.push_back({t.head.top, t.head.bottom, above + used, 1, true});
        used += head;
    }

    // A picture no page is tall enough for has one to itself, made to fit.
    const Flow::Span* tall = nullptr;
    beginning(flow.pictures, at - 2 * kEps, at + page, [&](const Flow::Span& s) {
        if (!tall && s.bottom - s.top > page + 1 && s.bottom <= to + 1 && !flow.hasContent(at, s.top)) tall = &s;
    });
    if (tall && shared) return withoutText();

    const Flow::Break* forcedBreak = nullptr;
    for (const Flow::Break& b : flow.breaks) {
        if (b.cut <= at + kEps || !flow.hasContent(at, b.cut)) continue;
        if (b.cut < to - kEps) forcedBreak = &b;
        break;
    }

    PageEnd out;
    bool last = false;
    if (tall) {
        const float room = page - used;
        sheet.pieces.push_back({tall->top, tall->bottom, used, room / (tall->bottom - tall->top)});
        out.next = resumeAt(flow, tall->bottom);
    } else {
        float end = 0;
        const auto decide = [&](float room) {
            last = false;
            out = PageEnd{};
            if (forcedBreak && forcedBreak->cut <= at + room + kEps) {
                end = forcedBreak->cut;
                out = {forcedBreak->start, forcedBreak->side, true};
            } else if (to <= at + room + kEps) {
                end = to;
                last = true;
            } else {
                end = cutAt(flow, at, at + room, full);
                out.next = resumeAt(flow, end);
                // With only the ground of what goes on after it left before a forced break, the page after begins at that.
                if (const Flow::Break* b = out.next ? breakNext(flow, *out.next, to) : nullptr) out = {b->start, b->side, true};
            }
        };
        const auto open = [&](const Flow::Table& t) {
            return t.foot.bottom > t.foot.top && end > std::max(t.head.bottom, t.top) + kEps && end < t.foot.top - kEps;
        };
        // The footnotes called between here and the cut, and their height.
        const float area = noteAreaOf(sheet.style).height() / sheet.scale;
        const auto called = [&](const Flow::Note& n) {
            const float middle = (n.top + n.bottom) / 2;
            return middle >= at - kEps && (middle < end || last);
        };
        const auto notesHeight = [&] {
            float sum = 0;
            for (const Flow::Note& n : flow.notes)
                if (n.top < to && called(n)) sum += n.height;
            return sum;
        };
        const float most = page * 0.7f;   // of them on a page

        decide(page - used);
        const float without = end;        // where the page would end but for the notes
        float feet = 0, notes = 0;
        for (int turn = 0; turn < 40; ++turn) {
            feet = 0;
            for (const Flow::Table& t : flow.tables)
                if (open(t)) feet += t.foot.bottom - t.foot.top;
            if (feet > page * 0.3f) feet = 0;
            notes = notesHeight();
            const float room = page - used - feet - (notes > 0 ? std::min(notes + area, most) : 0);
            if (end - at <= room + kEps) break;
            const float before = end;
            decide(std::max(8.0f, room));
            if (flow.hasContent(at, end) && end < before - kEps) continue;
            decide(before - at);   // no less can be on it
            notes = notesHeight();
            break;
        }
        for (const Flow::Note& n : flow.notes) {
            if (n.paragraph <= at + kEps || n.paragraph >= end - kEps || n.top >= without || called(n)) continue;
            if (!flow.hasContent(at, n.paragraph)) continue;
            decide(n.paragraph - at);
            notes = notesHeight();
        }
        if (shared && !last && !flow.hasContent(at, end)) return withoutText();
        sheet.pieces.push_back({at, end, above + used, 1});
        if (notes > 0) {
            const float scale = std::min(1.0f, std::max(8.0f, most - area) / notes);
            sheet.notesAt = full - area - notes * scale;
            float y = full - notes * scale;
            for (const Flow::Note& n : flow.notes) {
                if (n.top >= to || !called(n)) continue;
                sheet.notes.push_back({n.element, y, scale});
                y += n.height * scale;
            }
        }
        if (feet > 0) {
            float y = above + used + end - at;
            for (auto t = flow.tables.rbegin(); t != flow.tables.rend(); ++t) {   // the innermost first
                if (!open(*t)) continue;
                sheet.pieces.push_back({t->foot.top, t->foot.bottom, y, 1, true});
                y += t->foot.bottom - t->foot.top;
            }
        }
    }
    sheet.from = at;
    sheet.to = out.next.value_or(to);
    sheets.push_back(std::move(sheet));
    if (out.next) out.next = std::max(at + kEps, *out.next);
    return out;
}

} // namespace

void paginate(const Flow& flow, float from, float to, float width, const std::string& name, Side side,
              const std::function<PageStyle(const PageKind&)>& styleOf, std::vector<Sheet>& sheets) {
    const BeginSheet begin = [&](const std::vector<Sheet>& before, bool blank) {
        Sheet s;
        s.number = s.counter = int(before.size()) + 1;
        s.kind = {name, s.number == 1, (s.number % 2 == 0) != flow.leftFirst, blank};
        s.style = styleOf(s.kind);
        s.scale = width > 0 ? std::min(1.0f, s.style.contentWidth() / width) : 1.0f;
        return s;
    };
    if (std::any_of(flow.floats.begin(), flow.floats.end(), [&](const Flow::Float& f) { return f.box.top >= from - kEps && f.box.top < to; })) {
        PageCutter cutter;
        cutter.begin = [&](const std::vector<Sheet>& before) { return begin(before, false); };
        cutter.cut = [&](const Flow& of, float at, float end, Side on, float above, float below, std::vector<Sheet>& out) {
            return cutPage(of, at, end, on, above, below, begin, out);
        };
        return paginateFloats(flow, from, to, side, cutter, sheets);
    }
    for (float at = from;;) {
        const PageEnd end = cutPage(flow, at, to, side, 0, 0, begin, sheets);
        if (!end.next || *end.next >= to - kEps) return;
        at = *end.next;
        side = end.side;
    }
}

} // namespace bro::pdf::write
