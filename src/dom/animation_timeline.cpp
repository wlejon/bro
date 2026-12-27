#include "dom/animation_timeline.h"

#include "dom/css_interpolation.h"
#include "dom/css_transitions.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_scroll.h"
#include "dom/motion_path.h"
#include "dom/timeline_geometry.h"
#include "layout/box.h"
#include "layout/formatting_context.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace bro::dom {

using htmlayout::css::ComputedStyle;

namespace {

const std::string& styleValue(const Element* el, const char* prop) {
    static const std::string empty;
    const ComputedStyle& s = el->computedStyle();
    const auto it = s.find(prop);
    return it != s.end() ? it->second : empty;
}

bool isRangeName(const std::string& w) {
    return w == "cover" || w == "contain" || w == "entry" || w == "exit" || w == "entry-crossing" ||
           w == "exit-crossing" || w == "scroll";
}

bool isLengthPercentage(const std::string& w) {
    if (w.empty()) return false;
    const char c = w[0];
    return (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || w.rfind("calc(", 0) == 0 ||
           w.rfind("min(", 0) == 0 || w.rfind("max(", 0) == 0 || w.rfind("clamp(", 0) == 0;
}

// The entry of a comma list for item `i`: a shorter list repeats.
std::string listItem(const std::string& list, size_t i) {
    const std::vector<std::string> items = splitCSS(list);
    return items.empty() ? std::string() : items[i % items.size()];
}

// Where `name` stands in one of the element's *-timeline-name lists, or -1.
int nameIndex(const Element* el, const char* prop, const std::string& name) {
    const std::string& list = styleValue(el, prop);
    if (list.empty() || list.find(name) == std::string::npos) return -1;
    const std::vector<std::string> items = splitCSS(list);
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i] == name) return static_cast<int>(i);
    return -1;
}

bool declares(const Element* el, const std::string& name) {
    return nameIndex(el, "scroll-timeline-name", name) >= 0 || nameIndex(el, "view-timeline-name", name) >= 0;
}

// Whether the element's timeline-scope keeps `name` to itself and what is in it.
bool scopes(const Element* el, const std::string& name) {
    const std::string& scope = styleValue(el, "timeline-scope");
    if (scope.empty() || scope == "none") return false;
    if (scope == "all") return true;
    const std::vector<std::string> items = splitCSS(scope);
    return std::find(items.begin(), items.end(), name) != items.end();
}

// The last element, in tree order, of `nodes` and what is in them that declares
// the timeline `name`, but for what a scope of that name keeps in.
Element* lastDeclarer(const std::vector<Node*>& nodes, const std::string& name) {
    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
        if ((*it)->nodeType() != NodeType::Element) continue;
        Element* e = static_cast<Element*>(*it);
        if (scopes(e, name)) continue;
        if (Element* inside = lastDeclarer(e->childNodes(), name)) return inside;
        if (declares(e, name)) return e;
    }
    return nullptr;
}

// The element whose timeline `name` is, seen from `from`: itself or an
// ancestor that declares it, else the last that does in the nearest ancestor
// whose timeline-scope has the name, or in the document.
Element* findDeclarer(Element* from, const std::string& name) {
    for (Element* e = from; e; e = e->layoutParent()) {
        if (declares(e, name)) return e;
        if (scopes(e, name)) return lastDeclarer(e->childNodes(), name);
    }
    return lastDeclarer(from->document()->topLevelNodes(), name);
}

float fontSizeOf(const Element* el) {
    const float px = std::strtof(styleValue(el, "font-size").c_str(), nullptr);
    return px > 0 ? px : 16.0f;
}

}  // namespace

const char* axisName(TimelineAxis axis) {
    switch (axis) {
        case TimelineAxis::Inline: return "inline";
        case TimelineAxis::X: return "x";
        case TimelineAxis::Y: return "y";
        default: return "block";
    }
}

bool parseAxis(const std::string& word, TimelineAxis& out) {
    for (TimelineAxis a : {TimelineAxis::Block, TimelineAxis::Inline, TimelineAxis::X, TimelineAxis::Y}) {
        if (word != axisName(a)) continue;
        out = a;
        return true;
    }
    return false;
}

std::string TimelineRangeEdge::toString(bool start) const {
    if (normal) return "normal";
    if (name.empty()) return offset;
    // The default offset is left out, as CSS writes it.
    if (offset.empty() || offset == (start ? "0%" : "100%")) return name;
    return name + " " + offset;
}

bool parseRangeEdge(const std::string& text, TimelineRangeEdge& out) {
    out = {};
    const std::vector<std::string> words = splitValueWords(text);
    if (words.empty() || (words.size() == 1 && words[0] == "normal")) return true;
    out.normal = false;
    size_t i = 0;
    if (isRangeName(words[0])) out.name = words[i++];
    if (i < words.size() && isLengthPercentage(words[i])) out.offset = words[i++];
    if (i == words.size()) return true;
    out = {};
    return false;
}

