#include "dom/web_animations.h"
#include "dom/control_state.h"
#include "dom/css_transitions.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/node_handle.h"
#include "dom/shadow_root.h"
#include "dom/svg_animation.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace bro::dom {

// ---------------------------------------------------------------------------
// WebAnimation timing model
// ---------------------------------------------------------------------------

double WebAnimation::activeDuration() const {
    const double each = times().duration;
    if (each <= 0 || iterations <= 0) return 0;
    return each * iterations; // inf iterations → inf
}

double WebAnimation::endTimeMs() const {
    const WebAnimTimes t = times();
    double end = t.delay + activeDuration() + t.endDelay;
    return end > 0 ? end : 0;
}

std::optional<double> WebAnimation::currentTimeMs(double now) const {
    if (hasHoldTime) return holdTime;
    if (timeline) {
        if (!hasStartTime || !timeline->last().active) return std::nullopt;
        now = timeline->last().percent;
    }
    if (hasStartTime && !noTimeline) return (now - startTime) * playbackRate;
    return std::nullopt;
}

WebAnimPhase WebAnimation::phaseAt(double now, double& iteration, double& localTime) const {
    if (state == WebAnimState::Idle) return WebAnimPhase::Idle;
    auto ct = currentTimeMs(now);
    if (!ct) return WebAnimPhase::Idle;
    localTime = *ct;
    // Web Animations §4.6.
    const WebAnimTimes t = times();
    const double active = activeDuration();
    const double end = endTimeMs();
    const double beforeActive = std::max(std::min(t.delay, end), 0.0);
    const double activeAfter = std::max(std::min(t.delay + active, end), 0.0);
    const bool backwards = playbackRate < 0;
    const bool atLimit = atTimelineLimit();
    const double slack = atLimit ? 1e-6 : 0.0;
    if (localTime < beforeActive - slack || (!atLimit && backwards && localTime == beforeActive))
        return WebAnimPhase::Before;
    if (localTime > activeAfter + slack || (!atLimit && !backwards && localTime == activeAfter))
        return WebAnimPhase::After;
    iteration = t.duration > 0 ? std::floor((localTime - t.delay) / t.duration) : 0.0;
    if (std::isfinite(iterations) && iterations > 0)
        iteration = std::min(iteration, std::ceil(iterations) - 1.0);
    return WebAnimPhase::Active;
}

// ---------------------------------------------------------------------------
// Live-manager registry (wrapper-finalizer teardown safety)
// ---------------------------------------------------------------------------

static std::unordered_set<const WebAnimationManager*>& liveManagers() {
    static std::unordered_set<const WebAnimationManager*> s;
    return s;
}

WebAnimationManager::WebAnimationManager() { liveManagers().insert(this); }
WebAnimationManager::~WebAnimationManager() { liveManagers().erase(this); }

bool WebAnimationManager::isLive(const WebAnimationManager* m) {
    return m && liveManagers().count(m) > 0;
}

// ---------------------------------------------------------------------------
// Record management
// ---------------------------------------------------------------------------

WebAnimation& WebAnimationManager::create(dom::Element* elem, double now, PseudoId pseudo) {
    // Unique across managers (the app document's and each sub-document's):
    // script wrappers are keyed by id alone.
    static std::atomic<uint64_t> nextId{1};
    uint64_t id = nextId.fetch_add(1, std::memory_order_relaxed);
    WebAnimation& a = records_[id];
    a.id = id;
    a.elem = elem;
    a.nodeId = elem ? elem->nodeId() : 0;
    a.pseudo = pseudo;
    if (elem && pseudo != PseudoId::None) elem->notePseudoAnimated();
    a.doc = elem ? elem->document() : nullptr;
    // Playing from its start, once the next tick takes the play up.
    a.hasHoldTime = true;
    a.holdTime = 0;
    a.pending = WebAnimPending::Play;
    a.pendingSince = now;
    a.state = WebAnimState::Running;
    byElem_.emplace(elem, id);
    return a;
}

WebAnimation* WebAnimationManager::find(uint64_t id) {
    auto it = records_.find(id);
    return it != records_.end() ? &it->second : nullptr;
}

const WebAnimation* WebAnimationManager::find(uint64_t id) const {
    auto it = records_.find(id);
    return it != records_.end() ? &it->second : nullptr;
}

