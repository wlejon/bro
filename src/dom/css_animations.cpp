// CSS @keyframes animations, the markup side. The animations themselves are
// Web Animations records (web_animations.h); this file maps an element's
// animation-* longhands onto them and turns their phases into the
// animationstart / animationiteration / animationend / animationcancel events.

#include "dom/css_transitions.h"
#include "dom/css_interpolation.h"
#include "dom/control_state.h"
#include "dom/value_composition.h"
#include "dom/view_transition.h"
#include "dom/web_animations.h"
#include "dom/element.h"
#include "dom/document.h"

#include <css/check.h>
#include <css/value_functions.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <string_view>

namespace bro::dom {

// Per CSS Animations §3: setting display:none on an element (or any ancestor)
// takes it out of the rendering and cancels its animations (animationcancel);
// displaying it again starts them afresh. CSS transitions are cancelled the
// same way. So a load spinner in a hidden overlay neither runs nor pins the
// document on the re-layout path.
bool inDisplayNoneSubtree(dom::Element* elem) {
    for (dom::Element* e = elem; e; e = e->parentElement()) {
        const auto& cs = e->computedStyle();
        auto it = cs.find("display");
        if (it != cs.end() && it->second == "none") return true;
    }
    return false;
}

bool isElementAncestor(const dom::Element* ancestor, dom::Element* elem) {
    for (dom::Element* e = elem ? elem->parentElement() : nullptr; e; e = e->parentElement())
        if (e == ancestor) return true;
    return false;
}

void AnimationManager::displayToggled(dom::Element* ancestor) {
    for (auto& [target, ea] : elements_)
        if (isElementAncestor(ancestor, target.elem)) target.elem->markDirty();
}

namespace {

constexpr const char* kLonghands[] = {
    "animation-name",           "animation-duration",  "animation-timing-function",
    "animation-delay",          "animation-iteration-count", "animation-direction",
    "animation-fill-mode",      "animation-play-state",      "animation-timeline",
    "animation-range-start",    "animation-range-end",       "animation-composition",
};

constexpr const char* kTimingProp = "animation-timing-function";
constexpr const char* kCompositionProp = "animation-composition";

WebAnimComposite compositionOf(const std::string& v) {
    if (v == "add") return WebAnimComposite::Add;
    if (v == "accumulate") return WebAnimComposite::Accumulate;
    return WebAnimComposite::Replace;
}

size_t hashCombine(size_t h, size_t v) {
    return h ^ (v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
}

size_t hashBlock(const htmlayout::css::KeyframeBlock& kb) {
    std::hash<std::string_view> hs;
    std::hash<float> hf;
    size_t h = kb.stops.size();
    for (const auto& stop : kb.stops) {
        h = hashCombine(h, hf(stop.offset));
        if (!stop.range.empty()) h = hashCombine(h, hs(stop.range));
        for (const auto& d : stop.declarations) {
            h = hashCombine(h, hs(d.property));
            h = hashCombine(h, hs(d.value));
        }
    }
    return h;
}

// The @keyframes rule as Web Animations keyframes. Every keyframe carries its
// interval's easing: its own animation-timing-function when it names one,
// else the layer's — a CSS animation eases each keyframe interval, never the
// whole iteration (the effect easing stays linear).
// Those of one place, easing and composite are one keyframe, and of two that
// set a property at one place the later has it.
std::vector<WebAnimKeyframe> buildKeyframes(const htmlayout::css::KeyframeBlock& kb,
                                            const TimingFunction& timing) {
    std::vector<WebAnimKeyframe> out;
    out.reserve(kb.stops.size());
    bool any = false;
    for (const auto& stop : kb.stops) {
        WebAnimKeyframe kf;
        // (The rule holds a float: 10% is 0.1 to script, not 0.10000000149.)
        kf.offset = std::round(static_cast<double>(stop.offset) * 1e6) / 1e6;
        if (!stop.range.empty()) {
            // Placed once its timeline is sampled (updateTimelines).
            kf.rangeName = stop.range;
            kf.rangeOffset = stop.offset;
            kf.placed = false;
        }
        kf.easing = timing;
        kf.hasEasing = true;
        Declarations given;
        for (const auto& d : stop.declarations) {
            if (d.important || d.problem == htmlayout::css::DeclarationProblem::BadValue) continue;
            if (d.property == kTimingProp) {
                // (var() has no element to be looked up on: the layer's stays.)
                if (!htmlayout::css::hasValueFunctions(d.value)) kf.easing = parseTimingFunction(d.value);
            } else if (d.property == kCompositionProp) {
                kf.composite = compositionOf(d.value);
            } else if (!d.property.starts_with("animation") && !d.property.starts_with("transition")) {
                given.emplace_back(d.property, d.value);
            }
        }
        setKeyframeDeclarations(kf, given, /*ruleOrder=*/true);
        any = any || !kf.props.empty();
        const auto samePlace = [&](const WebAnimKeyframe& o) {
            return o.rangeName == kf.rangeName && (kf.rangeName.empty() ? o.offset == kf.offset : o.rangeOffset == kf.rangeOffset);
        };
        WebAnimKeyframe* same = nullptr;
        for (WebAnimKeyframe& o : out) {
            if (!samePlace(o)) continue;
            std::erase_if(o.props, [&](const auto& had) {
                return std::any_of(kf.props.begin(), kf.props.end(), [&](const auto& p) { return p.first == had.first; });
            });
            if (o.easing == kf.easing && o.composite == kf.composite) same = &o;
        }
        if (same) {
            same->props.insert(same->props.end(), std::make_move_iterator(kf.props.begin()),
                               std::make_move_iterator(kf.props.end()));
            same->bound = same->bound || kf.bound;
        } else {
            out.push_back(std::move(kf));
        }
    }
    if (!any) out.clear();
    std::stable_sort(out.begin(), out.end(),
                     [](const WebAnimKeyframe& a, const WebAnimKeyframe& b) { return a.offset < b.offset; });
    return out;
}

// One layer's values from the comma lists; a shorter list repeats.
struct LayerSpec {
    double duration = 0;
    TimingFunction timing = TimingFunction::ease();
    double delay = 0;
    double iterations = 1;
    WebAnimDirection direction = WebAnimDirection::Normal;
    WebAnimFill fill = WebAnimFill::None;
    bool paused = false;
    std::string timeline, rangeStart, rangeEnd;
    WebAnimComposite composite = WebAnimComposite::Replace;
};

const std::string& pick(const std::vector<std::string>& list, size_t i) {
    static const std::string empty;
    return list.empty() ? empty : list[i % list.size()];
}

LayerSpec layerSpec(const std::vector<std::vector<std::string>>& lists, size_t i) {
    LayerSpec s;
    s.duration = std::max(0.0, parseDurationMs(pick(lists[1], i)));
    const std::string& tf = pick(lists[2], i);
    if (!tf.empty()) s.timing = parseTimingFunction(tf);
    s.delay = parseDurationMs(pick(lists[3], i));
    const std::string& it = pick(lists[4], i);
    if (it == "infinite") {
        s.iterations = INFINITY;
    } else if (!it.empty()) {
        char* end = nullptr;
        double v = std::strtod(it.c_str(), &end);
        if (end != it.c_str() && v >= 0) s.iterations = v;
    }
    const std::string& dir = pick(lists[5], i);
    if (dir == "reverse") s.direction = WebAnimDirection::Reverse;
    else if (dir == "alternate") s.direction = WebAnimDirection::Alternate;
    else if (dir == "alternate-reverse") s.direction = WebAnimDirection::AlternateReverse;
    const std::string& fill = pick(lists[6], i);
    if (fill == "forwards") s.fill = WebAnimFill::Forwards;
    else if (fill == "backwards") s.fill = WebAnimFill::Backwards;
    else if (fill == "both") s.fill = WebAnimFill::Both;
    s.paused = pick(lists[7], i) == "paused";
    s.timeline = pick(lists[8], i);
    s.rangeStart = pick(lists[9], i);
    s.rangeEnd = pick(lists[10], i);
    s.composite = compositionOf(pick(lists[11], i));
    return s;
}

// animation-timeline and animation-range, on a layer whose record already has
// its keyframes. An animation on the document timeline costs three string
// compares.
void applyTimeline(WebAnimationManager& web, WebAnimation& rec, CssAnimationLayer& layer, const LayerSpec& s, double now) {
    if (layer.timeline != s.timeline) {
        layer.timeline = s.timeline;
        if (!(rec.cssTimingOverride & kTimingTimeline)) web.setTimeline(rec, timelineFromCss(s.timeline, rec.elem), now);
    }
    if (layer.rangeStart == s.rangeStart && layer.rangeEnd == s.rangeEnd) return;
    layer.rangeStart = s.rangeStart;
    layer.rangeEnd = s.rangeEnd;
    TimelineRangeEdge start = rec.rangeStart, end = rec.rangeEnd;
    if (!(rec.cssTimingOverride & kTimingRangeStart)) parseRangeEdge(s.rangeStart, start);
    if (!(rec.cssTimingOverride & kTimingRangeEnd)) parseRangeEdge(s.rangeEnd, end);
    web.setRange(rec, start, end);
}

// Apply a layer's timing to its record, member by member, leaving alone what
// script set through effect.updateTiming(). True if anything changed.
bool applyTiming(WebAnimation& rec, const LayerSpec& s) {
    const uint32_t ov = rec.cssTimingOverride;
    bool changed = false;
    auto set = [&](uint32_t bit, auto& field, const auto& value) {
        if ((ov & bit) || field == value) return;
        field = value;
        changed = true;
    };
    set(kTimingDuration, rec.duration, s.duration);
    set(kTimingDelay, rec.delay, s.delay);
    set(kTimingIterations, rec.iterations, s.iterations);
    set(kTimingDirection, rec.direction, s.direction);
    set(kTimingFill, rec.fill, s.fill);
    set(kTimingComposite, rec.composite, s.composite);
    return changed;
}

// Active time elapsed at `localTime`, clamped to the active interval — an
// animation event's elapsedTime is measured in it.
double activeElapsed(const WebAnimation& rec, double localTime) {
    double t = std::max(localTime - rec.times().delay, 0.0);
    double active = rec.activeDuration();
    return std::isfinite(active) ? std::min(t, active) : t;
}

// A time of the record in the seconds an event reports it in: percent of a
// progress timeline back in terms of the animation-duration, 0 for `auto`.
double eventSeconds(const WebAnimation& rec, double t) {
    if (!rec.timeline) return t / 1000.0;
    const double each = rec.times().duration;
    return each > 0 && rec.duration > 0 ? t / each * rec.duration / 1000.0 : 0.0;
}

}  // namespace

const htmlayout::css::KeyframeBlock* AnimationManager::findKeyframes(const std::string& name) const {
    if (!keyframes_) return nullptr;
    // The last @keyframes of a name wins, as for any at-rule redefinition.
    const htmlayout::css::KeyframeBlock* found = nullptr;
    for (auto& kf : *keyframes_) {
        if (kf.name == name) found = &kf;
    }
    return found;
}

void AnimationManager::dropLayer(const AnimTarget& target, CssAnimationLayer& layer, double now,
                                 bool fireCancel) {
    if (!layer.id || !web_) return;
    if (WebAnimation* rec = web_->find(layer.id)) {
        if (fireCancel && rec->cssOwned) {
            // An animation that had not ended stops without an animationend:
            // animationcancel (CSS Animations 2, event dispatch).
            double iteration = 0, local = 0;
            WebAnimPhase ph = rec->phaseAt(now, iteration, local);
            if (ph == WebAnimPhase::Before || ph == WebAnimPhase::Active) {
                pendingEvents_.push_back({target.elem, "animationcancel", layer.name,
                                          eventSeconds(*rec, activeElapsed(*rec, local)), target.pseudo, now,
                                          static_cast<uint64_t>(rec->cssLayer)});
            }
        }
        web_->cancelFromMarkup(layer.id);
    }
    layer.id = 0;
}

void AnimationManager::onStyleChange(dom::Element* elem,
                                     const htmlayout::css::ComputedStyle& newStyle,
                                     double currentTime, PseudoId pseudo) {
    if (!web_) return;
    const AnimTarget target{elem, pseudo};
    if (elements_.empty() || !elements_.count(target)) {
        const auto name = newStyle.find("animation-name");
        if (name == newStyle.end() || name->second.empty() || name->second == "none") return;
    }

    // The cascade expands the `animation` shorthand into its longhands
    // (htmlayout expandShorthand), so the longhands are the whole story. Each
    // is a comma list with one entry per animation layer.
    std::string signature;
    std::vector<std::vector<std::string>> lists;
    lists.reserve(std::size(kLonghands));
    for (const char* prop : kLonghands) {
        auto it = newStyle.find(prop);
        const std::string& v = it != newStyle.end() ? it->second : std::string();
        signature += v;
        signature += '\x1f';
        lists.push_back(v.empty() ? std::vector<std::string>{} : splitCSS(v));
    }
    const bool none = std::all_of(lists[0].begin(), lists[0].end(),
                                  [](const std::string& n) { return n.empty() || n == "none"; });
    // Not rendered: no animation runs (those running are cancelled below, as
    // if the names had gone), and they start afresh once it is displayed.
    auto dispIt = newStyle.find("display");
    const bool hidden = (dispIt != newStyle.end() && dispIt->second == "none") ||
                        inDisplayNoneSubtree(pseudo == PseudoId::None ? elem->parentElement() : elem);
    if (hidden) signature += "\x1ehidden";
    static const std::vector<std::string> kNoNames;
    const std::vector<std::string>& names = hidden ? kNoNames : lists[0];

    auto eit = elements_.find(target);
    if (eit == elements_.end() && none) return;
    ElementAnimations& ea = elements_[target];
    ea.hidden = hidden;
    // Unchanged longhands: the per-frame re-resolve of an animating element,
    // or a finished animation whose name is still set (which must not
    // restart it — an animation starts only when animation-name changes).
    if (ea.signature == signature) return;
    ea.signature = signature;

    // Match the new name list against the layers the element has: a layer
    // whose name stays in the list keeps running (re-timed if its longhands
    // changed); duplicates match from the end of the list. A layer whose name
    // leaves the list is cancelled — removing a class that set the animation
    // stops it, and taking it off and putting it back restarts it.
    std::vector<CssAnimationLayer> old = std::move(ea.layers);
    std::vector<bool> used(old.size(), false);
    std::vector<CssAnimationLayer> next(names.size());
    for (size_t i = names.size(); i-- > 0;) {
        next[i].name = names[i];
        if (names[i].empty() || names[i] == "none") continue;
        for (size_t j = old.size(); j-- > 0;) {
            if (!used[j] && old[j].name == names[i]) {
                used[j] = true;
                next[i] = std::move(old[j]);
                break;
            }
        }
    }
    for (size_t j = 0; j < old.size(); ++j)
        if (!used[j]) dropLayer(target, old[j], currentTime, /*fireCancel=*/true);

    for (size_t i = 0; i < next.size(); ++i) {
        CssAnimationLayer& layer = next[i];
        if (layer.name.empty() || layer.name == "none") continue;
        LayerSpec spec = layerSpec(lists, i);
        // The viewer's animation speed (Document::animationScale).
        if (const Document* doc = elem->document(); doc && doc->animationScale() != 1.0f) {
            spec.duration *= doc->animationScale();
            spec.delay *= doc->animationScale();
        }
        WebAnimation* rec = layer.id ? web_->find(layer.id) : nullptr;

        if (!rec) {
            layer.id = 0;
            const htmlayout::css::KeyframeBlock* kb = findKeyframes(layer.name);
            if (!kb) continue;  // no @keyframes of that name: nothing runs
            WebAnimation& created = web_->create(elem, currentTime, pseudo);
            created.isCssAnimation = true;
            created.cssOwned = true;
            created.cssName = layer.name;
            created.cssLayer = static_cast<int>(i);
            applyTiming(created, spec);
            created.fillAuto = created.durationAuto = false;
            created.implicitKeyframeEasing = spec.timing;
            created.keyframes = buildKeyframes(*kb, spec.timing);
            layer.id = created.id;
            layer.block = kb;
            layer.blockHash = hashBlock(*kb);
            layer.timing = spec.timing;
            layer.lastPhase = static_cast<int>(WebAnimPhase::Idle);
            for (std::string* applied : {&layer.timeline, &layer.rangeStart, &layer.rangeEnd}) applied->clear();
            applyTimeline(*web_, created, layer, spec, currentTime);
            // Born paused: the clock holds at the start. A negative delay
            // still pins a deterministic mid-animation frame.
            if (spec.paused) web_->pause(created, currentTime);
            continue;
        }

        rec->cssLayer = static_cast<int>(i);
        bool changed = applyTiming(*rec, spec);
        // animation-timing-function eases the keyframe intervals, which
        // effect.updateTiming({easing}) does not touch (that is the effect's
        // own, whole-iteration easing), so it always follows the markup.
        if (layer.timing != spec.timing) {
            layer.timing = spec.timing;
            if (!(rec->cssTimingOverride & kTimingKeyframes)) {
                rec->implicitKeyframeEasing = spec.timing;
                if (layer.block) rec->keyframes = buildKeyframes(*layer.block, spec.timing);
            }
        }
        applyTimeline(*web_, *rec, layer, spec, currentTime);
        if (rec->timeline) web_->setRange(*rec, rec->rangeStart, rec->rangeEnd);  // its new times and keyframes
        if (changed) web_->timingChanged(*rec, currentTime);

        // animation-play-state, unless script took playback over with
        // play()/pause(). A cancelled animation stays cancelled.
        if (!rec->cssPlayOverride) {
            if (spec.paused && rec->state == WebAnimState::Running) {
                web_->pause(*rec, currentTime);
            } else if (!spec.paused && rec->state == WebAnimState::Paused) {
                web_->play(*rec, currentTime);
            }
        }
    }

    ea.layers = std::move(next);
    if (none) elements_.erase(target);
}

void AnimationManager::dropPseudo(dom::Element* elem, PseudoId pseudo, double currentTime) {
    auto it = elements_.find({elem, pseudo});
    if (it == elements_.end()) return;
    for (CssAnimationLayer& layer : it->second.layers) dropLayer(it->first, layer, currentTime, /*fireCancel=*/true);
    elements_.erase(it);
}

bool AnimationManager::tick(double currentTime) {
    if (!web_) return false;
    const size_t before = pendingEvents_.size();

    for (auto& [target, ea] : elements_) {
        dom::Element* elem = target.elem;
        const PseudoId pseudo = target.pseudo;
        // display:none on an ancestor takes the element out of the rendering
        // without re-resolving it: cancel its animations here. Shown again,
        // it re-resolves and they start from the beginning. The same for one
        // taken out of the document, and put back.
        const bool hiddenNow = !isConnected(elem) || inDisplayNoneSubtree(elem);
        if (ea.hidden) {
            if (!hiddenNow) {
                ea.hidden = false;
                ea.signature.clear();
                elem->markDirty();
            }
            continue;
        }
        if (hiddenNow) {
            for (CssAnimationLayer& layer : ea.layers)
                dropLayer(target, layer, currentTime, /*fireCancel=*/true);
            ea.hidden = true;
            ea.signature.clear();
            elem->markDirty();  // drop the values the animations applied
            continue;
        }

        for (CssAnimationLayer& layer : ea.layers) {
            if (!layer.id) {
                // A name with no @keyframes yet: once a stylesheet defines
                // it, the next resolve reconciles the element and starts it.
                if (!layer.name.empty() && layer.name != "none" && findKeyframes(layer.name)) {
                    ea.signature.clear();
                    elem->markDirty();
                }
                continue;
            }
            WebAnimation* rec = web_->find(layer.id);
            if (!rec || !rec->cssOwned) { layer.id = 0; continue; }

            // The @keyframes rule may have been replaced or edited since the
            // record was built (a stylesheet swap): follow it.
            if (const htmlayout::css::KeyframeBlock* kb = findKeyframes(layer.name)) {
                size_t h = hashBlock(*kb);
                if (kb != layer.block || h != layer.blockHash) {
                    layer.block = kb;
                    layer.blockHash = h;
                    if (!(rec->cssTimingOverride & kTimingKeyframes)) {
                        rec->keyframes = buildKeyframes(*kb, layer.timing);
                        if (rec->timeline) web_->setRange(*rec, rec->rangeStart, rec->rangeEnd);
                        elem->markDirty();
                    }
                }
            }

            // Events from the phase change since the last tick (CSS
            // Animations 2 §4.2). A script seek or pause drives them too.
            double iteration = 0, local = 0;
            const WebAnimPhase ph = rec->phaseAt(currentTime, iteration, local);
            const WebAnimPhase prev = static_cast<WebAnimPhase>(layer.lastPhase);
            const double active = rec->activeDuration();
            const WebAnimTimes times = rec->times();
            const double intervalStart =
                eventSeconds(*rec, std::max(std::min(-times.delay, active), 0.0));
            const double intervalEnd =
                eventSeconds(*rec, std::max(std::min(rec->endTimeMs() - times.delay, active), 0.0));
            auto queueAt = [&](const char* type, double elapsed, double when) {
                pendingEvents_.push_back({elem, type, layer.name, elapsed, pseudo, when,
                                          static_cast<uint64_t>(rec->cssLayer)});
            };
            auto queue = [&](const char* type, double elapsed) {
                queueAt(type, elapsed, rec->scheduledAt(rec->delay + elapsed * 1000.0));
            };
            const bool wasBeforeOrIdle = prev == WebAnimPhase::Idle || prev == WebAnimPhase::Before;
            switch (ph) {
                case WebAnimPhase::Active:
                    if (wasBeforeOrIdle) queue("animationstart", intervalStart);
                    else if (prev == WebAnimPhase::After) queue("animationstart", intervalEnd);
                    else if (iteration != layer.lastIteration)
                        queue("animationiteration", eventSeconds(*rec, iteration * times.duration));
                    break;
                case WebAnimPhase::After:
                    if (wasBeforeOrIdle) {
                        queue("animationstart", intervalStart);
                        queue("animationend", intervalEnd);
                    } else if (prev == WebAnimPhase::Active) {
                        queue("animationend", intervalEnd);
                    }
                    break;
                case WebAnimPhase::Before:
                    if (prev == WebAnimPhase::Active) {
                        queue("animationend", intervalStart);
                    } else if (prev == WebAnimPhase::After) {
                        queue("animationstart", intervalEnd);
                        queue("animationend", intervalStart);
                    }
                    break;
                case WebAnimPhase::Idle:
                    // Cancelled from script (cancel()): the time it had run
                    // when last seen.
                    if (prev == WebAnimPhase::Before || prev == WebAnimPhase::Active)
                        queueAt("animationcancel", layer.lastElapsed, currentTime);
                    break;
            }
            layer.lastPhase = static_cast<int>(ph);
            if (ph != WebAnimPhase::Idle) layer.lastElapsed = eventSeconds(*rec, activeElapsed(*rec, local));
            if (ph == WebAnimPhase::Active) layer.lastIteration = iteration;
        }
    }
    return pendingEvents_.size() != before;
}

void AnimationManager::forgetElement(dom::Element* elem) {
    if (!elem) return;
    for (PseudoId p : {PseudoId::None, PseudoId::Before, PseudoId::After}) {
        auto it = elements_.find({elem, p});
        if (it == elements_.end()) continue;
        for (CssAnimationLayer& layer : it->second.layers)
            if (layer.id && web_) web_->cancelFromMarkup(layer.id);
        elements_.erase(it);
    }
    // (Its records are resolved by node, and go with it.)
    if (hasActiveViewTransition(elem->document()))
        std::erase_if(elements_, [elem](const auto& e) { return e.first.elem == elem; });
    pendingEvents_.erase(
        std::remove_if(pendingEvents_.begin(), pendingEvents_.end(),
                       [elem](const PendingCSSEvent& ev) { return ev.element == elem; }),
        pendingEvents_.end());
}

// Safe to dereference the keys: the callers run while the document's node
// storage is still intact.
void AnimationManager::forgetDocument(const dom::Document* doc) {
    if (!doc) return;
    auto belongs = [doc](const dom::Element* e) { return e && e->document() == doc; };
    for (auto it = elements_.begin(); it != elements_.end();) {
        if (!belongs(it->first.elem)) { ++it; continue; }
        for (CssAnimationLayer& layer : it->second.layers)
            if (layer.id && web_) web_->cancelFromMarkup(layer.id);
        it = elements_.erase(it);
    }
    pendingEvents_.erase(
        std::remove_if(pendingEvents_.begin(), pendingEvents_.end(),
                       [&](const PendingCSSEvent& ev) { return belongs(ev.element); }),
        pendingEvents_.end());
}

} // namespace bro::dom
