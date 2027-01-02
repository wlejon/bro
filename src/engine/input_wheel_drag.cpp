#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/replaced_elements.h"
#include "engine/input_common.h"
#include "engine/overflow.h"
#include "engine/overlay.h"
#include "engine/settings.h"
#include "dom/anchor_follow.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/scroll_controls.h"
#include "layout/el_textarea.h"
#include "platform/keys.h"
#include "platform/wheel.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace bro::engine {

void Engine::Impl::dispatchScrollEvent(dom::Element* el) {
    dom::dispatchScroll(el, "scroll");
}

void Engine::Impl::setViewportScrollY(float y) {
    if (document_ && y != scrollY_) document_->noteScrolled(nullptr, 0.0f, scrollY_);
    scrollY_ = y;
    if (!document_) return;
    const bool moved = document_->viewportScrollY() != y;
    document_->setViewportScroll(0.0f, y);
    if (moved) {
        dom::noteAnchorScroll(*document_);
        dom::noteScrollControls(*document_, nullptr);
    }
}

void Engine::Impl::updateDocumentHeight() {
    if (!document_ || !document_->documentElement()) return;
    const auto& box = document_->documentElement()->layoutBox();
    float h = box.marginBox().height;
    // The root's scrollable overflow, in the same space as its box (the
    // parent-less root's, i.e. the page's): where content overflowing <html>
    // ends, so the page scrolls to the last of it.
    const auto& sb = box.scrollBounds;
    if (sb.width >= 0.0f) h = std::max(h, sb.y + sb.height);
    documentHeight_ = h;
}

float Engine::Impl::userScrollHeight() const {
    if (!document_) return 0.0f;
    auto overflowY = [](const dom::Element* el) -> std::string {
        if (!el) return "visible";
        const auto& cs = el->computedStyle();
        auto it = cs.find("overflow-y");
        return it == cs.end() ? std::string("visible") : it->second;
    };
    std::string ov = overflowY(document_->documentElement());
    if (ov == "visible") ov = overflowY(document_->body());
    if (ov == "hidden" || ov == "clip") return 0.0f;
    return documentHeight_;
}

void Engine::scrollViewportTo(float y) {
    if (!impl_->document_) return;
    flushLayoutForRead(impl_->document_.get());
    if (!std::isfinite(y)) y = 0.0f;
    const float maxScroll =
        std::max(0.0f, impl_->documentHeight_ - static_cast<float>(contentHeight()));
    const float prev = impl_->scrollY_;
    impl_->setViewportScrollY(std::clamp(y, 0.0f, maxScroll));
    // A programmatic scroll replaces whatever a wheel gesture still had to go.
    impl_->wheelResidualY_ = 0.0f;
    if (impl_->scrollY_ != prev) {
        impl_->uiDirty_ = true;
        impl_->dispatchScrollEvent(impl_->document_->documentElement());
    }
}

