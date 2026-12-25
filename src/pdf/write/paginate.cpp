#include "pdf/write/paginate.h"

#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "dom/paged_content.h"
#include "dom/text_node.h"
#include "layout/draw_traversal.h"
#include "pdf/write/page_content.h"

#include <algorithm>
#include <cmath>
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
    Walker(Flow& flow, const dom::Element* root) : f_(flow), root_(root) {}

    void element(const dom::Element* el, float originY) {
        const Style& s = el->computedStyle();
        const auto& box = el->layoutBox();
        const std::string_view display = valueOf(s, "display"), position = valueOf(s, "position");
        if (display == "none" || box.clampHidden) return;
        if (const std::string_view role = valueOf(s, dom::kPagedRole); !role.empty() && el != root_) return apart(el, role, originY);
        if (position == "fixed" && el != root_) return;
        if (el != root_ && dom::hasAnyTransform(s)) {
            const dom::AbsoluteRect r = dom::absoluteBorderBox(el);
            add(f_.kept, r.y, r.y + r.height);
            add(f_.boxes, r.y, r.y + r.height);
            return;
        }
        const float content = originY + box.contentRect.y;
        const float top = content - box.padding.top - box.border.top, bottom = top + box.fullHeight();
        const bool flows = position != "absolute" && display != "inline" && display != "contents";
        const std::string outerName = name_;
        if (flows) enter(el, s, top - std::max(0.0f, box.margin.top), top);
        sets(el, s, top);

        if (decorated(el, s)) add(f_.boxes, top, bottom);
        if (isReplaced(el)) {
            line(top, bottom);
            add(f_.pictures, top, bottom);
        } else {
            if (display == "table-row" || avoids(breakOf(s, "break-inside", "page-break-inside"))) add(f_.kept, top, bottom);
            const float clipTop = clipTop_, clipBottom = clipBottom_;
            float inner = content;
            if (dom::elementClipsOverflow(el) && el->tagName() != "BODY" && el->tagName() != "HTML") {
                clipTop_ = std::max(clipTop_, top);
                clipBottom_ = std::min(clipBottom_, bottom);
                inner -= el->scrollTopValue();
            }
            const bool table = display == "table" || display == "inline-table";
            const size_t at = f_.tables.size();
            if (table) f_.tables.push_back({top, bottom, {}, {}});
            linesIn(el, box, inner);
            for (const dom::Node* child : el->composedChildNodes()) {
                if (child->nodeType() == dom::NodeType::Element) element(static_cast<const dom::Element*>(child), inner);
                else if (child->nodeType() == dom::NodeType::Text) text(static_cast<const dom::TextNode*>(child), inner);
            }
            if (table) tableParts(el, inner, f_.tables[at]);
            clipTop_ = clipTop;
            clipBottom_ = clipBottom;
        }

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
        for (const auto* list : {&f_.lines, &f_.boxes})
            for (const Flow::Span& s : *list) f_.bottom = std::max(f_.bottom, s.bottom);
        settle(f_.bottom - kEps);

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
            float paragraph = -1;
            if (valueOf(el->computedStyle(), "footnote-policy") == "block") {
                const dom::Element* in = el->layoutParent();
                while (in && in != root_ && valueOf(in->computedStyle(), "display") == "inline") in = in->layoutParent();
                if (in) paragraph = dom::absoluteBorderBox(in).y;
            }
            f_.notes.push_back({top, top + std::max(1.0f, call.contentRect.height), el, height, paragraph});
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

    void linesIn(const dom::Element* el, const htmlayout::layout::LayoutBox& box, float content) {
        const auto& lines = box.lineBoxes;
        const size_t n = lines.size();
        if (n == 0) return;
        for (const auto& l : lines) line(content + l.top, content + l.top + l.height);
        if (n < 2) return;
        const size_t orphans = std::min(n, size_t(linesOf(el, "orphans")));
        const size_t widows = std::min(n, size_t(linesOf(el, "widows")));
        const auto keep = [&](size_t a, size_t b) {
            if (b > a) add(f_.kept, content + lines[a].top, content + lines[b].top + lines[b].height);
        };
        keep(0, orphans - 1);
        keep(n - widows, n - 1);
    }

    void text(const dom::TextNode* node, float content) {
        const auto& box = node->layoutBox();
        for (const auto& run : box.textRuns)
            if (!run.text.empty()) line(content + run.y, content + run.y + run.height);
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
    float clipTop_ = -1e30f, clipBottom_ = 1e30f;
    std::optional<Flow::Break> pending_;   // after what was just left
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
    for (const auto* list : {&flow.lines, &flow.boxes}) {
        for (const Flow::Span& s : *list) {
            if (s.top >= cut - kEps) {
                next = std::min(next, s.top);
                break;   // (in order)
            }
            if (s.bottom > cut + kEps) return cut;
        }
    }
    if (next >= 1e30f) return std::nullopt;
    return std::max(cut, next);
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

Flow flowOf(dom::Element* root, float originY) {
    Flow flow;
    if (root) {
        Walker walker(flow, root);
        walker.element(root, originY);
        walker.finish();
        const std::string_view mode = valueOf(root->computedStyle(), "writing-mode");
        flow.leftFirst = mode == "vertical-rl" || mode == "sideways-rl" ||
                         (!mode.starts_with("vertical") && !mode.starts_with("sideways") && valueOf(root->computedStyle(), "direction") == "rtl");
    } else {
        flow.names.push_back({});
    }
    return flow;
}

void paginate(const Flow& flow, float from, float to, float width, const std::string& name, Side side,
              const std::function<PageStyle(const PageKind&)>& styleOf, std::vector<Sheet>& sheets) {
    const auto begin = [&](bool blank) {
        Sheet s;
        s.number = s.counter = int(sheets.size()) + 1;
        s.kind = {name, s.number == 1, (s.number % 2 == 0) != flow.leftFirst, blank};
        s.style = styleOf(s.kind);
        s.scale = width > 0 ? std::min(1.0f, s.style.contentWidth() / width) : 1.0f;
        return s;
    };
    for (float at = from;;) {
        const bool left = ((sheets.size() + 1) % 2 == 0) != flow.leftFirst;
        if (side != Side::Any && left != (side == Side::Left)) sheets.push_back(begin(true));
        side = Side::Any;
        Sheet sheet = begin(false);
        const float page = std::max(8.0f, sheet.style.contentHeight() / sheet.scale);

        float used = 0;
        for (const Flow::Table& t : flow.tables) {
            const float head = t.head.bottom - t.head.top;
            if (head <= 0 || at < t.head.bottom - kEps || at > t.bottom - 1 || used + head > page * 0.4f) continue;
            if (t.foot.bottom > t.foot.top && at >= t.foot.top - kEps) continue;
            sheet.pieces.push_back({t.head.top, t.head.bottom, used, 1, true});
            used += head;
        }

        // A picture no page is tall enough for has one to itself, made to fit.
        const Flow::Span* tall = nullptr;
        beginning(flow.pictures, at - 2 * kEps, at + page, [&](const Flow::Span& s) {
            if (!tall && s.bottom - s.top > page + 1 && s.bottom <= to + 1 && !flow.hasContent(at, s.top)) tall = &s;
        });

        const Flow::Break* forcedBreak = nullptr;
        for (const Flow::Break& b : flow.breaks) {
            if (b.cut <= at + kEps || !flow.hasContent(at, b.cut)) continue;
            if (b.cut < to - kEps) forcedBreak = &b;
            break;
        }

        bool last = false;
        std::optional<float> next;
        if (tall) {
            const float room = page - used;
            sheet.pieces.push_back({tall->top, tall->bottom, used, room / (tall->bottom - tall->top)});
            next = resumeAt(flow, tall->bottom);
        } else {
            float end = 0;
            const auto decide = [&](float room) {
                last = false;
                next.reset();
                side = Side::Any;
                if (forcedBreak && forcedBreak->cut <= at + room + kEps) {
                    end = forcedBreak->cut;
                    next = forcedBreak->start;
                    side = forcedBreak->side;
                } else if (to <= at + room + kEps) {
                    end = to;
                    last = true;
                } else {
                    end = cutAt(flow, at, at + room, page);
                    next = resumeAt(flow, end);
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
            sheet.pieces.push_back({at, end, used, 1});
            if (notes > 0) {
                const float scale = std::min(1.0f, std::max(8.0f, most - area) / notes);
                sheet.notesAt = page - area - notes * scale;
                float y = page - notes * scale;
                for (const Flow::Note& n : flow.notes) {
                    if (n.top >= to || !called(n)) continue;
                    sheet.notes.push_back({n.element, y, scale});
                    y += n.height * scale;
                }
            }
            if (feet > 0) {
                float y = used + end - at;
                for (auto t = flow.tables.rbegin(); t != flow.tables.rend(); ++t) {   // the innermost first
                    if (!open(*t)) continue;
                    sheet.pieces.push_back({t->foot.top, t->foot.bottom, y, 1, true});
                    y += t->foot.bottom - t->foot.top;
                }
            }
        }
        sheet.from = at;
        sheet.to = last || !next ? to : *next;
        sheets.push_back(std::move(sheet));
        if (last || !next || *next >= to - kEps) return;
        at = std::max(at + kEps, *next);
    }
}

} // namespace bro::pdf::write
