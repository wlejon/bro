// Scroll-driven animations from script: ScrollTimeline and ViewTimeline, and
// what an Animation has of its timeline (timeline, rangeStart, rangeEnd, times
// in percent). The timelines themselves are dom::ProgressTimeline.

#include "bronze_host/host_web_animations_internal.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "dom/animation_timeline.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/web_animations.h"
#include "engine/engine.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>

namespace bro::bronze_host {

namespace {

HostClass g_scrollTimelineClass;
HostClass g_viewTimelineClass;
HostClass g_unitValueClass;

struct TimelineState {
    std::shared_ptr<dom::ProgressTimeline> timeline;
};

struct UnitState {
    double value = 0;
    std::string unit;
};

const char* unitSuffix(const std::string& unit) {
    if (unit == "percent") return "%";
    if (unit == "number") return "";
    return unit.c_str();
}

Value makeTimelineValue(std::shared_ptr<dom::ProgressTimeline> timeline, bool view) {
    auto* st = new TimelineState{std::move(timeline)};
    return (view ? g_viewTimelineClass : g_scrollTimelineClass).make(st, [](void* p) {
        delete static_cast<TimelineState*>(p);
    });
}

dom::ProgressTimeline* timelineOf(Value self) {
    auto* st = static_cast<TimelineState*>(g_scrollTimelineClass.unwrap(self));
    return st ? st->timeline.get() : nullptr;
}

// The timeline's place now, with the layout it is measured in brought up to
// date.
const dom::ProgressTimeline::Sample* sampleNow(Value self) {
    dom::ProgressTimeline* t = timelineOf(self);
    engine::Engine* eng = hostEngine();
    if (!t || !eng) return nullptr;
    if (dom::Element* el = t->node.get()) eng->flushLayoutForRead(el->document());
    const dom::ProgressTimeline::Sample& s = t->sample();
    return s.active ? &s : nullptr;
}

Value elementOrNull(dom::Element* el) { return el ? hostElementValue(el) : ev::null(); }

// A CSSUnitValue, or an object shaped as one.
bool readUnitValue(Value v, double& value, std::string& unit) {
    if (!ev::isObject(v)) return false;
    const Value n = ev::getProperty(v, "value");
    if (!ev::isNumber(n)) return false;
    value = ev::toDouble(n);
    const Value u = ev::getProperty(v, "unit");
    if (!ev::isString(u)) return false;
    unit = ev::toUtf8(u);
    return true;
}

// A length or percentage as CSS text: a CSSUnitValue, or the text itself.
bool readLength(Value v, std::string& out) {
    if (ev::isString(v)) {
        out = ev::toUtf8(v);
        return true;
    }
    double value = 0;
    std::string unit;
    if (!readUnitValue(v, value, unit) || !std::isfinite(value)) return false;
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.9g", value);
    out = buf + std::string(unitSuffix(unit));
    return true;
}

// "25%" as a CSSUnitValue; what is not one number and a unit, as its text.
Value lengthValue(const std::string& text) {
    char* end = nullptr;
    const double v = std::strtod(text.c_str(), &end);
    if (end == text.c_str()) return ev::fromUtf8(text);
    const std::string unit(end);
    for (char c : unit)
        if (!std::isalpha(static_cast<unsigned char>(c)) && c != '%') return ev::fromUtf8(text);
    return makeUnitValue(v, unit == "%" ? "percent" : unit.empty() ? "number" : unit.c_str());
}

bool readAxis(Value options, dom::ProgressTimeline& t) {
    const Value axis = ev::getProperty(options, "axis");
    return ev::isUndefined(axis) || (ev::isString(axis) && dom::parseAxis(ev::toUtf8(axis), t.axis));
}

Value scrollTimelineConstructor(Value, std::span<const Value> a) {
    auto t = std::make_shared<dom::ProgressTimeline>();
    t->kind = dom::ProgressTimeline::Kind::Scroll;
    t->scroller = dom::ProgressTimeline::Scroller::Root;
    if (dom::Document* doc = currentHostDocument()) t->node = dom::ElementRef(doc->documentElement());
    if (hasArg(a, 0) && ev::isObject(a[0])) {
        if (!readAxis(a[0], *t)) return ev::throwTypeError("ScrollTimeline: axis must be block, inline, x or y");
        const Value source = ev::getProperty(a[0], "source");
        if (ev::isNull(source)) {
            t->kind = dom::ProgressTimeline::Kind::None;
        } else if (!ev::isUndefined(source)) {
            HostNodeState* st = hostNodeStateOfValue(source);
            if (!st || !st->el) return ev::throwTypeError("ScrollTimeline: source must be an Element");
            t->scroller = dom::ProgressTimeline::Scroller::Self;
            t->node = dom::ElementRef(st->el);
        }
    }
    return makeTimelineValue(std::move(t), false);
}

Value viewTimelineConstructor(Value, std::span<const Value> a) {
    auto t = std::make_shared<dom::ProgressTimeline>();
    if (hasArg(a, 0) && ev::isObject(a[0])) {
        if (!readAxis(a[0], *t)) return ev::throwTypeError("ViewTimeline: axis must be block, inline, x or y");
        const Value subject = ev::getProperty(a[0], "subject");
        if (!ev::isUndefined(subject) && !ev::isNull(subject)) {
            HostNodeState* st = hostNodeStateOfValue(subject);
            if (!st || !st->el) return ev::throwTypeError("ViewTimeline: subject must be an Element");
            t->kind = dom::ProgressTimeline::Kind::View;
            t->node = dom::ElementRef(st->el);
        }
        const Value inset = ev::getProperty(a[0], "inset");
        if (hostIsArray(inset)) {
            for (uint32_t i = 0; i < 2; ++i) {
                const Value item = ev::getElement(inset, i);
                if (i == 1 && ev::isUndefined(item)) break;
                std::string one;
                if (!readLength(item, one)) return ev::throwTypeError("ViewTimeline: inset must be lengths or 'auto'");
                t->inset += (i ? " " : "") + one;
            }
        } else if (!ev::isUndefined(inset) && !readLength(inset, t->inset)) {
            return ev::throwTypeError("ViewTimeline: inset must be a string or an array of lengths");
        }
    }
    return makeTimelineValue(std::move(t), true);
}

Value unitValueConstructor(Value, std::span<const Value> a) {
    if (!hasArg(a, 0) || !hasArg(a, 1) || !ev::isString(a[1]))
        return ev::throwTypeError("CSSUnitValue: a number and a unit are needed");
    return makeUnitValue(numAt(a, 0), ev::toUtf8(a[1]).c_str());
}

void decorateScrollTimeline(ObjectBuilder& b) {
    b.accessor("source", [](Value self, std::span<const Value>) -> Value {
        dom::ProgressTimeline* t = timelineOf(self);
        if (!t) return ev::null();
        // A source that does not scroll now is still the source.
        if (t->kind == dom::ProgressTimeline::Kind::Scroll && t->scroller == dom::ProgressTimeline::Scroller::Self)
            return elementOrNull(t->node.get());
        return elementOrNull(t->sourceElement());
    }, nullptr);
    b.accessor("axis", [](Value self, std::span<const Value>) -> Value {
        dom::ProgressTimeline* t = timelineOf(self);
        return ev::fromUtf8(dom::axisName(t ? t->axis : dom::TimelineAxis::Block));
    }, nullptr);
    b.accessor("currentTime", [](Value self, std::span<const Value>) -> Value {
        const auto* s = sampleNow(self);
        return s ? makeUnitValue(s->percent, "percent") : ev::null();
    }, nullptr);
    b.accessor("duration", [](Value, std::span<const Value>) -> Value { return makeUnitValue(100, "percent"); }, nullptr);
}

void decorateViewTimeline(ObjectBuilder& b) {
    b.accessor("subject", [](Value self, std::span<const Value>) -> Value {
        dom::ProgressTimeline* t = timelineOf(self);
        if (!t) return ev::null();
        return elementOrNull(t->kind == dom::ProgressTimeline::Kind::Named ? t->subjectElement() : t->node.get());
    }, nullptr);
    b.accessor("startOffset", [](Value self, std::span<const Value>) -> Value {
        const auto* s = sampleNow(self);
        return s ? makeUnitValue(s->start, "px") : ev::null();
    }, nullptr);
    b.accessor("endOffset", [](Value self, std::span<const Value>) -> Value {
        const auto* s = sampleNow(self);
        return s ? makeUnitValue(s->end, "px") : ev::null();
    }, nullptr);
}

void decorateUnitValue(ObjectBuilder& b) {
    b.accessor("value",
               [](Value self, std::span<const Value>) -> Value {
                   auto* u = static_cast<UnitState*>(g_unitValueClass.unwrap(self));
                   return ev::fromDouble(u ? u->value : 0.0);
               },
               [](Value self, std::span<const Value> a) -> Value {
                   if (auto* u = static_cast<UnitState*>(g_unitValueClass.unwrap(self))) u->value = numAt(a, 0);
                   return ev::undefined();
               });
    b.accessor("unit", [](Value self, std::span<const Value>) -> Value {
        auto* u = static_cast<UnitState*>(g_unitValueClass.unwrap(self));
        return ev::fromUtf8(u ? u->unit : std::string());
    }, nullptr);
    b.def("toString", 0, [](Value self, std::span<const Value>) -> Value {
        auto* u = static_cast<UnitState*>(g_unitValueClass.unwrap(self));
        if (!u) return ev::fromUtf8("");
        char buf[48];
        std::snprintf(buf, sizeof buf, "%.6g", u->value);
        return ev::fromUtf8(buf + std::string(unitSuffix(u->unit)));
    });
}

// An Animation's record, and the manager holding it.
struct Held {
    AnimationState* st = nullptr;
    engine::Engine* eng = nullptr;
    dom::WebAnimationManager* mgr = nullptr;
    dom::WebAnimation* rec = nullptr;
};

Held heldBy(Value self) {
    Held h;
    h.st = animationStateOf(self);
    h.eng = hostEngine();
    if (h.st && h.eng) h.mgr = h.eng->webAnimationManagerOf(h.st->id);
    if (h.mgr) h.rec = h.mgr->find(h.st->id);
    return h;
}

void moved(const Held& h) {
    if (dom::Element* el = h.mgr->resolveElement(*h.rec)) el->markDirty();
}

Value rangeValue(const dom::TimelineRangeEdge& edge, bool start) {
    if (edge.normal) return ev::fromUtf8("normal");
    ObjectBuilder o;
    o.set("rangeName", edge.name.empty() ? ev::null() : ev::fromUtf8(edge.name));
    o.set("offset", lengthValue(!edge.offset.empty() ? edge.offset : start ? "0%" : "100%"));
    return o.get();
}

Value setRangeEdge(Value self, std::span<const Value> a, bool start) {
    dom::TimelineRangeEdge edge;
    if (!parseRangeValue(argAt(a, 0), edge)) return ev::throwTypeError("Animation: not an animation range");
    const Held h = heldBy(self);
    if (!h.rec) return ev::undefined();
    if (h.rec->isCssAnimation) h.rec->cssTimingOverride |= start ? dom::kTimingRangeStart : dom::kTimingRangeEnd;
    h.mgr->setRange(*h.rec, start ? edge : h.rec->rangeStart, start ? h.rec->rangeEnd : edge);
    moved(h);
    return ev::undefined();
}

}  // namespace

Value makeUnitValue(double value, const char* unit) {
    return g_unitValueClass.make(new UnitState{value, unit}, [](void* p) { delete static_cast<UnitState*>(p); });
}

Value animationTimeValue(const dom::WebAnimation& rec, double time) {
    return rec.timeline ? makeUnitValue(time, "percent") : ev::fromDouble(time);
}

bool readAnimationTime(Value v, const dom::WebAnimation& rec, double& out) {
    if (ev::isNumber(v)) {
        out = ev::toDouble(v);
        return !rec.timeline && std::isfinite(out);
    }
    std::string unit;
    if (!readUnitValue(v, out, unit) || !std::isfinite(out)) return false;
    if (rec.timeline) return unit == "percent";
    if (unit == "s") out *= 1000.0;
    return unit == "ms" || unit == "s";
}

bool parseRangeValue(Value v, dom::TimelineRangeEdge& out) {
    out = {};
    if (ev::isUndefined(v)) return true;
    std::string text;
    if (ev::isObject(v)) {
        double value = 0;
        std::string unit;
        if (readUnitValue(v, value, unit)) {
            if (!readLength(v, text)) return false;
        } else {
            const Value name = ev::getProperty(v, "rangeName");
            if (ev::isString(name) && ev::toUtf8(name) != "none") text = ev::toUtf8(name);
            const Value offset = ev::getProperty(v, "offset");
            std::string at;
            if (!ev::isUndefined(offset) && !ev::isNull(offset) && !readLength(offset, at)) return false;
            if (!at.empty()) text += (text.empty() ? "" : " ") + at;
        }
    } else if (ev::isString(v)) {
        text = ev::toUtf8(v);
    } else {
        return false;
    }
    return !text.empty() && dom::parseRangeEdge(text, out);
}

bool parseKeyframeRange(Value v, dom::WebAnimKeyframe& kf, double& offset) {
    // A number beside a rangeName is a fraction, as a keyframe's own offset is.
    if (ev::isObject(v)) {
        const Value n = ev::getProperty(v, "offset");
        const Value name = ev::getProperty(v, "rangeName");
        if (ev::isNumber(n) && ev::isString(name)) {
            dom::TimelineRangeEdge edge;
            if (!dom::parseRangeEdge(ev::toUtf8(name), edge) || edge.name.empty()) return false;
            kf.rangeName = edge.name;
            kf.rangeOffset = static_cast<float>(ev::toDouble(n));
            kf.placed = false;
            return std::isfinite(kf.rangeOffset);
        }
    }
    dom::TimelineRangeEdge edge;
    if (!parseRangeValue(v, edge) || edge.normal) return false;
    double fraction = 0;
    if (!edge.offset.empty()) {
        char* end = nullptr;
        fraction = std::strtod(edge.offset.c_str(), &end) / 100.0;
        if (end == edge.offset.c_str() || std::string(end) != "%") return false;
    }
    if (edge.name.empty()) {
        offset = fraction;
        return true;
    }
    kf.rangeName = edge.name;
    kf.rangeOffset = static_cast<float>(fraction);
    kf.placed = false;
    return true;
}

Value keyframeRangeValue(const dom::WebAnimKeyframe& kf) {
    ObjectBuilder o;
    o.set("rangeName", ev::fromUtf8(kf.rangeName));
    o.set("offset", makeUnitValue(kf.rangeOffset * 100.0, "percent"));
    return o.get();
}

bool parseTimelineValue(Value v, std::shared_ptr<dom::ProgressTimeline>& out) {
    out.reset();
    if (ev::isUndefined(v)) return true;
    if (ev::isNull(v)) {
        // No timeline: one that is never active.
        out = std::make_shared<dom::ProgressTimeline>();
        return true;
    }
    if (auto* st = static_cast<TimelineState*>(g_scrollTimelineClass.unwrap(v))) {
        out = st->timeline;
        return true;
    }
    return isDocumentTimeline(v);
}

void attachTimeline(Value animation, Value timelineValue, std::shared_ptr<dom::ProgressTimeline> timeline) {
    const Held h = heldBy(animation);
    if (!h.rec) return;
    h.st->timelineOf = timeline;
    h.st->timeline.set(timeline && ev::isObject(timelineValue) ? timelineValue : ev::undefined());
    h.mgr->setTimeline(*h.rec, std::move(timeline), h.eng->clock().now());
    h.st->finishDelivered = false;
    if (h.rec->state == dom::WebAnimState::Running) pinAnimation(h.st);
    moved(h);
}

void decorateAnimationTimeline(ObjectBuilder& b) {
    b.accessor("timeline",
               [](Value self, std::span<const Value>) -> Value {
                   const Held h = heldBy(self);
                   if (!h.rec || !h.rec->timeline) return documentTimelineValue();
                   const std::shared_ptr<dom::ProgressTimeline> t = h.rec->timeline;
                   if (h.st->timelineOf == t && !ev::isUndefined(h.st->timeline.get())) return h.st->timeline.get();
                   if (t->kind == dom::ProgressTimeline::Kind::None) return ev::null();
                   // One from animation-timeline, seen through an object of its own.
                   const bool view = t->subjectElement() != nullptr;
                   if (!view && !t->sourceElement()) return ev::null();
                   const Value made = makeTimelineValue(t, view);
                   h.st->timelineOf = t;
                   h.st->timeline.set(made);
                   return made;
               },
               [](Value self, std::span<const Value> a) -> Value {
                   std::shared_ptr<dom::ProgressTimeline> t;
                   if (!parseTimelineValue(argAt(a, 0), t))
                       return ev::throwTypeError("Animation.timeline: not an AnimationTimeline");
                   const Held h = heldBy(self);
                   if (h.rec && h.rec->isCssAnimation) h.rec->cssTimingOverride |= dom::kTimingTimeline;
                   attachTimeline(self, argAt(a, 0), std::move(t));
                   return ev::undefined();
               });
    b.accessor("rangeStart",
               [](Value self, std::span<const Value>) -> Value {
                   const Held h = heldBy(self);
                   return h.rec ? rangeValue(h.rec->rangeStart, true) : ev::fromUtf8("normal");
               },
               [](Value self, std::span<const Value> a) -> Value { return setRangeEdge(self, a, true); });
    b.accessor("rangeEnd",
               [](Value self, std::span<const Value>) -> Value {
                   const Held h = heldBy(self);
                   return h.rec ? rangeValue(h.rec->rangeEnd, false) : ev::fromUtf8("normal");
               },
               [](Value self, std::span<const Value> a) -> Value { return setRangeEdge(self, a, false); });
}

void installScrollTimelineClasses(const HostClass& animationTimeline) {
    g_unitValueClass.install("CSSUnitValue", 2, unitValueConstructor, decorateUnitValue);
    g_scrollTimelineClass.install("ScrollTimeline", 0, scrollTimelineConstructor, decorateScrollTimeline);
    g_scrollTimelineClass.inherit(animationTimeline);
    g_viewTimelineClass.install("ViewTimeline", 0, viewTimelineConstructor, decorateViewTimeline);
    g_viewTimelineClass.inherit(g_scrollTimelineClass);
}

}  // namespace bro::bronze_host