void WebAnimationManager::eraseIndex(const WebAnimation& a) {
    if (a.timeline) onTimeline_.erase(a.id);
    auto range = byElem_.equal_range(a.elem);
    for (auto it = range.first; it != range.second; ++it) {
        if (it->second == a.id) { byElem_.erase(it); break; }
    }
}

void WebAnimationManager::erase(uint64_t id) {
    auto it = records_.find(id);
    if (it == records_.end()) return;
    eraseIndex(it->second);
    records_.erase(it);
}

void WebAnimationManager::noteWrapped(uint64_t id) {
    if (WebAnimation* a = find(id)) a->wrapped = true;
}

void WebAnimationManager::releaseFromWrapper(uint64_t id) {
    auto it = records_.find(id);
    if (it == records_.end()) return;
    WebAnimation& a = it->second;
    a.wrapped = false;
    // Its markup still owns a CSS animation: the record lives on, and a
    // later getAnimations() mints a fresh wrapper for it.
    if (a.cssOwned) return;
    // A finished forwards-filling animation keeps applying its final value
    // with no JS reference (per spec); everything else is reclaimable now.
    bool holdsFill = a.state == WebAnimState::Finished && a.fillsForwards() &&
                     a.replaceState != WebAnimReplaceState::Removed;
    bool stillTicking = a.state == WebAnimState::Running ||
                        a.state == WebAnimState::Paused;
    if (holdsFill || stillTicking) {
        // Running/paused records normally can't get here (the bindings pin the
        // wrapper while a finish can still be delivered), but a runtime
        // teardown drops those pins — keep the record inert-safe either way.
        a.orphaned = true;
        return;
    }
    eraseIndex(a);
    records_.erase(it);
}

void WebAnimationManager::cancelFromMarkup(uint64_t id) {
    WebAnimation* a = find(id);
    if (!a) return;
    const bool wasActive = a->state != WebAnimState::Idle;
    cancelOp(*a);
    a->cssOwned = false;
    if (!a->wrapped) {
        erase(id);
        return;
    }
    if (wasActive) pendingCanceled_.push_back(id);
}

void WebAnimationManager::disownFromMarkup(uint64_t id) {
    WebAnimation* a = find(id);
    if (!a) return;
    a->cssOwned = false;
    if (!a->wrapped) erase(id);
}

dom::Element* WebAnimationManager::resolveElement(const WebAnimation& a) const {
    return resolveTarget(a.elem, a.nodeId, a.doc);
}

// ---------------------------------------------------------------------------
// Engine seams
// ---------------------------------------------------------------------------

bool WebAnimationManager::tick(double now) {
    bool anyActive = false;
    bool anyCompleted = false;
    activeThisTick_.clear();
    finishedThisTick_.clear();

    for (auto it = records_.begin(); it != records_.end(); ) {
        WebAnimation& a = it->second;

        // (One with no target runs all the same: its promises and events do.)
        if (a.elem && !dom::Document::isLiveDocument(a.doc)) {
            eraseIndex(a);
            it = records_.erase(it);
            continue;
        }

        dom::Element* elem = resolveElement(a);

        // A pending play or pause takes hold, and the animation is ready.
        if (a.pending != WebAnimPending::None && !a.noTimeline) {
            resolvePending(a);
            if (a.wrapped) pendingReady_.push_back(a.id);
        }

        // (One on a progress timeline moves with it: updateTimelines.)
        if ((a.state == WebAnimState::Running || (a.state == WebAnimState::Finished && !a.finishNotified)) &&
            !a.timeline) {
            if (a.currentTimeMs(now)) {
                updateFinishedState(a, now, false);
                if (a.state == WebAnimState::Finished) {
                    if (!a.finishNotified) {
                        a.finishNotified = true;
                        if (a.wrapped) pendingFinished_.push_back(a.id);
                    }
                    // One more re-resolve so the override either settles on the
                    // fill-forwards value or (fill:none) drops back to base —
                    // same settling markDirty the CSS managers issue.
                    if (elem && !isViewTransitionPseudo(a.pseudo)) {
                        elem->markDirty();
                        finishedThisTick_.push_back({elem, a.nodeId, a.doc});
                    }
                    anyCompleted = true;
                } else {
                    // (CSS animations and transitions under display:none do
                    // not get here: display:none cancels them.)
                    anyActive = true;
                    if (elem && !isViewTransitionPseudo(a.pseudo)) activeThisTick_.push_back({elem, a.nodeId, a.doc});
                }
            }
        }

        // Records their markup owns live as long as the markup names them.
        if (a.cssOwned) { ++it; continue; }

        // GC orphaned records that no longer contribute anything.
        if (a.orphaned && a.state != WebAnimState::Running &&
            a.state != WebAnimState::Paused &&
            !(a.state == WebAnimState::Finished && a.fillsForwards())) {
            eraseIndex(a);
            it = records_.erase(it);
            continue;
        }
        // Orphaned records whose element is gone hold nothing worth keeping.
        if (a.orphaned && !elem) {
            eraseIndex(a);
            it = records_.erase(it);
            continue;
        }

        ++it;
    }

    removeReplaced();
    return svgAnimating() || anyActive || anyCompleted;
}

