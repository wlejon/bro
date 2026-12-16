#include "engine/engine.h"
#include "engine/replaced_elements.h"
#include "engine/input_common.h"
#include "engine/overflow.h"
#include "engine/overlay.h"
#include "engine/settings.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "layout/el_textarea.h"
#include "platform/keys.h"
#include "platform/wheel.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace bro::engine {

void Engine::dispatchScrollEvent(dom::Element* el) {
    if (!el) return;
    dom::Event evt("scroll", false, false);
    evt.setIsTrusted(true);
    dispatchEvent(el, evt);
}

void Engine::setViewportScrollY(float y) {
    if (document_ && y != scrollY_) document_->noteScrolled();
    scrollY_ = y;
    if (document_) document_->setViewportScroll(0.0f, y);
}

void Engine::updateDocumentHeight() {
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

float Engine::userScrollHeight() const {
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
    if (!document_) return;
    flushLayoutForRead(document_.get());
    if (!std::isfinite(y)) y = 0.0f;
    const float maxScroll =
        std::max(0.0f, documentHeight_ - static_cast<float>(contentHeight()));
    const float prev = scrollY_;
    setViewportScrollY(std::clamp(y, 0.0f, maxScroll));
    // A programmatic scroll replaces whatever a wheel gesture still had to go.
    wheelResidualY_ = 0.0f;
    if (scrollY_ != prev) {
        uiDirty_ = true;
        dispatchScrollEvent(document_->documentElement());
    }
}

void Engine::handleWheel(float x, float y, float dx, float dy) {
    noteUserActivity();
    if (inputAssist_.invertScroll) {
        dx = -dx;
        dy = -dy;
    }
    dismissTitleTooltip();
    if (!document_) return;

    // Over a <remoteview> the wheel scrolls its screen, not the page.
    if (remoteWheel(x, y, dx, dy)) return;

    if (const OverlayContext oc = overlayContextNow(); overlayMgr_->handleWheel(x, overlayMouseY(y), dx, dy)) {
        markOverlayLayerDirty(oc);
        return;
    }

    if (systemPanels_->anyVisible() && systemHandleWheel(x, y, dx, dy)) {
        uiDirty_ = true;
        return;
    }

    float docX = x, docY = y - static_cast<float>(contentTop()) + scrollY_;
    dom::Element* target = hitTest(docX, docY);

    platform::shiftWheelToHorizontal(dx, dy, (currentModState() & platform::kmod::Shift) != 0);
    const float pxPerTick = inputConfig_.scrollSpeed;
    const float pxX = platform::wheelDeltaToPixels(dx, pxPerTick);
    const float pxY = platform::wheelDeltaToPixels(dy, pxPerTick);

    if (target) {
        dom::WheelEvent wheelEvt("wheel", true, true);
        int mod = currentModState();
        populateMouseEvent(wheelEvt, x, y, -1, pressedButtons_,
                           x - lastMouseX_, y - lastMouseY_, scrollY_, mod,
                           static_cast<float>(contentTop()));
        // +dy is "scroll up", the DOM's +deltaY "toward the bottom": negate.
        // +dx is already the DOM's "toward the right".
        wheelEvt.setDeltaX(static_cast<double>(pxX));
        wheelEvt.setDeltaY(static_cast<double>(-pxY));
        wheelEvt.setDeltaZ(0.0);
        wheelEvt.setDeltaMode(dom::WheelEvent::DOM_DELTA_PIXEL);
        applyMouseOffset(wheelEvt, target);
        dispatchEvent(target, wheelEvt);

        if (wheelEvt.defaultPrevented()) {
            return;
        }
        // A <terminal> scrolls its history (or reports the wheel to the program).
        if (terminalWheel(target, docX, docY, platform::verticalWheelDelta(dx, dy))) {
            uiDirty_ = true;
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
        scrolledX = wheelScrollChain(target, true, pxX, movedX);
        if (movedX) dispatchScrollEvent(scrolledX);
        // A scroll the compositor took (Element::scrollAbsorbed) records nothing.
        if (scrolledX && !(movedX && scrolledX->scrollAbsorbed())) markAppBaseDirty();
    }
    // A horizontal delta nothing took may still be a vertical swipe in
    // disguise (platform::verticalWheelDelta); one that was taken is not.
    const float pxV = scrolledX ? pxY
        : platform::wheelDeltaToPixels(platform::verticalWheelDelta(dx, dy), pxPerTick);
    if (scrolledX && pxV == 0.0f) return;

    auto* activeEl = document_->activeElement();
    auto* textarea = getElTextarea(activeEl);
    if (textarea && textarea->isFocused()) {
        float scroll = textarea->scrollY() - pxV;
        scroll = std::max(scroll, 0.0f);
        textarea->setScrollY(scroll);
        markAppBaseDirty();
        return;
    }

    auto* hoverTa = getElTextarea(target);
    if (hoverTa) {
        float scroll = hoverTa->scrollY() - pxV;
        scroll = std::max(scroll, 0.0f);
        hoverTa->setScrollY(scroll);
        target->notePaintChanged();  // an unfocused textarea's paint is cached
        markAppBaseDirty();
        return;
    }

    {
        bool movedY = false;
        if (dom::Element* el = wheelScrollChain(target, false, -pxV, movedY)) {
            if (movedY) dispatchScrollEvent(el);
            if (!(movedY && el->scrollAbsorbed())) markAppBaseDirty();
            return;
        }
    }

    wheelResidualY_ -= pxV;
    uiDirty_ = true;
}

void Engine::drainWheelSmoothing(float frameDtSec) {
    if (wheelResidualY_ == 0.0f) return;

    constexpr float kSmoothRate = 60.0f;
    float t = 1.0f - std::exp(-frameDtSec * kSmoothRate);
    if (t > 1.0f) t = 1.0f;

    float apply = wheelResidualY_ * t;
    if (std::abs(wheelResidualY_) < 0.5f) {
        apply = wheelResidualY_;
        wheelResidualY_ = 0.0f;
    } else {
        wheelResidualY_ -= apply;
    }

    if (!document_) { wheelResidualY_ = 0.0f; return; }

    // A viewport whose overflow is hidden does not scroll by wheel; it keeps
    // whatever offset script gave it.
    if (userScrollHeight() <= 0.0f) { wheelResidualY_ = 0.0f; return; }
    float maxScroll = std::max(0.0f, documentHeight_ - static_cast<float>(contentHeight()));
    float prevScroll = scrollY_;
    setViewportScrollY(std::clamp(scrollY_ + apply, 0.0f, maxScroll));
    if (scrollY_ == 0.0f || scrollY_ == maxScroll) {
        wheelResidualY_ = 0.0f;
    }
    if (scrollY_ != prevScroll) {
        if (document_->documentElement()) {
            dispatchScrollEvent(document_->documentElement());
        }
        uiDirty_ = true;
    }
}

void Engine::handleDropFile(const std::vector<std::string>& paths, float x, float y) {
    if (!document_) return;
    if (paths.empty()) return;

    float dropX = (x >= 0) ? x : lastMouseX_;
    float dropY = (y >= 0) ? y : lastMouseY_;
    float docX = dropX, docY = dropY - static_cast<float>(contentTop()) + scrollY_;
    dom::Element* target = hitTest(docX, docY);
    if (!target) target = document_->body();
    if (!target) return;

    // The user handed these to the app: the powerbox (app_permissions.h).
    appPermissions().grantPicked(paths);
    for (const char* type : { "dragenter", "dragover", "drop" }) {
        dom::DragEvent evt(type, true, true);
        for (const auto& p : paths) evt.addFile(p);
        evt.setIsTrusted(true);
        dispatchEvent(target, evt);
    }
}

void Engine::handleDropText(const std::string& text, float x, float y) {
    if (!document_) return;

    float dropX = (x >= 0) ? x : lastMouseX_;
    float dropY = (y >= 0) ? y : lastMouseY_;
    float docX = dropX, docY = dropY - static_cast<float>(contentTop()) + scrollY_;
    dom::Element* target = hitTest(docX, docY);
    if (!target) target = document_->body();
    if (!target) return;

    dom::DragEvent enterEvt("dragenter", true, true);
    enterEvt.setDataText(text);
    enterEvt.setIsTrusted(true);
    dispatchEvent(target, enterEvt);

    dom::DragEvent overEvt("dragover", true, true);
    overEvt.setDataText(text);
    overEvt.setIsTrusted(true);
    dispatchEvent(target, overEvt);

    dom::DragEvent dropEvt("drop", true, true);
    dropEvt.setDataText(text);
    dropEvt.setIsTrusted(true);
    dispatchEvent(target, dropEvt);
}

} // namespace bro::engine
