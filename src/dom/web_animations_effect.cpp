// The effect half of the Web Animations model: composite order, and turning a
// record's keyframes + timing into computed-style values. Shared verbatim by
// script animations and CSS @keyframes animations, which is what keeps the two
// from drifting apart (they used to be two interpolators).

#include "dom/web_animations.h"
#include "dom/css_transitions.h"
#include "dom/element.h"
#include "dom/element_ref_adapter.h"
#include "dom/shadow_root.h"
#include "dom/transition_values.h"
#include "dom/value_composition.h"
#include "css/text_values.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <unordered_set>

namespace bro::dom {

namespace {
// Animation class (Web Animations §5.4.2): owned CSS transitions, then owned
// CSS animations, then everything else. A record its markup let go of sorts
// with the script animations.
int animationClass(const WebAnimation& a) {
    if (!a.cssOwned) return 2;
    return a.isCssTransition ? 0 : 1;
}

// What `inherit` and an inherited var() read: the parent's style, which for a
// pseudo-element is its element's. Null at the root.
const htmlayout::css::ComputedStyle* styleAbove(dom::Element* el, PseudoId pseudo) {
    if (!el) return nullptr;
    dom::Element* up = el;
    if (pseudo == PseudoId::None) {
        up = el->parentElement();
        if (!up)
            if (auto* shadow = dynamic_cast<dom::ShadowRoot*>(el->parentNode())) up = shadow->host();
    }
    return up ? &up->computedStyle() : nullptr;
}

// The keyframes as they are on their element; `held` keeps them where that is
// not how they are written.
const std::vector<WebAnimKeyframe>& keyframesOn(const WebAnimation& a, const htmlayout::css::ComputedStyle& style,
                                                const htmlayout::css::ComputedStyle* parent,
                                                std::vector<WebAnimKeyframe>& held) {
    if (std::none_of(a.keyframes.begin(), a.keyframes.end(), [](const WebAnimKeyframe& kf) { return kf.bound; }))
        return a.keyframes;
    held = bindKeyframes(a.keyframes, style, parent);
    return held;
}
}  // namespace

htmlayout::css::ComputedStyle styleUnderAnimations(dom::Element* elem, PseudoId pseudo) {
    dom::Document* doc = elem ? elem->document() : nullptr;
    if (!doc) return {};
    auto* adapter = ElementRefAdapter::getOrCreate(elem);
    if (pseudo != PseudoId::None) {
        const std::string name = pseudoName(pseudo);
        auto style = doc->cascade().resolvePseudo(*adapter, name.size() > 2 ? name.substr(2) : name, elem->computedStyle());
        doc->resolveColorSchemeValues(style);
        return style;
    }
    const htmlayout::css::ComputedStyle* parent = styleAbove(elem, pseudo);
    auto style = doc->cascade().resolve(*adapter, elem->style().cssText(), parent);
    doc->finishComputedStyle(elem, style, parent);
    return style;
}

bool compositeOrderLess(const WebAnimation& a, const WebAnimation& b) {
    const int ca = animationClass(a), cb = animationClass(b);
    if (ca != cb) return ca < cb;
    if (ca == 0) {
        if (a.cssGeneration != b.cssGeneration) return a.cssGeneration < b.cssGeneration;
        if (a.cssProperty != b.cssProperty) return a.cssProperty < b.cssProperty;
    } else if (ca == 1 && a.cssLayer != b.cssLayer) {
        return a.cssLayer < b.cssLayer;
    }
    return a.id < b.id;
}

std::vector<const WebAnimation*> WebAnimationManager::stackFor(const dom::Element* elem,
                                                               bool checkNode, PseudoId pseudo) const {
    std::vector<const WebAnimation*> out;
    auto range = byElem_.equal_range(elem);
    for (auto it = range.first; it != range.second; ++it) {
        auto rIt = records_.find(it->second);
        if (rIt == records_.end()) continue;
        const WebAnimation& a = rIt->second;
        // Generation check: the map key is a raw pointer; a recycled address
        // must not inherit the old element's animations.
        if (a.elem != elem || a.pseudo != pseudo) continue;
        if (checkNode && a.nodeId != elem->nodeId()) continue;
        if (a.replaceState == WebAnimReplaceState::Removed) continue;
        out.push_back(&a);
    }
    std::sort(out.begin(), out.end(),
              [](const WebAnimation* x, const WebAnimation* y) { return compositeOrderLess(*x, *y); });
    return out;
}

bool effectProgress(const WebAnimation& a, double localTime, WebAnimProgress& out) {
    const WebAnimTimes times = a.times();
    const double active = a.activeDuration();
    const double end = a.endTimeMs();
    const double beforeActive = std::max(std::min(times.delay, end), 0.0);
    const double activeAfter = std::max(std::min(times.delay + active, end), 0.0);
    // At a progress timeline's own ends the active interval includes its ends.
    const bool atLimit = a.atTimelineLimit();
    if (atLimit && std::fabs(localTime - beforeActive) < 1e-6) localTime = beforeActive;
    else if (atLimit && std::fabs(localTime - activeAfter) < 1e-6) localTime = activeAfter;
    const bool backwards = a.playbackRate < 0;
    const bool before = localTime < beforeActive || (!atLimit && backwards && localTime == beforeActive);
    const bool after = !before && (localTime > activeAfter || (!atLimit && !backwards && localTime == activeAfter));
    if ((before && !a.fillsBackwards()) || (after && !a.fillsForwards())) return false;

    double activeTime = localTime - times.delay;
    if (before) activeTime = std::max(activeTime, 0.0);
    else if (after) activeTime = std::max(std::min(activeTime, active), 0.0);

    double overall = times.duration == 0 ? (before ? 0.0 : a.iterations) : activeTime / times.duration;
    // (Fitting times to a range rounds: a whole count of iterations stays one.)
    if (a.timeline && std::fabs(overall - std::round(overall)) < 1e-9) overall = std::round(overall);
    overall += a.iterationStart;
    double simple = std::isfinite(overall) ? std::fmod(overall, 1.0) : std::fmod(a.iterationStart, 1.0);
    if (simple == 0 && !before && activeTime == active && a.iterations != 0) simple = 1.0;
    out.overall = overall;
    if (after && !std::isfinite(a.iterations)) out.iteration = std::numeric_limits<double>::infinity();
    else out.iteration = std::max(simple == 1.0 ? std::floor(overall) - 1.0 : std::floor(overall), 0.0);

    const bool odd = std::isfinite(out.iteration) && std::fmod(out.iteration, 2.0) == 1.0;
    const bool reversed = a.direction == WebAnimDirection::Reverse ||
                          (a.direction == WebAnimDirection::Alternate && odd) ||
                          (a.direction == WebAnimDirection::AlternateReverse && !odd);
    const double directed = reversed ? 1.0 - simple : simple;
    out.beforeFlag = (before && !reversed) || (after && reversed);
    // A cubic curve starts at 0 and ends at 1 exactly; steps() and linear()
    // report what they compute at the ends.
    if (a.easing.isLinear() || (a.easing.kind == TimingFunction::Kind::Cubic && (directed == 0 || directed == 1)))
        out.progress = directed;
    else
        out.progress = a.easing.apply(static_cast<float>(directed), out.beforeFlag);
    return true;
}

bool WebAnimationManager::applyOne(const WebAnimation& a,
                                   htmlayout::css::ComputedStyle& style,
                                   double now) const {
    if (a.keyframes.empty()) return false;

    auto ctOpt = a.currentTimeMs(now);
    if (!ctOpt) return false; // idle
    // The effect's own easing is in the progress; the keyframes' come below.
    // An overshooting curve may leave [0,1]; the end intervals extrapolate.
    WebAnimProgress at;
    if (!effectProgress(a, *ctOpt, at)) return false;
    const double t = at.progress;
    const bool before = at.beforeFlag;

    const htmlayout::css::ComputedStyle* parent = styleAbove(resolveElement(a), a.pseudo);
    std::vector<WebAnimKeyframe> bound;
    const std::vector<WebAnimKeyframe>& keyframes = keyframesOn(a, style, parent, bound);

    // Per-property interpolation: each property collects its own stops from
    // the keyframes that declare it, with implicit endpoints synthesized from
    // the element's base (un-animated) value — the same rule for one-sided
    // @keyframes as for a one-keyframe element.animate().
    struct Stop {
        double offset;
        const std::string* value;
        const WebAnimKeyframe* kf; // null for implicit endpoints
    };

    // Union of animated properties, in first-seen order.
    std::vector<const std::string*> props;
    {
        std::unordered_set<std::string_view> seen;
        for (const auto& kf : keyframes) {
            if (!kf.placed) continue;
            for (const auto& [p, v] : kf.props)
                if (seen.insert(p).second) props.push_back(&p);
        }
    }

    auto baseValueFor = [&](const std::string& prop,
                            const std::string& ref) -> std::string {
        auto sIt = style.find(prop);
        if (sIt != style.end() && !sIt->second.empty() && sIt->second != "none")
            return sIt->second;
        if (htmlayout::css::ComputedStyle::isCustom(prop)) {
            const std::string* under = style.customProperty(prop);
            return under ? *under : ref;
        }
        std::string iv = cssInitialValueForProperty(prop, ref);
        return iv.empty() ? ref : iv;
    };

    // A stop's value as it is blended: what it stands for on this element, the
    // iterations gone by accumulated, and put together with the value under the
    // animation. `held` keeps one that is not the keyframe's own text.
    const auto resolved = [&](const std::string& prop, const std::string& value, std::string& held) -> const std::string& {
        if (!standsForAnother(value)) return value;
        held = resolveKeyframeValue(prop, value, style, parent);
        return held;
    };
    const auto valueAt = [&](const std::string& prop, const Stop& stop, const Stop& last,
                             std::string& held) -> const std::string& {
        if (!stop.kf) return *stop.value;
        const std::string* value = &resolved(prop, *stop.value, held);
        if (a.accumulateIterations && at.iteration >= 1) {
            std::string end;
            held = accumulateIterations(prop, resolved(prop, *last.value, end), std::string(*value), at.iteration);
            value = &held;
        }
        const WebAnimComposite how = stop.kf->composite == WebAnimComposite::Auto ? a.composite : stop.kf->composite;
        if (how == WebAnimComposite::Add || how == WebAnimComposite::Accumulate) {
            held = composeValue(prop, resolveKeyframeValue(prop, "revert", style, parent), std::string(*value), how);
            value = &held;
        }
        return *value;
    };

    std::vector<Stop> stops;
    for (const std::string* propPtr : props) {
        const std::string& prop = *propPtr;
        stops.clear();
        for (const auto& kf : keyframes) {
            if (!kf.placed) continue;
            for (const auto& [p, v] : kf.props) {
                if (p == prop) { stops.push_back({kf.offset, &v, &kf}); break; }
            }
        }
        if (stops.empty()) continue;

        // Implicit endpoints from the base value.
        std::string implicitStart, implicitEnd;
        bool hasImplicitStart = stops.front().offset > 0.0001f;
        bool hasImplicitEnd = stops.back().offset < 0.9999f;
        if (hasImplicitStart) implicitStart = baseValueFor(prop, *stops.front().value);
        if (hasImplicitEnd) implicitEnd = baseValueFor(prop, *stops.back().value);
        if (hasImplicitStart) stops.insert(stops.begin(), {0.0f, &implicitStart, nullptr});
        if (hasImplicitEnd) stops.push_back({1.0f, &implicitEnd, nullptr});

        if (stops.size() == 1) {
            style[prop] = *stops.front().value;
            continue;
        }

        // The interval holding t; outside [0,1] the end intervals extrapolate.
        size_t i = 0;
        if (t > 1.0f) {
            i = stops.size() - 2;
        } else if (t >= 0.0f) {
            while (i + 2 < stops.size() && stops[i + 1].offset <= t) ++i;
        }
        const Stop* b = &stops[i];
        const Stop* e = &stops[i + 1];

        const double range = e->offset - b->offset;
        float segT = range > 0 ? static_cast<float>((t - b->offset) / range) : 1.0f;
        if (segT >= 0.0f && segT <= 1.0f) {
            // The interval's easing: its start keyframe's, or for a
            // synthesized start keyframe the record's implicit easing.
            if (b->kf) {
                if (b->kf->hasEasing) segT = b->kf->easing.apply(segT, before);
            } else {
                segT = a.implicitKeyframeEasing.apply(segT, before);
            }
        }

        std::string heldFrom, heldTo;
        const std::string& from = valueAt(prop, *b, stops.back(), heldFrom);
        const std::string& to = valueAt(prop, *e, stops.back(), heldTo);
        std::string blended = htmlayout::css::ComputedStyle::isCustom(prop)
                                  ? blendCustomValue(style, prop, from, to, segT)
                                  : TransitionManager::interpolate(from, to, segT, prop);
        if (segT < 0.0f || segT > 1.0f) clampToProperty(prop, blended);
        style[prop] = std::move(blended);
    }
    return true;
}

void WebAnimationManager::applyOverrides(dom::Element* elem,
                                         htmlayout::css::ComputedStyle& style,
                                         double now, PseudoId pseudo) const {
    auto range = byElem_.equal_range(elem);
    if (range.first == range.second) return;
    for (auto it = range.first; it != range.second; ++it) {
        auto rIt = records_.find(it->second);
        if (rIt != records_.end() && rIt->second.pseudo == pseudo) rIt->second.settling = false;
    }
    for (const WebAnimation* a : stackFor(elem, true, pseudo)) applyOne(*a, style, now);
    // `white-space` as layout reads it, of the longhands as they now are.
    const auto collapse = style.find("white-space-collapse"), wrap = style.find("text-wrap-mode");
    if (collapse == style.end() && wrap == style.end()) return;
    const std::string_view word =
        htmlayout::css::layoutWhiteSpace(collapse != style.end() ? std::string_view(collapse->second) : "collapse",
                                         wrap != style.end() ? std::string_view(wrap->second) : "wrap");
    style["white-space"] = word;
}

std::vector<std::pair<std::string, std::string>> WebAnimationManager::customValues(
    const dom::Element* elem, const htmlayout::css::ComputedStyle& style) const {
    std::vector<std::pair<std::string, std::string>> out;
    const auto range = byElem_.equal_range(elem);
    for (auto it = range.first; it != range.second; ++it) {
        const auto rec = records_.find(it->second);
        if (rec == records_.end() || rec->second.elem != elem || rec->second.pseudo != PseudoId::None) continue;
        for (const auto& kf : rec->second.keyframes)
            for (const auto& [p, v] : kf.props) {
                if (!htmlayout::css::ComputedStyle::isCustom(p)) continue;
                const auto now = style.find(p);
                if (now == style.end()) continue;
                if (std::none_of(out.begin(), out.end(), [&](const auto& o) { return o.first == p; }))
                    out.emplace_back(p, now->second);
            }
    }
    return out;
}

bool WebAnimationManager::effectValues(
    const WebAnimation& a, const htmlayout::css::ComputedStyle& base, double now,
    std::vector<std::pair<std::string, std::string>>& out) const {
    htmlayout::css::ComputedStyle style = base;
    if (!applyOne(a, style, now)) return false;
    std::vector<WebAnimKeyframe> bound;
    std::unordered_set<std::string_view> seen;
    for (const auto& kf : keyframesOn(a, base, styleAbove(resolveElement(a), a.pseudo), bound)) {
        for (const auto& [p, v] : kf.props) {
            if (!seen.insert(p).second) continue;
            auto it = style.find(p);
            if (it != style.end()) out.emplace_back(p, it->second);
        }
    }
    return true;
}

bool WebAnimationManager::stackValues(
    const WebAnimation& a, const htmlayout::css::ComputedStyle& base, double now,
    std::vector<std::pair<std::string, std::string>>& out) const {
    htmlayout::css::ComputedStyle under = base;
    if (a.elem)
        for (const WebAnimation* below : stackFor(a.elem, true, a.pseudo))
            if (compositeOrderLess(*below, a)) applyOne(*below, under, now);
    // One that ran to its end gives its end value, filling or not; one that is
    // not in effect gives what is under it.
    WebAnimation held = a;
    if (held.fill == WebAnimFill::None) held.fill = WebAnimFill::Forwards;
    else if (held.fill == WebAnimFill::Backwards) held.fill = WebAnimFill::Both;
    if (effectValues(held, under, now, out)) return true;
    std::vector<WebAnimKeyframe> bound;
    std::unordered_set<std::string_view> seen;
    for (const auto& kf : keyframesOn(a, under, styleAbove(resolveElement(a), a.pseudo), bound))
        for (const auto& [p, v] : kf.props)
            if (const auto it = under.find(p); seen.insert(p).second && it != under.end()) out.emplace_back(p, it->second);
    return !out.empty();
}

bool WebAnimationManager::activeAnimatesOnly(
    dom::Element* elem, const std::set<std::string>& allowed) const {
    auto range = byElem_.equal_range(elem);
    bool any = false;
    for (auto it = range.first; it != range.second; ++it) {
        auto rIt = records_.find(it->second);
        if (rIt == records_.end()) continue;
        const WebAnimation& a = rIt->second;
        if (a.elem != elem || a.nodeId != elem->nodeId()) continue;
        if (a.state != WebAnimState::Running) continue;
        if (isViewTransitionPseudo(a.pseudo)) continue;
        if (a.timeline) return false;                  // restyles as it scrolls
        if (a.pseudo != PseudoId::None) return false;  // painted with the element, not apart
        any = true;
        for (const auto& kf : a.keyframes)
            for (const auto& [p, v] : kf.props)
                if (allowed.find(p) == allowed.end()) return false;
    }
    return any;
}

bool WebAnimationManager::animatesProperty(const dom::Element* elem,
                                           const std::string& prop, PseudoId pseudo) const {
    auto range = byElem_.equal_range(elem);
    for (auto it = range.first; it != range.second; ++it) {
        auto rIt = records_.find(it->second);
        if (rIt == records_.end()) continue;
        const WebAnimation& a = rIt->second;
        if (a.elem != elem || a.pseudo != pseudo || a.isCssTransition) continue;
        const bool holds = a.replaceState != WebAnimReplaceState::Removed && a.state != WebAnimState::Idle &&
                           (a.state != WebAnimState::Finished || a.fillsForwards());
        if (!a.settling && !holds) continue;
        for (const auto& kf : a.keyframes)
            for (const auto& [p, v] : kf.props)
                if (p == prop) return true;
    }
    return false;
}

bool isTransformOpacityOnly(dom::Element* elem, const WebAnimationManager& web) {
    static const std::set<std::string> allowed{"transform", "opacity"};
    return web.activeAnimatesOnly(elem, allowed);
}

} // namespace bro::dom
