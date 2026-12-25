#include "engine/interest_invokers.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/host_runtime_bridge.h"

#include <algorithm>
#include <cstdlib>
#include <string>

namespace bro::engine {

namespace {

constexpr double kNormalMs = 500.0;
constexpr double kNever = 1e9;

// The invoker `el` is or is in, when what it names is there.
dom::Element* invokerAt(dom::Element* el) {
    for (; el; el = el->parentElement()) {
        if (!el->hasAttribute("interestfor")) continue;
        const bool takes = dom::isHtmlTag(el, "BUTTON") || dom::isHtmlTag(el, "A") || dom::isHtmlTag(el, "AREA") ||
                           (el->ns() == dom::Element::Namespace::SVG && el->localName() == "a");
        if (takes) return hostRuntimeBridge().interestTarget(el) ? el : nullptr;
    }
    return nullptr;
}

bool isIn(const dom::Element* around, const dom::Element* el) {
    for (; el; el = el->parentElement())
        if (el == around) return true;
    return false;
}

double delayOf(const dom::Element* el, const char* property) {
    const auto& style = el->computedStyle();
    const auto it = style.find(property);
    if (it == style.end()) return kNormalMs;
    char* end = nullptr;
    const double n = std::strtod(it->second.c_str(), &end);
    if (end == it->second.c_str()) return kNormalMs;
    return std::max(0.0, std::string(end) == "ms" ? n : n * 1000.0);
}

}  // namespace

void InterestInvokers::update(dom::Document* doc, dom::Element* hovered, double nowMs) {
    dom::Element* shown = shown_.get();
    dom::Element* focused = doc && doc->focusVisible() ? doc->activeElement() : nullptr;
    dom::Element* wanted = invokerAt(hovered);
    if (!wanted) wanted = invokerAt(focused);
    // Interest is kept from in the target as well.
    if (shown && wanted != shown) {
        const dom::Element* target = hostRuntimeBridge().interestTarget(shown);
        if (target && (isIn(target, hovered) || isIn(target, focused))) wanted = shown;
    }

    if (refused_.get() != wanted) refused_.reset();
    if (wanted && wanted != shown && refused_.get() != wanted) {
        if (waiting_.get() != wanted) {
            waiting_ = dom::ElementHandle(wanted->document(), wanted);
            showAt_ = nowMs + delayOf(wanted, "interest-delay-start");
        }
    } else {
        waiting_.reset();
    }
    if (!shown || wanted == shown) loseAt_ = -1.0;
    else if (loseAt_ < 0.0) loseAt_ = nowMs + delayOf(shown, "interest-delay-end");

    const bool shows = waiting_.get() && nowMs >= showAt_;
    if (shown && ((loseAt_ >= 0.0 && nowMs >= loseAt_) || shows)) {
        loseAt_ = -1.0;
        // (One kept by a listener of `loseinterest` is asked again.)
        if (hostRuntimeBridge().loseInterest(shown)) shown_.reset();
    }
    if (shows) {
        dom::Element* next = waiting_.get();   // the page's code has run
        waiting_.reset();
        if (next && !shown_.get()) {
            const dom::ElementHandle asked(next->document(), next);
            (hostRuntimeBridge().showInterest(next) ? shown_ : refused_) = asked;
        }
    }
}

double InterestInvokers::msUntilDue(double nowMs) const {
    double due = kNever;
    if (waiting_.get()) due = std::min(due, showAt_ - nowMs);
    if (shown_.get() && loseAt_ >= 0.0) due = std::min(due, loseAt_ - nowMs);
    return std::max(0.0, due);
}

}  // namespace bro::engine