bool Engine::Impl::iframeHandleWheel(dom::Element* frameEl, float docX, float docY,
                                     float pxX, float pxY, int mod) {
    auto* dp = static_cast<IframeDoc*>(frameEl->iframeDoc());
    if (!dp || !dp->document) return false;
    const dom::AbsoluteRect box = dom::absoluteContentBox(frameEl);
    const float lx = docX - box.x, ly = docY - box.y;
    dom::Element* sub = iframeHitTest(dp, lx, ly);
    if (!sub) return false;
    if (sub->iframeDoc() && iframeHandleWheel(sub, lx, ly, pxX, pxY, mod)) return true;   // a frame in it

    dom::WheelEvent wheelEvt("wheel", true, true);
    populateMouseEvent(wheelEvt, lx, ly, -1, input_.pressedButtons, 0.0f, 0.0f, 0.0f, mod, 0.0f);
    wheelEvt.setDeltaX(static_cast<double>(pxX));
    wheelEvt.setDeltaY(static_cast<double>(-pxY));
    wheelEvt.setDeltaZ(0.0);
    wheelEvt.setDeltaMode(dom::WheelEvent::DOM_DELTA_PIXEL);
    applyMouseOffset(wheelEvt, sub);
    dom::dispatchDomEvent(sub, wheelEvt);
    if (wheelEvt.defaultPrevented()) return true;
    if (frameEl->iframeDoc() != dp || !dp->document) return true;   // a listener took the frame away

    bool took = false;
    for (const bool horizontal : {true, false}) {
        const float delta = horizontal ? pxX : -pxY;
        if (delta == 0.0f) continue;
        bool moved = false;
        dom::Element* el = wheelScrollChain(sub, horizontal, delta, moved);
        if (!el) continue;
        took = true;
        if (!moved) continue;
        dp->document->markDirty();
        uiDirty_ = true;
        dom::dispatchScroll(el, "scroll");
        if (frameEl->iframeDoc() != dp || !dp->document) return true;
        sub = iframeHitTest(dp, lx, ly);
        if (!sub) break;
    }
    return took;
}

void Engine::handleWheel(float x, float y, float dx, float dy) {
    noteUserActivity();
    if (impl_->input_.inputAssist.invertScroll) {
        dx = -dx;
        dy = -dy;
    }
    impl_->dismissTitleTooltip();
    if (!impl_->document_) return;

    // Over a <remoteview> the wheel scrolls its screen, not the page.
    if (impl_->remoteWheel(x, y, dx, dy)) return;

    if (const OverlayContext oc = impl_->overlayContextNow(); impl_->overlayMgr_->handleWheel(x, impl_->overlayMouseY(y), dx, dy)) {
        impl_->markOverlayLayerDirty(oc);
        return;
    }

    if (impl_->systemPanels_->anyVisible() && impl_->systemHandleWheel(x, y, dx, dy)) {
        impl_->uiDirty_ = true;
        return;
    }

    // What is under the pointer, and which scrollers take the wheel, go by the
    // styles as script has left them.
    flushLayoutForRead(impl_->document_.get());
    float docX = x, docY = y - static_cast<float>(contentTop()) + impl_->scrollY_;
    dom::Element* target = hitTest(docX, docY);
    const dom::ElementHandle targetH(impl_->document_.get(), target);

    platform::shiftWheelToHorizontal(dx, dy, (currentModState() & platform::kmod::Shift) != 0);
    const float pxPerTick = impl_->input_.config.scrollSpeed;
    const float pxX = platform::wheelDeltaToPixels(dx, pxPerTick);
    const float pxY = platform::wheelDeltaToPixels(dy, pxPerTick);

    if (target && target->iframeDoc() && impl_->iframeHandleWheel(target, docX, docY, pxX, pxY, currentModState())) return;
    target = targetH.get();

    if (target) {
        dom::WheelEvent wheelEvt("wheel", true, true);
        int mod = currentModState();
        populateMouseEvent(wheelEvt, x, y, -1, impl_->input_.pressedButtons,
                           x - impl_->input_.lastMouseX, y - impl_->input_.lastMouseY, impl_->scrollY_, mod,
                           static_cast<float>(contentTop()));
        // +dy is "scroll up", the DOM's +deltaY "toward the bottom": negate.
        // +dx is already the DOM's "toward the right".
        wheelEvt.setDeltaX(static_cast<double>(pxX));
        wheelEvt.setDeltaY(static_cast<double>(-pxY));
        wheelEvt.setDeltaZ(0.0);
        wheelEvt.setDeltaMode(dom::WheelEvent::DOM_DELTA_PIXEL);
        applyMouseOffset(wheelEvt, target);
        impl_->dispatchEvent(target, wheelEvt);

        if (wheelEvt.defaultPrevented()) {
            return;
        }
        target = targetH.get();
        // A <terminal> scrolls its history (or reports the wheel to the program).
        if (target && impl_->terminalWheel(target, docX, docY, platform::verticalWheelDelta(dx, dy))) {
            impl_->uiDirty_ = true;
            return;
        }
    }

    // A horizontal delta goes to the nearest horizontal scroller that can still
    // take it (Chromium: a vertical-only wheel never scrolls sideways, but a
    // horizontal one — tilt wheel, trackpad, Shift+wheel — does). The viewport
    // does not scroll horizontally, so what nothing takes is dropped.
    dom::Element* scrolledX = nullptr;
    if (pxX != 0.0f) {
        bool movedX = false;
        scrolledX = wheelScrollChain(targetH.get(), true, pxX, movedX);
        const bool absorbedX = scrolledX && movedX && scrolledX->scrollAbsorbed();
        if (movedX) impl_->noteUserScroll(scrolledX);
        if (movedX) impl_->dispatchScrollEvent(scrolledX);
        // A scroll the compositor took (Element::scrollAbsorbed) records nothing.
        if (scrolledX && !absorbedX) impl_->markAppBaseDirty();
    }
    // A horizontal delta nothing took may still be a vertical swipe in
    // disguise (platform::verticalWheelDelta); one that was taken is not.
    const float pxV = scrolledX ? pxY
        : platform::wheelDeltaToPixels(platform::verticalWheelDelta(dx, dy), pxPerTick);
    if (scrolledX && pxV == 0.0f) return;

    auto* activeEl = impl_->document_ ? impl_->document_->activeElement() : nullptr;
    auto* textarea = getElTextarea(activeEl);
    if (textarea && textarea->isFocused()) {
        float scroll = textarea->scrollY() - pxV;
        scroll = std::max(scroll, 0.0f);
        textarea->setScrollY(scroll);
        impl_->markAppBaseDirty();
        return;
    }

    dom::Element* liveTarget = targetH.get();
    auto* hoverTa = getElTextarea(liveTarget);
    if (hoverTa) {
        float scroll = hoverTa->scrollY() - pxV;
        scroll = std::max(scroll, 0.0f);
        hoverTa->setScrollY(scroll);
        liveTarget->notePaintChanged();  // an unfocused textarea's paint is cached
        impl_->markAppBaseDirty();
        return;
    }

    {
        bool movedY = false;
        if (dom::Element* el = wheelScrollChain(liveTarget, false, -pxV, movedY)) {
            const bool absorbedY = movedY && el->scrollAbsorbed();
            if (movedY) impl_->noteUserScroll(el);
            if (movedY) impl_->dispatchScrollEvent(el);
            if (!absorbedY) impl_->markAppBaseDirty();
            return;
        }
    }

    impl_->wheelResidualY_ -= pxV;
    impl_->uiDirty_ = true;
}