// ---------------------------------------------------------------------------
// SVG's animations, on the same clock
// ---------------------------------------------------------------------------

void WebAnimationManager::attachSvg(dom::Document* doc) {
    if (std::find(svgDocs_.begin(), svgDocs_.end(), doc) == svgDocs_.end()) svgDocs_.push_back(doc);
}

bool WebAnimationManager::svgAnimating() {
    if (svgDocs_.empty()) return false;
    std::erase_if(svgDocs_, [](const dom::Document* d) { return !dom::Document::isLiveDocument(d) || !d->svgAnimations(); });
    return std::any_of(svgDocs_.begin(), svgDocs_.end(),
                       [](const dom::Document* d) { return d->svgAnimations()->animating(); });
}

void WebAnimationManager::markSvgAnimating() {
    if (!svgAnimating()) return;
    for (dom::Document* d : svgDocs_)
        if (d->svgAnimations()->animating()) d->markPaintDirty();
}

void WebAnimationManager::deliverSvgEvents() {
    // A listener may close a document or make one.
    const std::vector<dom::Document*> docs = svgDocs_;
    for (dom::Document* d : docs) {
        if (!dom::Document::isLiveDocument(d) || !d->svgAnimations()) continue;
        std::vector<std::pair<ElementHandle, SvgAnimations::Fired>> due;
        for (const SvgAnimations::Fired& f : d->svgAnimations()->takeEvents()) due.emplace_back(ElementHandle(d, f.element), f);
        for (auto& [handle, f] : due) {
            Element* el = handle.get();
            if (!el) continue;
            // (detail: the count of a repeatEvent.)
            CustomEvent event(f.type, false, false);
            event.setDetail(std::to_string(f.repeat));
            event.setIsTrusted(true);
            dispatchDomEvent(el, event);
        }
    }
}

// Web Animations §5.5 "Replacing animations": a finished, forwards-filling
// script animation whose every property is also animated by a later such
// animation on the same element contributes nothing any more. It is removed
// (a `remove` event for script, replaceState "removed") unless persist() was
// called — without this, every fire-and-forget `fill: 'forwards'` animation
// stayed in the stack for the life of the element.
void WebAnimationManager::removeReplaced() {
    auto replaceable = [](const WebAnimation& a) {
        return !a.cssOwned && a.state == WebAnimState::Finished && a.fillsForwards() &&
               a.replaceState != WebAnimReplaceState::Removed && a.elem;
    };
    std::unordered_set<const dom::Element*> elems;
    for (const auto& [id, a] : records_)
        if (replaceable(a) && a.replaceState == WebAnimReplaceState::Active) elems.insert(a.elem);
    if (elems.empty()) return;

    std::vector<uint64_t> doomed;
    for (const dom::Element* elem : elems)
    for (PseudoId pseudo : {PseudoId::None, PseudoId::Before, PseudoId::After}) {
        std::vector<const WebAnimation*> stack;
        auto range = byElem_.equal_range(elem);
        for (auto it = range.first; it != range.second; ++it) {
            const WebAnimation* a = find(it->second);
            if (a && a->pseudo == pseudo && replaceable(*a)) stack.push_back(a);
        }
        if (stack.size() < 2) continue;
        std::sort(stack.begin(), stack.end(),
                  [](const WebAnimation* x, const WebAnimation* y) { return compositeOrderLess(*x, *y); });
        // Walk from the top of the stack down, collecting what is covered.
        std::unordered_set<std::string> covered;
        for (size_t i = stack.size(); i-- > 0;) {
            const WebAnimation& a = *stack[i];
            bool allCovered = !covered.empty();
            for (const auto& kf : a.keyframes)
                for (const auto& [p, v] : kf.props)
                    if (!covered.count(p)) allCovered = false;
            if (allCovered && a.replaceState == WebAnimReplaceState::Active) {
                doomed.push_back(a.id);
                continue;
            }
            for (const auto& kf : a.keyframes)
                for (const auto& [p, v] : kf.props) covered.insert(p);
        }
    }
    for (uint64_t id : doomed) {
        WebAnimation* a = find(id);
        if (!a) continue;
        a->replaceState = WebAnimReplaceState::Removed;
        if (a->wrapped) pendingRemoved_.push_back(id);
        else erase(id);
    }
}

