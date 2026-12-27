#include "dom/scroll_motion.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_scroll.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/formatting_context.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace bro::dom {

namespace {

// A person's scroll has ended when nothing has moved for this long.
constexpr float kUserQuietMs = 100.0f;
// `proximity` draws a scroll that ends within this share of the view.
constexpr float kProximity = 0.3f;

std::string styleOf(const Element* el, const char* name) {
    const auto& cs = el->computedStyle();
    const auto it = cs.find(name);
    return it == cs.end() ? std::string() : it->second;
}

std::vector<std::string> words(const std::string& text) {
    std::istringstream in(text);
    std::vector<std::string> out;
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

AbsolutePoint offsetOf(const Document& doc, const Element* el) {
    if (!el) return {0.0f, doc.viewportScrollY()};
    return {el->scrollLeftValue(), el->scrollTopValue()};
}

// Short for a short way, and never long.
float durationFor(float distance) { return std::clamp(120.0f + 14.0f * std::sqrt(distance), 120.0f, 600.0f); }

struct Snap {
    float at = 0;
    bool stop = false;   // scroll-snap-stop: always
    const Element* el = nullptr;
};

// The one of `snaps` that rests at `at`, the innermost of several.
const Element* snapAt(const std::vector<Snap>& snaps, float at) {
    const auto inside = [](const Node* n, const Element* outer) {
        while (n && n != outer) n = n->parentNode();
        return n != nullptr;
    };
    const Element* found = nullptr;
    for (const Snap& s : snaps)
        if (std::abs(s.at - at) < 1.0f && (!found || inside(s.el, found))) found = s.el;
    return found;
}

// One axis: where a scroller at rest at `at`, moved there from `start`, goes.
float choose(std::vector<Snap>& snaps, float at, float start, float viewLen, bool mandatory, bool user) {
    if (snaps.empty()) return at;
    std::sort(snaps.begin(), snaps.end(), [](const Snap& a, const Snap& b) { return a.at < b.at; });
    const float way = user ? at - start : 0.0f;
    // The first one passed that says stop.
    if (way > 1.0f) {
        for (const Snap& s : snaps)
            if (s.stop && s.at > start + 1.0f && s.at <= at) return s.at;
    } else if (way < -1.0f) {
        for (auto s = snaps.rbegin(); s != snaps.rend(); ++s)
            if (s->stop && s->at < start - 1.0f && s->at >= at) return s->at;
    }
    const Snap* best = &snaps.front();
    for (const Snap& s : snaps)
        if (std::abs(s.at - at) < std::abs(best->at - at)) best = &s;
    if (!mandatory) return std::abs(best->at - at) <= kProximity * viewLen ? best->at : at;
    // A turn of the wheel that falls short of halfway still goes on to the
    // next one, not back to where it began.
    if (std::abs(best->at - start) < 1.0f && std::abs(way) > 1.0f) {
        if (way > 0.0f) {
            for (const Snap& s : snaps) if (s.at > start + 1.0f) return s.at;
        } else {
            for (auto s = snaps.rbegin(); s != snaps.rend(); ++s) if (s->at < start - 1.0f) return s->at;
        }
    }
    return best->at;
}

}  // namespace

ScrollInsets scrollInsets(const Element* el, const char* prefix, float w, float h) {
    const auto& cs = el->computedStyle();
    float fontSize = 16.0f;
    if (auto fs = cs.find("font-size"); fs != cs.end())
        fontSize = htmlayout::layout::resolveLength(fs->second, 16.0f, 16.0f);
    auto side = [&](const char* name, float basis) {
        auto it = cs.find(std::string(prefix) + name);
        if (it == cs.end() || it->second.empty() || it->second == "auto") return 0.0f;
        return htmlayout::layout::resolveLength(it->second, basis, fontSize);
    };
    return {side("top", h), side("right", w), side("bottom", h), side("left", w)};
}

ScrollMotion::Scroll* ScrollMotion::find(const Element* el) {
    for (Scroll& s : scrolls_) if (s.el == el) return &s;
    return nullptr;
}

ScrollMotion::Scroll& ScrollMotion::entry(Element* el, float x, float y) {
    if (Scroll* s = find(el)) return *s;
    Scroll s;
    s.el = el;
    s.startX = s.x = x;
    s.startY = s.y = y;
    scrolls_.push_back(s);
    return scrolls_.back();
}

void ScrollMotion::noteMoved(Element* el, float x, float y) {
    Scroll& s = entry(el, x, y);
    s.quietMs = 0.0f;
}

void ScrollMotion::noteUserScroll(Element* el) {
    if (Scroll* s = find(el)) {
        s->user = true;
        s->snapped = false;
        s->moving = false;
    }
}

void ScrollMotion::forget(const Element* el) {
    std::erase_if(scrolls_, [&](const Scroll& s) { return s.el == el; });
}

void ScrollMotion::aim(Scroll& s, float left, float top) {
    const AbsolutePoint at = offsetOf(doc_, s.el);
    s.speedX = s.speedY = 0.0f;
    if (s.moving && s.duration > 0.0f) {
        const float u = std::min(1.0f, s.t / s.duration);
        const float ease = 6.0f * u * (1.0f - u) / s.duration, carry = 1.0f - 4.0f * u + 3.0f * u * u;
        s.speedX = (s.toX - s.fromX) * ease + s.speedX * carry;
        s.speedY = (s.toY - s.fromY) * ease + s.speedY * carry;
    }
    s.fromX = s.x = at.x;
    s.fromY = s.y = at.y;
    s.toX = left;
    s.toY = top;
    s.t = 0.0f;
    s.duration = durationFor(std::hypot(left - at.x, top - at.y));
    s.moving = true;
}

void ScrollMotion::start(Element* el, float left, float top) {
    const AbsolutePoint at = offsetOf(doc_, el);
    Scroll& s = entry(el, at.x, at.y);
    s.user = false;
    ScrollFrame view;
    view.viewportH = viewportH_;
    view.viewportMaxY = viewportMaxY_;
    const AbsolutePoint to = snapped(s, left, top, view);
    if (std::hypot(to.x - at.x, to.y - at.y) < 0.5f && !s.moving) {
        forget(el);   // it is there: nothing moves, and nothing ends
        return;
    }
    s.snapped = true;
    aim(s, to.x, to.y);
}

void ScrollMotion::place(Element* el, float x, float y, const ScrollFrame& frame) {
    if (!el) {
        if (frame.scrollViewport) frame.scrollViewport(y);
        return;
    }
    if (x != el->scrollLeftValue()) setElementScrollLeft(el, x);
    if (y != el->scrollTopValue()) setElementScrollTop(el, y);
}

bool ScrollMotion::snaps(const Element* el) const {
    const Element* scroller = el ? el : doc_.documentElement();
    if (!scroller) return false;
    const std::string type = styleOf(scroller, "scroll-snap-type");
    return !type.empty() && type != "none";
}

AbsolutePoint ScrollMotion::snapped(const Scroll& s, float x, float y, const ScrollFrame& frame, Targets* targets) const {
    const Element* scroller = s.el ? s.el : doc_.documentElement();
    if (!scroller) return {x, y};
    const std::vector<std::string> type = words(styleOf(scroller, "scroll-snap-type"));
    if (type.empty() || type[0] == "none") return {x, y};
    const bool onX = s.el && (type[0] == "x" || type[0] == "inline" || type[0] == "both");
    const bool onY = type[0] == "y" || type[0] == "block" || type[0] == "both";
    const bool mandatory = type.size() > 1 && type[1] == "mandatory";

    const AbsolutePoint now = offsetOf(doc_, s.el);
    const AbsoluteRect view = s.el ? absoluteContentBox(s.el)
                                   : AbsoluteRect{0.0f, now.y, doc_.layoutViewportWidth(), frame.viewportH};
    const ScrollRange rangeX = s.el ? scrollRangeOf(s.el, true) : ScrollRange{};
    const ScrollRange rangeY = s.el ? scrollRangeOf(s.el, false) : ScrollRange{0.0f, frame.viewportMaxY};
    const ScrollInsets pad = scrollInsets(scroller, "scroll-padding-", view.width, view.height);

    std::vector<Snap> xs, ys;
    const Element *coveredX = nullptr, *coveredY = nullptr;
    const auto offer = [](std::vector<Snap>& into, const Element*& covered, const Element* el, const std::string& align, bool stop,
                          float from, float len, float viewLen, float padStart, float padEnd, const ScrollRange& range, float rest) {
        if (align == "none" || align.empty()) return;
        const float room = viewLen - padStart - padEnd;
        float at = from - padStart;
        if (align == "center") at = from + len * 0.5f - padStart - room * 0.5f;
        else if (align == "end") at = from + len - padStart - room;
        at = std::round(at * 64.0f) / 64.0f;   // not the last bits of the boxes' sums
        into.push_back({range.clamp(at), stop, el});
        // One larger than the view may rest anywhere it fills it.
        if (len > room && rest >= from - padStart && rest <= from + len - padStart - room) covered = el;
    };
    // From right to left it starts at the right.
    const bool rtl = styleOf(scroller, "direction") == "rtl";
    const auto sideX = [rtl](const std::string& align) {
        return !rtl ? align : align == "start" ? std::string("end") : align == "end" ? std::string("start") : align;
    };
    const auto visit = [&](auto&& self, const Element* parent) -> void {
        for (const Node* n : parent->childNodes()) {
            if (n->nodeType() != NodeType::Element) continue;
            const auto* el = static_cast<const Element*>(n);
            const std::vector<std::string> align = words(styleOf(el, "scroll-snap-align"));
            if (!align.empty() && !(align.size() == 1 && align[0] == "none")) {
                const AbsoluteRect r = absoluteBorderBox(el);
                const ScrollInsets m = scrollInsets(el, "scroll-margin-", 0.0f, 0.0f);
                const bool stop = styleOf(el, "scroll-snap-stop") == "always";
                if (onY) offer(ys, coveredY, el, align[0], stop, r.y - view.y + now.y - m.t, r.height + m.t + m.b, view.height, pad.t, pad.b, rangeY, y);
                if (onX) offer(xs, coveredX, el, sideX(align.back()), stop, r.x - view.x + now.x - m.l, r.width + m.l + m.r, view.width, pad.l, pad.r, rangeX, x);
            }
            // What is inside another scroller snaps in that one.
            if (!elementClipsOverflow(el)) self(self, el);
        }
    };
    visit(visit, scroller);
    const AbsolutePoint to{coveredX ? x : choose(xs, x, s.startX, view.width, mandatory, s.user),
                           coveredY ? y : choose(ys, y, s.startY, view.height, mandatory, s.user)};
    if (targets) {
        const auto named = [](const Element* el) { return el ? Target{const_cast<Element*>(el), el->nodeId()} : Target{}; };
        targets->x = named(coveredX ? coveredX : snapAt(xs, to.x));
        targets->y = named(coveredY ? coveredY : snapAt(ys, to.y));
    }
    return to;
}

ScrollMotion::Rest& ScrollMotion::restOf(const Scroll& s, const ScrollFrame& frame) {
    const Target scroller = s.el ? Target{s.el, s.el->nodeId()} : Target{};
    for (Rest& r : rests_) if (r.scroller == scroller) return r;
    std::erase_if(rests_, [&](const Rest& r) { return r.scroller.el && !doc_.resolveNode(r.scroller.el, r.scroller.id); });
    Rest r;
    r.scroller = scroller;
    if (snaps(s.el)) {
        // Its first scroll seen: it rested where that began.
        Scroll before = s;
        before.user = false;
        snapped(before, s.startX, s.startY, frame, &r.at);
        r.heading = r.at;
    }
    rests_.push_back(r);
    return rests_.back();
}

void ScrollMotion::tell(const Scroll& s, float x, float y, const ScrollFrame& frame, bool arrived) {
    Rest& rest = restOf(s, frame);
    const AbsolutePoint now = offsetOf(doc_, s.el);
    if (now.x != s.startX) rest.wayX = now.x > s.startX ? 1 : -1;
    if (now.y != s.startY) rest.wayY = now.y > s.startY ? 1 : -1;
    if (!snaps(s.el)) return;
    Targets on;
    snapped(s, x, y, frame, &on);
    if (on == (arrived ? rest.at : rest.heading)) return;
    rest.heading = on;
    if (arrived) {
        rest.at = on;
        if (doc_.cascade().usesScrollState()) doc_.markDirty();
    }
    SnapEvent evt(arrived ? "scrollsnapchange" : "scrollsnapchanging", s.el == nullptr);
    evt.setIsTrusted(true);
    evt.setSnapTargets(on.y.el, on.x.el);
    if (s.el) dispatchDomEvent(s.el, evt);
    else dispatchDocumentEvent(&doc_, evt);
}

void ScrollMotion::snappedOn(const Element* el, bool& x, bool& y) const {
    x = y = false;
    for (const Rest& r : rests_) {
        if (r.at.x.el == el && r.at.x.id == el->nodeId()) x = true;
        if (r.at.y.el == el && r.at.y.id == el->nodeId()) y = true;
    }
}

void ScrollMotion::lastWay(const Element* el, int& x, int& y) const {
    x = y = 0;
    const bool viewport = el == doc_.documentElement();
    for (const Rest& r : rests_) {
        if (viewport ? r.scroller.el != nullptr : r.scroller.el != el || r.scroller.id != el->nodeId()) continue;
        x = r.wayX;
        y = r.wayY;
    }
}

void ScrollMotion::step(size_t at, const ScrollFrame& frame) {
    Scroll& s = scrolls_[at];
    Element* const el = s.el;
    const AbsolutePoint now = offsetOf(doc_, el);
    if (s.moving) {
        if (std::abs(now.x - s.x) > 0.5f || std::abs(now.y - s.y) > 0.5f) {
            s.moving = false;   // something else scrolled it: that stands
            return;
        }
        s.t += frame.dtMs;
        const float u = std::min(1.0f, s.t / s.duration);
        const float left = (1.0f - u) * (1.0f - u) * (1.0f + 2.0f * u), carry = u * (1.0f - u) * (1.0f - u) * s.duration;
        s.moving = u < 1.0f;
        const float x = s.moving ? s.toX + (s.fromX - s.toX) * left + s.speedX * carry : s.toX;
        const float y = s.moving ? s.toY + (s.fromY - s.toY) * left + s.speedY * carry : s.toY;
        place(el, x, y, frame);   // its listeners may start or end others
        if (Scroll* still = find(el)) {
            const AbsolutePoint put = offsetOf(doc_, el);
            still->x = put.x;
            still->y = put.y;
        }
        return;
    }
    s.quietMs += frame.dtMs;
    if (el ? frame.held == el : frame.viewportHeld) return;
    if (s.user && s.quietMs < kUserQuietMs) return;
    const Scroll ended = s;
    if (!s.snapped) {
        s.snapped = true;
        const AbsolutePoint to = snapped(s, now.x, now.y, frame);
        if (std::abs(to.x - now.x) > 0.5f || std::abs(to.y - now.y) > 0.5f) {
            if (s.user) {
                aim(s, to.x, to.y);
                return;
            }
            place(el, to.x, to.y, frame);   // its listeners may change scrolls_
        }
    }
    const bool moved = std::abs(now.x - ended.startX) > 0.0f || std::abs(now.y - ended.startY) > 0.0f || ended.user;
    forget(el);
    if (!moved) return;
    const AbsolutePoint rest = offsetOf(doc_, el);
    tell(ended, rest.x, rest.y, frame, /*arrived=*/true);
    if (el && !doc_.ownsNode(el)) return;
    if (Element* target = el ? el : doc_.documentElement()) dispatchScroll(target, "scrollend");
}

void ScrollMotion::tick(const ScrollFrame& frame) {
    viewportH_ = frame.viewportH;
    viewportMaxY_ = frame.viewportMaxY;
    if (scrolls_.empty()) return;
    std::erase_if(scrolls_, [&](const Scroll& s) { return s.el && !doc_.ownsNode(s.el); });
    std::vector<Element*> all;
    for (const Scroll& s : scrolls_) all.push_back(s.el);
    for (Element* el : all) {
        if (el && !doc_.ownsNode(el)) continue;
        if (const Scroll* s = find(el)) {
            const AbsolutePoint now = offsetOf(doc_, el);
            const Scroll under = *s;
            tell(under, under.moving ? under.toX : now.x, under.moving ? under.toY : now.y, frame, /*arrived=*/false);
            if (el && !doc_.ownsNode(el)) continue;
        }
        for (size_t i = 0; i < scrolls_.size(); ++i) {
            if (scrolls_[i].el != el) continue;
            step(i, frame);
            break;
        }
    }
}

}  // namespace bro::dom