ElementRef::ElementRef(Element* e) : el(e), nodeId(e ? e->nodeId() : 0), doc(e ? e->document() : nullptr) {}

Element* ElementRef::get() const {
    if (!el || !Document::isLiveDocument(doc)) return nullptr;
    Node* n = doc->resolveNode(el, nodeId);
    return n && doc->ownsNode(n) ? static_cast<Element*>(n) : nullptr;
}

ProgressTimeline::Found ProgressTimeline::find() const {
    Found f;
    Element* at = node.get();
    f.doc = at ? at->document() : node.doc;
    if (kind == Kind::None || !Document::isLiveDocument(f.doc)) return f;
    f.axis = axis;
    f.inset = inset;
    if (kind == Kind::Scroll) {
        if (scroller != Scroller::Root) {
            if (!at) return f;
            if (scroller == Scroller::Nearest) f.scroller = nearestScrollerOf(at, axis);
            else if (!scrollsViewport(at)) f.scroller = at;
        }
        f.kind = Kind::Scroll;
        return f;
    }
    if (!at) return f;
    if (kind == Kind::View) {
        f.subject = at;
    } else {
        Element* by = findDeclarer(at, name);
        if (!by) return f;
        if (const int i = nameIndex(by, "scroll-timeline-name", name); i >= 0) {
            f.axis = TimelineAxis::Block;
            parseAxis(listItem(styleValue(by, "scroll-timeline-axis"), static_cast<size_t>(i)), f.axis);
            if (!scrollsViewport(by)) f.scroller = by;
            f.kind = Kind::Scroll;
            return f;
        }
        const size_t i = static_cast<size_t>(std::max(0, nameIndex(by, "view-timeline-name", name)));
        f.axis = TimelineAxis::Block;
        parseAxis(listItem(styleValue(by, "view-timeline-axis"), i), f.axis);
        f.inset = listItem(styleValue(by, "view-timeline-inset"), i);
        f.subject = by;
    }
    // A subject with no box is in nothing that scrolls.
    if (inDisplayNoneSubtree(f.subject)) return f;
    f.scroller = nearestScrollerOf(f.subject, f.axis);
    f.kind = Kind::View;
    return f;
}

const ProgressTimeline::Sample& ProgressTimeline::sample() {
    last_ = {};
    const Found f = find();
    if (f.kind == Kind::None || !f.doc->documentElement()) return last_;
    const bool vertical = isVerticalAxis(f.axis, f.scroller, f.doc);

    Sample s;
    bool back = false;
    if (f.scroller) {
        // One named by script or by CSS may not scroll, or have no box.
        if (!scrollsOnAxis(f.scroller, vertical) || inDisplayNoneSubtree(f.scroller)) return last_;
        const htmlayout::layout::LayoutBox& b = f.scroller->layoutBox();
        s.scroll = vertical ? clampedScrollTopOf(f.scroller) : clampedScrollLeftOf(f.scroller);
        // Where it scrolls back from 0, all below is measured that way too.
        const ScrollRange range = scrollRangeOf(f.scroller, !vertical);
        back = range.min < 0.0f;
        s.max = range.length();
        if (back) s.scroll = -s.scroll;
        s.port = vertical ? b.contentRect.height + b.padding.top + b.padding.bottom
                          : b.contentRect.width + b.padding.left + b.padding.right;
    } else {
        // The page's extent, as the engine scrolls it: the root's margin box,
        // or as far as what overflows it reaches.
        const htmlayout::layout::LayoutBox& b = f.doc->documentElement()->layoutBox();
        const auto& reach = b.scrollBounds;
        float extent = vertical ? b.marginBox().height : b.marginBox().width;
        if (reach.width >= 0.0f) extent = std::max(extent, vertical ? reach.y + reach.height : reach.x + reach.width);
        s.scroll = vertical ? f.doc->viewportScrollY() : f.doc->viewportScrollX();
        s.port = vertical ? f.doc->layoutViewportHeight() : f.doc->layoutViewportWidth();
        s.max = std::max(0.0f, extent - s.port);
    }
    // With nothing to scroll there is no progress to make.
    if (s.port <= 0.0f || s.max < 0.5f) return last_;
    s.start = 0;
    s.end = s.max;
    s.fontSize = fontSizeOf(f.subject ? f.subject : f.scroller ? f.scroller : f.doc->documentElement());

    if (f.kind == Kind::View) {
        // `auto` insets are the scroller's scroll-padding.
        const std::vector<std::string> insets = splitValueWords(f.inset);
        const Element* padded = f.scroller ? f.scroller : f.doc->documentElement();
        auto insetOf = [&](size_t i, const char* padding) {
            std::string v = insets.empty() ? "auto" : insets[std::min(i, insets.size() - 1)];
            if (v == "auto") v = styleValue(padded, padding);
            return v.empty() || v == "auto" ? 0.0f : htmlayout::layout::resolveLength(v, s.port, s.fontSize);
        };
        const double nearEdge = insetOf(0, vertical != back ? (vertical ? "scroll-padding-top" : "scroll-padding-right")
                                                         : (vertical ? "scroll-padding-bottom" : "scroll-padding-left"));
        const double farEdge = s.port - insetOf(1, vertical != back ? (vertical ? "scroll-padding-bottom" : "scroll-padding-left")
                                                                  : (vertical ? "scroll-padding-top" : "scroll-padding-right"));

        const SubjectTrack track(f.subject, f.scroller, vertical);
        const auto meets = [&](double along, double place) {
            if (!back) return track.meets(along, place);
            const SubjectTrack::Meeting m = track.meets(track.size() - along, s.port - place);
            return SubjectTrack::Meeting{-m.latest, -m.earliest};
        };
        const SubjectTrack::Meeting inEnd = meets(track.size(), farEdge), outStart = meets(0, nearEdge);
        s.view = true;
        s.start = static_cast<float>(meets(0, farEdge).latest);
        s.end = static_cast<float>(meets(track.size(), nearEdge).earliest);
        s.inEndFirst = inEnd.earliest;
        s.inEndLast = inEnd.latest;
        s.outStartFirst = outStart.earliest;
        s.outStartLast = outStart.latest;
        if (s.end - s.start < 1e-3f) return last_;
    }
    s.active = true;
    last_ = s;
    last_.percent = percentOfOffset(s.scroll);
    return last_;
}

