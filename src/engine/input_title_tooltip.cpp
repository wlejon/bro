// The engine's side of TitleTooltip: the title under the pointer each frame,
// the inputs that dismiss it, and the idle loop's wait for it to show; and that
// of InterestInvokers, which goes by the same pointer.
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/overlay.h"
#include "engine/title_tooltip.h"

#include "dom/element.h"

namespace bro::engine {

namespace {

// The title the pointer is over: the nearest element at or above `el` with a
// title attribute (an empty one there hides any further up, as in HTML).
dom::Element* titleOwner(dom::Element* el) {
    for (; el; el = el->parentElement())
        if (el->hasAttribute("title")) return el->getAttribute("title").empty() ? nullptr : el;
    return nullptr;
}

}  // namespace

// What the pointer is over while it is at rest on the page: not held down, not
// locked, not under a menu or picker the page's input goes to.
dom::Element* Engine::Impl::restedOn() {
    if (!input_.pointerInWindow || input_.pressedButtons != 0 || input_.lockedElement.get()) return nullptr;
    return overlayMgr_ && overlayMgr_->hasModal() ? nullptr : input_.hoveredElement.get();
}

void Engine::Impl::tickInterest() {
    if (document_) interest_.update(document_.get(), restedOn(), clock_.now());
}

double Engine::Impl::interestDueInMs() const {
    if (clock_.effectiveScale() <= 0.0) return kIdlePollMs;
    return interest_.msUntilDue(clock_.now()) / clock_.effectiveScale();
}

void Engine::Impl::tickTitleTooltip() {
    if (!titleTooltip_) return;
    if (input_.pressedButtons != 0) return pressTitleTooltip();
    dom::Element* owner = titleOwner(restedOn());
    static const std::string kNone;
    const std::string& title = owner ? owner->getAttribute("title") : kNone;
    const float y = input_.lastMouseY - static_cast<float>(engine_.contentTop());
    if (titleTooltip_->update(title, owner ? owner->nodeId() : 0, input_.lastMouseX, y, clock_.now()))
        markAppBaseDirty();
}

void Engine::Impl::dismissTitleTooltip() {
    if (titleTooltip_ && titleTooltip_->dismiss()) markAppBaseDirty();
}

void Engine::Impl::pressTitleTooltip() {
    if (titleTooltip_ && titleTooltip_->press()) markAppBaseDirty();
}

double Engine::Impl::titleTooltipDueInMs() const {
    // The engine's clock, which headless advanceTime moves; held while bro.time pauses.
    if (!titleTooltip_ || clock_.effectiveScale() <= 0.0) return kIdlePollMs;
    return titleTooltip_->msUntilShow(clock_.now()) / clock_.effectiveScale();
}

}  // namespace bro::engine