bool WebAnimationManager::hasActive(dom::Element* elem) const {
    auto range = byElem_.equal_range(elem);
    for (auto it = range.first; it != range.second; ++it) {
        auto rIt = records_.find(it->second);
        if (rIt == records_.end()) continue;
        const WebAnimation& a = rIt->second;
        if (a.elem != elem || a.nodeId != elem->nodeId()) continue;
        if (a.state == WebAnimState::Running && !a.timeline && !isViewTransitionPseudo(a.pseudo)) return true;
    }
    return false;
}

// Web Animations §4.5.6: its effect is current (it has yet to end, or plays
// back into its interval) or in effect.
bool WebAnimationManager::isRelevant(const WebAnimation& a, double now) const {
    if (a.replaceState == WebAnimReplaceState::Removed || !a.hasEffect) return false;
    if (a.timeline) return a.state != WebAnimState::Idle;
    double iteration = 0, local = 0;
    switch (a.phaseAt(now, iteration, local)) {
        case WebAnimPhase::Idle: return false;
        case WebAnimPhase::Active: return true;
        case WebAnimPhase::Before: return a.playbackRate > 0 || a.fillsBackwards();
        case WebAnimPhase::After: return a.playbackRate < 0 || a.fillsForwards();
    }
    return false;
}

std::vector<uint64_t> WebAnimationManager::animationsFor(const dom::Element* elem,
                                                         double now, PseudoId pseudo) const {
    std::vector<uint64_t> out;
    for (const WebAnimation* a : stackFor(elem, false, pseudo))
        if (isRelevant(*a, now)) out.push_back(a->id);
    return out;
}

// The child indices from the root down (a shadow root is its host's first
// child, index -1).
// Lexicographic order of these paths is tree order: an ancestor's path is a
// prefix of its descendants', and prefixes sort first.
std::vector<int> treePath(const dom::Node* n) {
    std::vector<int> path;
    while (n) {
        const dom::Node* parent = n->parentNode();
        if (!parent) {
            if (auto* sr = dynamic_cast<const dom::ShadowRoot*>(n)) {
                path.push_back(-1);
                n = sr->host();
                continue;
            }
            break;
        }
        const auto& kids = parent->childNodes();
        auto it = std::find(kids.begin(), kids.end(), n);
        path.push_back(static_cast<int>(it - kids.begin()));
        n = parent;
    }
    std::reverse(path.begin(), path.end());
    return path;
}

std::vector<uint64_t> WebAnimationManager::allAnimations(double now) const {
    // Document composite order (Web Animations §5.4.2 with CSS Transitions 2
    // / CSS Animations 2): CSS transitions, then CSS animations, each sorted
    // by the tree order of their owning elements and then by their order on
    // the element; then script animations in creation order.
    std::vector<const WebAnimation*> list;
    std::unordered_map<const dom::Element*, std::vector<int>> paths;
    for (const auto& [id, a] : records_) {
        if (!a.elem || !isRelevant(a, now)) continue;
        // Of elements in the document, not those taken out of it.
        dom::Element* el = resolveElement(a);
        if (!el || !isConnected(el)) continue;
        if (a.cssOwned && !paths.count(a.elem)) paths.emplace(a.elem, treePath(el));
        list.push_back(&a);
    }
    std::sort(list.begin(), list.end(), [&](const WebAnimation* x, const WebAnimation* y) {
        const bool xs = x->cssOwned, ys = y->cssOwned;
        if (xs != ys) return xs;
        if (xs && x->isCssTransition != y->isCssTransition) return x->isCssTransition;
        if (xs && x->elem != y->elem) {
            const auto& px = paths[x->elem];
            const auto& py = paths[y->elem];
            if (px != py) return px < py;
        }
        return compositeOrderLess(*x, *y);
    });
    std::vector<uint64_t> out;
    out.reserve(list.size());
    for (const WebAnimation* a : list) out.push_back(a->id);
    return out;
}

} // namespace bro::dom