double ProgressTimeline::percentOfOffset(double offset) const {
    const double span = static_cast<double>(last_.end) - last_.start;
    if (!(span > 0)) return 0;
    if (offset == last_.end) return 100;
    return (offset - last_.start) / span * 100.0;
}

void ProgressTimeline::rangeOffsets(const std::string& range, double& from, double& to) const {
    const Sample& s = last_;
    from = s.start;
    to = s.end;
    if (range == "scroll") {
        from = 0;
        to = s.max;
        return;
    }
    if (!s.view || range.empty() || range == "cover") return;
    // All of it in view: from when the first of the two edges is reached (which
    // of them it is depends on the larger of subject and scrollport) to when
    // the second is left.
    const double containStart = std::min(s.inEndFirst, s.outStartFirst);
    const double containEnd = std::max(s.inEndLast, s.outStartLast);
    if (range == "contain") {
        from = containStart;
        to = containEnd;
    } else if (range == "entry") {
        to = containStart;
    } else if (range == "exit") {
        from = containEnd;
    } else if (range == "entry-crossing") {
        to = s.inEndFirst;
    } else if (range == "exit-crossing") {
        from = s.outStartLast;
    }
}

double ProgressTimeline::edgePercent(const TimelineRangeEdge& edge, bool start) const {
    if (edge.normal) return start ? 0 : 100;
    double from = 0, to = 0;
    rangeOffsets(edge.name, from, to);
    if (edge.offset.empty()) return percentOfOffset(start ? from : to);
    return percentOfOffset(
        from + htmlayout::layout::resolveLength(edge.offset, static_cast<float>(to - from), last_.fontSize));
}

double ProgressTimeline::rangePercent(const std::string& range, double fraction) const {
    double from = 0, to = 0;
    rangeOffsets(range, from, to);
    return percentOfOffset(from + (to - from) * fraction);
}

bool ProgressTimeline::percentWithin(const std::string& range, double& out) const {
    if (!isRangeName(range) || (!last_.view && range != "scroll")) return false;
    double from = 0, to = 0;
    rangeOffsets(range, from, to);
    if (!(to > from)) return false;
    out = (last_.scroll - from) / (to - from) * 100.0;
    return true;
}

Element* ProgressTimeline::sourceElement() const {
    const Found f = find();
    if (f.kind == Kind::None) return nullptr;
    return f.scroller ? f.scroller : f.doc->documentElement();
}

Element* ProgressTimeline::subjectElement() const { return find().subject; }

std::shared_ptr<ProgressTimeline> timelineFromCss(const std::string& text, Element* el) {
    if (text.empty() || text == "auto") return nullptr;
    auto t = std::make_shared<ProgressTimeline>();
    t->node = ElementRef(el);
    if (text.rfind("--", 0) == 0) {
        t->kind = ProgressTimeline::Kind::Named;
        t->name = text;
        return t;
    }
    const size_t open = text.find('(');
    if (open == std::string::npos || text.back() != ')') return t;  // none
    const std::string fn = text.substr(0, open);
    if (fn != "scroll" && fn != "view") return t;
    t->kind = fn == "scroll" ? ProgressTimeline::Kind::Scroll : ProgressTimeline::Kind::View;
    for (const std::string& w : splitValueWords(std::string_view(text).substr(open + 1, text.size() - open - 2))) {
        if (parseAxis(w, t->axis)) continue;
        if (fn == "view") {
            if (!t->inset.empty()) t->inset += ' ';
            t->inset += w;
        } else if (w == "root") {
            t->scroller = ProgressTimeline::Scroller::Root;
        } else if (w == "self") {
            t->scroller = ProgressTimeline::Scroller::Self;
        }
    }
    return t;
}

} // namespace bro::dom