void Engine::Impl::noteUserScroll(dom::Element* el) {
    if (document_ && document_->scrollMotion()) document_->scrollMotion()->noteUserScroll(el);
}

void Engine::tickScrolls(float frameDtSec) {
    dom::ScrollMotion* motion = impl_->document_ ? impl_->document_->scrollMotion() : nullptr;
    if (!motion) return;
    dom::ScrollFrame f;
    f.dtMs = frameDtSec * 1000.0f;
    f.viewportH = static_cast<float>(contentHeight());
    f.viewportMaxY = std::max(0.0f, impl_->documentHeight_ - f.viewportH);
    f.scrollViewport = [this](float y) { scrollViewportTo(y); };
    f.viewportHeld = impl_->viewportScrollbar_.isDragging() || impl_->wheelResidualY_ != 0.0f;
    f.held = impl_->elementScrollbar_.isDragging() && impl_->input_.scrollbarDragTarget ? impl_->input_.scrollbarDragTarget.get() : nullptr;
    motion->tick(f);
}

void Engine::drainWheelSmoothing(float frameDtSec) {
    if (impl_->wheelResidualY_ == 0.0f) return;

    constexpr float kSmoothRate = 60.0f;
    float t = 1.0f - std::exp(-frameDtSec * kSmoothRate);
    if (t > 1.0f) t = 1.0f;

    float apply = impl_->wheelResidualY_ * t;
    if (std::abs(impl_->wheelResidualY_) < 0.5f) {
        apply = impl_->wheelResidualY_;
        impl_->wheelResidualY_ = 0.0f;
    } else {
        impl_->wheelResidualY_ -= apply;
    }

    if (!impl_->document_) { impl_->wheelResidualY_ = 0.0f; return; }

    // A viewport whose overflow is hidden does not scroll by wheel; it keeps
    // whatever offset script gave it.
    if (impl_->userScrollHeight() <= 0.0f) { impl_->wheelResidualY_ = 0.0f; return; }
    float maxScroll = std::max(0.0f, impl_->documentHeight_ - static_cast<float>(contentHeight()));
    float prevScroll = impl_->scrollY_;
    impl_->setViewportScrollY(std::clamp(impl_->scrollY_ + apply, 0.0f, maxScroll));
    if (impl_->scrollY_ == 0.0f || impl_->scrollY_ == maxScroll) {
        impl_->wheelResidualY_ = 0.0f;
    }
    if (impl_->scrollY_ != prevScroll) {
        impl_->noteUserScroll(nullptr);
        if (impl_->document_->documentElement()) {
            impl_->dispatchScrollEvent(impl_->document_->documentElement());
        }
        impl_->uiDirty_ = true;
    }
}

