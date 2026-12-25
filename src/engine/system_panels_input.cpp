// Engine system panel input & inspection methods (split from system_panels.cpp).
#include "layout/svg_hit.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/input_common.h"
#include "engine/key_mapping.h"
#include "engine/overflow.h"
#include "engine/replaced_elements.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/box.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/key_handle_result.h"
#include "platform/window.h"
#include "layout/layout_node_adapter.h"
#include "platform/keys.h"
#include "platform/wheel.h"
#include "util/time.h"
#include <algorithm>

namespace bro::engine {

namespace {
// Engine::panelGesture() for the span of one trusted dispatch to a panel.
struct GestureScope {
    int& depth;
    explicit GestureScope(int& d) : depth(d) { ++depth; }
    ~GestureScope() { --depth; }
};
} // namespace

// ---------------------------------------------------------------------------
// Mouse input
// ---------------------------------------------------------------------------

dom::Element* Engine::Impl::systemHitTest(SystemDocument& doc, float x, float y) {
    if (!doc.document || !doc.document->documentElement()) return nullptr;
    if (doc.group == "captions") return nullptr;   // shown over the app, never in its way
    auto* root = doc.document->layoutRoot();
    if (!root) return nullptr;
    auto* node = htmlayout::layout::hitTest(root, x, y);
    auto* hit = layout::hitElement(node, x, y, 0.0f, renderer_.get());
    if (!hit) return nullptr;
    if (hit == doc.document->documentElement()) return nullptr;
    auto& tag = hit->tagName();
    if (tag == "BODY" && hit->layoutBox().fullHeight() < 1.0f) return nullptr;
    return hit;
}

bool Engine::Impl::systemHandleMouseDown(float x, float y, int button) {
    if (!systemPanels_->anyVisible()) return false;

    input_.systemMouseConsumed = false;
    for (auto& doc : systemPanels_->docs()) {
        if (!systemPanels_->visible(doc) || !doc.document) continue;
        ControlContext cctx{doc.document.get(),
                           renderer_.get(), window_.get(), systemPanels_->dirtyFlag(),
                           overlayMgr_.get(), OverlayContext::System,
                           viewportWidth_, viewportHeight_};
        auto* prevActive = doc.document->activeElement();
        auto disp = unfocusPreviousControl(cctx, prevActive);
        if (disp == ClickDisposition::Consumed) {
            input_.systemMouseConsumed = true;
            systemPanels_->markDirty();
            return true;
        }
    }

    for (int i = static_cast<int>(systemPanels_->docs().size()) - 1; i >= 0; i--) {
        auto& doc = systemPanels_->docs()[i];
        if (!systemPanels_->visible(doc) || !doc.document) continue;
        ScrollbarMetrics em;
        dom::Element* hitElem = findElementScrollbarHit(
            doc.document->documentElement(), x, y,
            0.0f, 0.0f, elementScrollbar_, em);
        if (!hitElem) continue;
        const float along = em.horizontal ? x : y;
        if (elementScrollbar_.thumbHitTest(x, y, em)) {
            elementScrollbar_.beginDrag(along, em);
            input_.scrollbarDragTarget.assign(doc.document.get(), hitElem);
            input_.scrollbarDragSystemDoc = &doc;
        } else if (pageElementScrollbar(hitElem, elementScrollbar_, em, along)) {
            systemPanels_->markDirty();
            doc.document->markDirty();
        }
        systemPanels_->markDirty();
        return true;
    }

    for (int i = static_cast<int>(systemPanels_->docs().size()) - 1; i >= 0; i--) {
        auto& doc = systemPanels_->docs()[i];
        if (!systemPanels_->visible(doc)) continue;
        dom::Element* target = systemHitTest(doc, x, y);
        if (target) {
            ControlContext cctx{doc.document.get(),
                               renderer_.get(), window_.get(), systemPanels_->dirtyFlag(),
                               overlayMgr_.get(), OverlayContext::System,
                               viewportWidth_, viewportHeight_};

            dom::MouseEvent evt("mousedown");
            evt.setClientX(static_cast<double>(x));
            evt.setClientY(static_cast<double>(y));
            evt.setButton(button);
            evt.setIsTrusted(true);
            applyMouseOffset(evt, target);

            PressIntent intent;
            intent.ordinal = pressOrdinal(doc.mouseState, target, x, y,
                                          util::currentTimeMs(),
                                          input_.config.doubleClickThresholdMs,
                                          input_.config.doubleClickDistancePx);
            intent.extend = (engine_.currentModState() & platform::kmod::Shift) != 0;

            input_.controlDragElement.reset();
            if (button == 0 &&
                (getElTextarea(target) ||
                 (getElInput(target) && getElInput(target)->isTextType(target)))) {
                input_.controlDragElement.assign(doc.document.get(), target);
                input_.controlDragIsPanel = true;
            }

            GestureScope gesture(input_.panelGesture);
            dispatchDocMousePress(cctx, doc.mouseState, target, evt, x, y, intent);
            return true;
        }
    }
    return false;
}

bool Engine::Impl::systemHandleMouseUp(float x, float y, int button) {
    if (!systemPanels_->anyVisible()) return false;

    if (input_.systemMouseConsumed) {
        input_.systemMouseConsumed = false;
        return true;
    }

    for (int i = static_cast<int>(systemPanels_->docs().size()) - 1; i >= 0; i--) {
        auto& doc = systemPanels_->docs()[i];
        if (!systemPanels_->visible(doc)) continue;
        dom::Element* target = systemHitTest(doc, x, y);

        if (target) {
            ControlContext cctx{doc.document.get(),
                               renderer_.get(), window_.get(), systemPanels_->dirtyFlag(),
                               overlayMgr_.get(), OverlayContext::System,
                               viewportWidth_, viewportHeight_};

            dom::MouseEvent upEvt("mouseup");
            upEvt.setClientX(static_cast<double>(x));
            upEvt.setClientY(static_cast<double>(y));
            upEvt.setButton(button);
            upEvt.setIsTrusted(true);
            applyMouseOffset(upEvt, target);

            GestureScope gesture(input_.panelGesture);
            dispatchDocMouseRelease(cctx, doc.mouseState, target, upEvt,
                                    x, y, button, 0, 0, 0, 0, x, y,
                                    util::currentTimeMs(),
                                    input_.config.doubleClickThresholdMs,
                                    input_.config.doubleClickDistancePx);

            if (doc.document) {
                auto* activeEl = doc.document->activeElement();
                auto* input = getElInput(activeEl);
                if (input && input->isDragging()) {
                    input->setDragging(false);
                    dom::Event changeEvt("change");
                    dispatchControlEvent(cctx, activeEl, changeEvt);
                }
            }
            return true;
        }
    }
    return false;
}

dom::Element* Engine::Impl::systemHoverHit(float x, float y, SystemDocument*& doc) {
    doc = nullptr;
    for (int i = static_cast<int>(systemPanels_->docs().size()) - 1; i >= 0; i--) {
        auto& d = systemPanels_->docs()[i];
        if (!systemPanels_->visible(d)) continue;
        if (dom::Element* target = systemHitTest(d, x, y)) {
            doc = &d;
            return target;
        }
    }
    return nullptr;
}

void Engine::Impl::systemSetHover(dom::Element* newTarget, SystemDocument* newDoc, float x, float y) {
    dom::Element* prevSysHover = input_.systemHoverTarget.get();
    if (newTarget == prevSysHover) return;
    if (prevSysHover && input_.systemHoverDoc) {
        dom::MouseEvent leaveEvt("mouseleave");
        leaveEvt.setClientX(static_cast<double>(x));
        leaveEvt.setClientY(static_cast<double>(y));
        dom::dispatchDomEvent(prevSysHover, leaveEvt);
    }
    if (newTarget && newDoc) {
        dom::MouseEvent enterEvt("mouseenter");
        enterEvt.setClientX(static_cast<double>(x));
        enterEvt.setClientY(static_cast<double>(y));
        dom::dispatchDomEvent(newTarget, enterEvt);
    }
    input_.systemHoverTarget.assign(newDoc ? newDoc->document.get() : nullptr, newTarget);
    input_.systemHoverDoc = newDoc;
    systemPanels_->markDirty();
}

bool Engine::Impl::systemHandleMouseMove(float x, float y) {
    if (!systemPanels_->anyVisible()) return false;

    SystemDocument* newDoc = nullptr;
    dom::Element* newTarget = systemHoverHit(x, y, newDoc);

    systemSetHover(newTarget, newDoc, x, y);

    if (newTarget && newDoc) {
        dom::MouseEvent moveEvt("mousemove");
        moveEvt.setClientX(static_cast<double>(x));
        moveEvt.setClientY(static_cast<double>(y));
        dom::dispatchDomEvent(newTarget, moveEvt);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Keyboard input (modal panels)
// ---------------------------------------------------------------------------

// A shown Preferences document's focused text field, and its document.
dom::Element* Engine::Impl::systemFocusedField(SystemDocument*& docOut) {
    docOut = nullptr;
    if (!systemPanels_->settingsVisible()) return nullptr;
    for (auto& doc : systemPanels_->docs()) {
        if ((doc.group != "nav" && doc.group != "settings") || !systemPanels_->visible(doc) || !doc.document) continue;
        dom::Element* el = doc.document->activeElement();
        if (!el) continue;
        auto* input = getElInput(el);
        auto* ta = getElTextarea(el);
        if ((input && input->isFocused() && input->isTextType(el)) || (ta && ta->isFocused())) {
            docOut = &doc;
            return el;
        }
    }
    return nullptr;
}

// A key or text's edit of a panel's field: its input and change events in
// that document, and a field that lets go of focus, blurred.
void Engine::Impl::systemApplyFieldResult(SystemDocument& doc, dom::Element* el, const layout::KeyHandleResult& r) {
    if (r.dispatchInput) {
        dom::InputEvent evt("input");
        evt.setData(r.inputData);
        evt.setInputType(r.inputType);
        evt.setIsTrusted(true);
        dom::dispatchDomEvent(el, evt);
    }
    if (r.dispatchChange || (r.unfocus && takeValueChange(el))) {
        dom::Event change("change");
        change.setIsTrusted(true);
        dom::dispatchDomEvent(el, change);
    }
    if (r.unfocus && doc.document) {
        if (auto* input = getElInput(el)) input->setFocused(false);
        if (auto* ta = getElTextarea(el)) ta->setFocused(false);
        doc.document->setActiveElement(nullptr);
        safeStopTextInput(window_.get());
    }
    if (doc.document) doc.document->markDirty();
    systemPanels_->markDirty();
    uiDirty_ = true;
}

bool Engine::Impl::systemHandleTextInput(const std::string& text) {
    SystemDocument* doc = nullptr;
    dom::Element* el = systemFocusedField(doc);
    if (!el) return systemPanels_->settingsVisible();   // the panels have the keys, not the page
    layout::KeyHandleResult r;
    if (auto* ta = getElTextarea(el)) r = ta->handleTextInput(el, text);
    else if (auto* input = getElInput(el)) r = input->handleTextInput(el, text);
    if (r.handled) systemApplyFieldResult(*doc, el, r);
    return true;
}

bool Engine::Impl::systemHandleKeyDown(int keycode, int scancode, int mod, bool repeat) {
    if (!systemPanels_->settingsVisible()) return false;
    bool prevented = false;
    for (auto& doc : systemPanels_->docs()) {
        if (doc.group != "nav" && doc.group != "settings") continue;
        if (!systemPanels_->visible(doc) || !doc.document) continue;
        // To the focused element (a field's own listeners), else the body.
        dom::Element* body = doc.document->activeElement();
        if (!body) body = doc.document->body();
        if (!body) continue;
        dom::KeyboardEvent evt("keydown");
        evt.setKey(webKeyOfEvent(keycode, scancode, mod));
        evt.setCode(scancodeToWebCode(scancode));
        evt.setCtrlKey((mod & platform::kmod::Ctrl) != 0);
        evt.setShiftKey((mod & platform::kmod::Shift) != 0);
        evt.setAltKey((mod & platform::kmod::Alt) != 0);
        evt.setMetaKey((mod & platform::kmod::Gui) != 0);
        evt.setRepeat(repeat);
        evt.setIsTrusted(true);
        GestureScope gesture(input_.panelGesture);
        dom::dispatchDomEvent(body, evt);
        if (evt.defaultPrevented()) prevented = true;
    }
    // Then the focused field edits (caret, delete, Enter), and Escape there
    // leaves the field rather than closing Preferences.
    if (!prevented) {
        SystemDocument* doc = nullptr;
        if (dom::Element* el = systemFocusedField(doc)) {
            layout::KeyHandleResult r;
            if (auto* input = getElInput(el)) r = input->handleKeyDown(el, keycode, mod);
            else if (auto* ta = getElTextarea(el)) r = ta->handleKeyDown(el, keycode, mod);
            if (r.handled) {
                systemApplyFieldResult(*doc, el, r);
                prevented = true;
            } else if (keycode == platform::kc::Escape) {
                layout::KeyHandleResult leave;
                leave.unfocus = true;
                systemApplyFieldResult(*doc, el, leave);
                prevented = true;
            }
        }
    }
    return prevented;
}

bool Engine::Impl::systemHandleWheel(float x, float y, float dx, float dy) {
    if (!systemPanels_->anyVisible()) return false;
    platform::shiftWheelToHorizontal(dx, dy, (engine_.currentModState() & platform::kmod::Shift) != 0);
    for (int i = static_cast<int>(systemPanels_->docs().size()) - 1; i >= 0; i--) {
        auto& doc = systemPanels_->docs()[i];
        if (!systemPanels_->visible(doc) || !doc.document) continue;
        dom::Element* target = systemHitTest(doc, x, y);
        if (!target) continue;

        // A horizontal delta goes to the nearest horizontal scroller that can
        // still take it, as in the app document.
        if (dx != 0.0f) {
            bool movedX = false;
            const float pxX = platform::wheelDeltaToPixels(dx, input_.config.scrollSpeed);
            if (wheelScrollChain(target, true, pxX, movedX)) {
                if (movedX) {
                    systemPanels_->markDirty();
                    if (doc.document) doc.document->markDirty();
                }
                if (dy == 0.0f) return true;
            }
        }

        auto* el = target;
        while (el) {
            std::string ov = getOverflowY(el->computedStyle());
            if (overflowScrollable(ov)) {
                float maxST = dom::maxScrollTopOf(el);
                if (maxST > 0) {
                    float scrollPx = -platform::wheelDeltaToPixels(
                        platform::verticalWheelDelta(dx, dy), input_.config.scrollSpeed);
                    float prev = el->scrollTopValue();
                    float next = std::clamp(prev + scrollPx, 0.0f, maxST);
                    if (next != prev) {
                        el->setScrollTopValue(next);
                        systemPanels_->markDirty();
                        if (doc.document) doc.document->markDirty();
                    }
                    return true;
                }
            }
            el = el->parentElement();
        }
        if (systemPanels_->settingsVisible()) return true;
    }
    return false;
}

bool Engine::Impl::systemHandleKeyUp(int keycode, int scancode, int mod, bool repeat) {
    if (!systemPanels_->settingsVisible()) return false;
    bool prevented = false;
    for (auto& doc : systemPanels_->docs()) {
        if (doc.group != "nav" && doc.group != "settings") continue;
        if (!systemPanels_->visible(doc) || !doc.document) continue;
        auto* body = doc.document->body();
        if (!body) continue;
        dom::KeyboardEvent evt("keyup");
        evt.setKey(webKeyOfEvent(keycode, scancode, mod));
        evt.setCode(scancodeToWebCode(scancode));
        evt.setCtrlKey((mod & platform::kmod::Ctrl) != 0);
        evt.setShiftKey((mod & platform::kmod::Shift) != 0);
        evt.setAltKey((mod & platform::kmod::Alt) != 0);
        evt.setMetaKey((mod & platform::kmod::Gui) != 0);
        evt.setRepeat(repeat);
        evt.setIsTrusted(true);
        GestureScope gesture(input_.panelGesture);
        dom::dispatchDomEvent(body, evt);
        if (evt.defaultPrevented()) prevented = true;
    }
    return prevented;
}


// ---------------------------------------------------------------------------
// Headless DOM inspection
// ---------------------------------------------------------------------------

dom::Element* Engine::overlayQuerySelector(const std::string& panelName,
                                           const std::string& selector) {
    for (auto& doc : impl_->systemPanels_->docs()) {
        if (doc.name != panelName) continue;
        if (!doc.loaded) impl_->systemPanels_->load(doc);   // inspecting a panel builds it
        return doc.document ? doc.document->querySelector(selector) : nullptr;
    }
    return nullptr;
}

std::vector<std::string> Engine::overlayPanelNames() const {
    std::vector<std::string> names;
    for (const auto& doc : impl_->systemPanels_->docs()) {
        names.push_back(doc.name);
    }
    return names;
}

} // namespace bro::engine