void Engine::handleDropFile(const std::vector<std::string>& paths, float x, float y) {
    if (!impl_->document_) return;
    if (paths.empty()) return;

    float dropX = (x >= 0) ? x : impl_->input_.lastMouseX;
    float dropY = (y >= 0) ? y : impl_->input_.lastMouseY;
    float docX = dropX, docY = dropY - static_cast<float>(contentTop()) + impl_->scrollY_;
    dom::Element* target = hitTest(docX, docY);
    if (!target) target = impl_->document_->body();
    if (!target) return;

    // The user handed these to the app: the powerbox (app_permissions.h).
    appPermissions().grantPicked(paths);
    const dom::ElementHandle targetH(impl_->document_.get(), target);
    for (const char* type : { "dragenter", "dragover", "drop" }) {
        dom::Element* live = targetH.get();
        if (!live) break;
        dom::DragEvent evt(type, true, true);
        for (const auto& p : paths) evt.addFile(p);
        evt.setIsTrusted(true);
        impl_->dispatchEvent(live, evt);
    }
}

void Engine::handleDropText(const std::string& text, float x, float y) {
    if (!impl_->document_) return;

    float dropX = (x >= 0) ? x : impl_->input_.lastMouseX;
    float dropY = (y >= 0) ? y : impl_->input_.lastMouseY;
    float docX = dropX, docY = dropY - static_cast<float>(contentTop()) + impl_->scrollY_;
    dom::Element* target = hitTest(docX, docY);
    if (!target) target = impl_->document_->body();
    if (!target) return;

    const float clientY = dropY - static_cast<float>(contentTop());
    const dom::ElementHandle keep(impl_->document_.get(), target);
    bool cancelled = false;
    for (const char* type : { "dragenter", "dragover", "drop" }) {
        target = keep.get();
        if (!target) return;
        dom::DragEvent evt(type, true, true);
        evt.setDataText(text);
        evt.setClientX(dropX);
        evt.setClientY(clientY);
        evt.setIsTrusted(true);
        impl_->dispatchEvent(target, evt);
        cancelled = evt.defaultPrevented();
    }
    // A drop the page left alone goes into the field it is on.
    if (!cancelled && keep.get()) impl_->editDrop(keep.get(), {text, ""}, dropX, clientY);
}

} // namespace bro::engine
