#include "engine/engine.h"
#include "engine/game_input.h"
#include "engine/inspector.h"
#include "engine/input_common.h"
#include "engine/overflow.h"
#include "engine/overlay.h"
#include "engine/replaced_elements.h"
#include "engine/settings.h"
#include "engine/iframe.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "dom/text_node.h"
#include "layout/control_text.h"
#include "layout/top_layer_hit.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/el_select.h"
#include "layout/el_terminal.h"
#include "layout/el_remote_view.h"
#include "layout/layout_node_adapter.h"
#include "layout/selection_geometry.h"
#include "layout/skia_text_metrics.h"
#include "platform/keys.h"
#include "platform/window.h"
#include "util/time.h"

#include "scene/scene_graph.h"
#include "scene/nodes/html_node.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

namespace bro::engine {

double Engine::clickClockMs() const {
    return windowedPipeline() ? util::currentTimeMs() : clock_.virtualNow();
}

OverlayContext Engine::overlayContextNow() const {
    const Overlay* active = overlayMgr_->active();
    return active ? active->context() : OverlayContext::App;
}

void Engine::markOverlayLayerDirty(OverlayContext ctx) {
    if (ctx == OverlayContext::System) {
        systemPanels_->markDirty();
        uiDirty_ = true;
    } else {
        markAppBaseDirty();
    }
}

float Engine::overlayMouseY(float y) const {
    const Overlay* active = overlayMgr_->active();
    if (active && active->context() == OverlayContext::App) {
        return y - static_cast<float>(contentTop());
    }
    return y;
}

dom::Element* Engine::iframeHitTest(IframeDoc* dp, float lx, float ly) {
    if (!dp || !dp->document) return nullptr;
    auto* root = dp->document->layoutRoot();
    if (!root) return nullptr;
    if (auto top = layout::hitTestTopLayer(dp->document.get(), root, lx, ly); top.handled)
        return top.element;
    auto* node = htmlayout::layout::hitTest(root, lx, ly);
    auto* hit = layout::LayoutNodeAdapter::elementFor(node);
    if (!hit || hit == dp->document->documentElement()) return nullptr;
    return hit;
}

bool Engine::iframeHandleMouseDown(dom::Element* frameEl, float docX, float docY,
                                   int button, float movementX, float movementY, int mod) {
    if (!frameEl || !frameEl->iframeDoc()) return false;
    auto* dp = static_cast<IframeDoc*>(frameEl->iframeDoc());
    if (!dp->document) return false;
    dom::AbsoluteRect box = dom::absoluteContentBox(frameEl);
    float lx = docX - box.x, ly = docY - box.y;
    dom::Element* sub = iframeHitTest(dp, lx, ly);
    if (sub) {
        dom::MouseEvent evt("mousedown");
        populateMouseEvent(evt, lx, ly, button, pressedButtons_, movementX, movementY,
                           0.0f, mod, 0.0f);
        applyMouseOffset(evt, sub);
        ControlContext cctx{dp->document.get(), renderer_.get(), window_.get(),
                            &uiDirty_, overlayMgr_.get(), OverlayContext::App, dp->boxW, dp->boxH};
        dispatchDocMousePress(cctx, dp->mouseState, sub, evt, lx, ly);
    }
    return true;
}

bool Engine::iframeHandleMouseUp(dom::Element* frameEl, float docX, float docY,
                                 int button, float movementX, float movementY, int mod) {
    if (!frameEl || !frameEl->iframeDoc()) return false;
    auto* dp = static_cast<IframeDoc*>(frameEl->iframeDoc());
    if (!dp->document) return false;
    dom::AbsoluteRect box = dom::absoluteContentBox(frameEl);
    float lx = docX - box.x, ly = docY - box.y;
    dom::Element* sub = iframeHitTest(dp, lx, ly);
    if (sub) {
        dom::MouseEvent upEvt("mouseup");
        populateMouseEvent(upEvt, lx, ly, button, pressedButtons_, movementX, movementY,
                           0.0f, mod, 0.0f);
        applyMouseOffset(upEvt, sub);
        ControlContext cctx{dp->document.get(), renderer_.get(), window_.get(),
                            &uiDirty_, overlayMgr_.get(), OverlayContext::App, dp->boxW, dp->boxH};
        dispatchDocMouseRelease(cctx, dp->mouseState, sub, upEvt,
                                lx, ly, button, pressedButtons_, mod,
                                movementX, movementY, lx, ly,
                                clickClockMs(),
                                inputConfig_.doubleClickThresholdMs,
                                inputConfig_.doubleClickDistancePx);
    }
    return true;
}

void Engine::handleMouseDown(float x, float y, int button) {
    noteUserActivity();
    if (inputAssist_.swapButtons && (button == 1 || button == 3)) button = 4 - button;
    dismissTitleTooltip();
    dom::Document::noteInputModality(false);   // a click does not show :focus-visible
    if (lockedElement_.held() && !lockedElement_.get()) exitPointerLock();
    dom::Element* locked = lockedElement_.get();
    const float prevMouseX = lastMouseX_, prevMouseY = lastMouseY_;
    const float evtX = locked ? lockedMouseX_ : x;
    const float evtY = locked ? lockedMouseY_ : y;
    const float movX = locked ? 0.0f : (x - prevMouseX);
    const float movY = locked ? 0.0f : (y - prevMouseY);
    const float docX = evtX, docY = evtY - static_cast<float>(contentTop()) + scrollY_;
    uiDirty_ = true;

    lastMouseX_ = evtX;
    lastMouseY_ = evtY;

    // A press on a <remoteview> goes to its screen too, and captures it.
    if (!locked) remotePointer(x, y, 0.0f, 0.0f, button, true);

    button = sdlToDomButton(button);

    syncDatalist();  // a field's suggestions go with its focus
    if (const OverlayContext oc = overlayContextNow(); overlayMgr_->handleMouseDown(x, overlayMouseY(y), button)) {
        pressedButtons_ |= domButtonMask(button);
        markOverlayLayerDirty(oc);
        return;
    }

    if (systemHandleMouseDown(x, y, button)) {
        pressedButtons_ |= domButtonMask(button);
        return;
    }

    if (inspector_->pickerMode() && inspector_->visible() && button == 0) {
        dom::Element* hit = inspector_->pickerHover() ? inspector_->pickerHover() : hitTest(docX, docY);
        if (hit) inspector_->pick(hit);
        inspector_->setPickerMode(false);
        systemPanels_->notify("inspector", "__onInspectorChanged");
        pressedButtons_ |= domButtonMask(button);
        return;
    }

    if (gizmoHandleMouseDown(docX, docY, button)) {
        pressedButtons_ |= domButtonMask(button);
        return;
    }

    pressedButtons_ |= domButtonMask(button);
    gameInput_->dispatchMouseButtonAction(button, true);

    if (!locked) {
        float ct = static_cast<float>(contentTop());
        float vh = static_cast<float>(contentHeight());
        auto& vs = viewportScrollbar_.style();
        auto m = viewportScrollbar_.layout(
            static_cast<float>(viewportWidth_) - vs.width - vs.margin,
            ct, vh, userScrollHeight(), vh, scrollY_);
        if (viewportScrollbar_.hitTest(x, y, m)) {
            if (viewportScrollbar_.thumbHitTest(x, y, m)) {
                viewportScrollbar_.beginDrag(y, m);
                draggingViewportScrollbar_ = true;
            } else {
                setViewportScrollY(viewportScrollbar_.scrollToPosition(y,
                    documentHeight_, vh, m));
            }
            uiDirty_ = true;
            return;
        }
    }

    if (!locked && document_ && document_->documentElement()) {
        float cy = y - static_cast<float>(contentTop());
        ScrollbarMetrics em;
        dom::Element* hitElem = findElementScrollbarHit(
            document_->documentElement(), x, cy,
            0.0f, -scrollY_, elementScrollbar_, em);
        if (hitElem) {
            const float along = em.horizontal ? x : cy;
            if (elementScrollbar_.thumbHitTest(x, cy, em)) {
                elementScrollbar_.beginDrag(along, em);
                scrollbarDragTarget_.assign(document_.get(), hitElem);
            } else if (pageElementScrollbar(hitElem, elementScrollbar_, em, along)) {
                dispatchScrollEvent(hitElem);
            }
            markAppBaseDirty();
            return;
        }
    }

    if (document_) {
        commitActiveComposition();

        dom::MouseEvent evt("mousedown");
        int mod = currentModState();
        populateMouseEvent(evt, evtX, evtY, button, pressedButtons_,
                           movX, movY, scrollY_, mod,
                           static_cast<float>(contentTop()));

        // A locked pointer has no place on the page: its buttons go to the
        // element that holds the lock, as its motion does.
        dom::Element* target = locked ? locked : hitTest(docX, docY);
        if (target && target->iframeDoc() &&
            iframeHandleMouseDown(target, docX, docY, button,
                                  movX, movY, mod)) {
            markAppBaseDirty();
            return;
        }
        if (target) applyMouseOffset(evt, target);

        scene::HtmlNode* hnHit = nullptr;
        dom::Element* hnEl = nullptr;
        float hnPxX = 0.0f, hnPxY = 0.0f;
        if (target && pickHtmlNodeUnderMouse(target, docX, docY,
                                              hnHit, hnEl, hnPxX, hnPxY)) {
            htmlNodeMouseDownNode_ = hnHit;
            htmlNodeMouseDownElement_.assign(hnHit->document(), hnEl);
            dispatchHtmlNodeMouseEvent("mousedown", hnEl, hnPxX, hnPxY,
                                        button, pressedButtons_, mod,
                                        movX, movY,
                                        /*bubbles=*/true);
            return;
        }
        htmlNodeMouseDownNode_ = nullptr;
        htmlNodeMouseDownElement_.reset();

        if (button == 0) dragDrop_.arm(target, evtX, evtY);

        ControlContext cctx{document_.get(), renderer_.get(), window_.get(),
                            &uiDirty_, overlayMgr_.get(), OverlayContext::App,
                            contentWidth(), contentHeight()};

        const float focusX = evtX, focusY = evtY - static_cast<float>(contentTop());
        PressIntent intent;
        intent.ordinal = pressOrdinal(appMouseState_, target, focusX, focusY,
                                      clickClockMs(),
                                      inputConfig_.doubleClickThresholdMs,
                                      inputConfig_.doubleClickDistancePx);
        intent.extend = (mod & platform::kmod::Shift) != 0;

        controlDragElement_.reset();
        if (button == 0 && isCaretControl(target)) {
            controlDragElement_.assign(document_.get(), target);
            controlDragIsPanel_ = false;
        }

        dom::ElementHandle pressed(document_.get(), target);
        dispatchPointerAlias("pointerdown", target, evt);
        dispatchDocMousePress(cctx, appMouseState_, target, evt,
                              focusX, focusY, intent);
        // A cancelled press put no caret in a control, so it drags no selection there either.
        if (evt.defaultPrevented()) controlDragElement_.reset();
        // A <terminal> acts on the press the page left alone.
        if (pressed.get() && !evt.defaultPrevented())
            terminalMouseDown(pressed.get(), docX, docY, button, mod, intent.ordinal);
        updateTextInputArea();
        markAppBaseDirty();

        target = appMouseState_.mouseDownTarget.get();
        if (target && document_ && !document_->isNodeLive(target)) {
            target = nullptr;
        }

        // The press's default action on the selection. None at all when the
        // page cancelled the mousedown — that is how a canvas or a custom
        // widget says "this drag is mine" — and none inside a form control,
        // which keeps its own caret: a press on the <b> inside a toolbar
        // <button> leaves the document's selection where it was, exactly as
        // a press on the button itself does.
        if (button == 0 && document_ && textMetrics_ && !evt.defaultPrevented()) {
            bool isEditableControl = false;
            for (dom::Element* e = target; e; e = e->parentElement()) {
                const std::string& tag = e->tagName();
                if (tag == "INPUT" || tag == "TEXTAREA" || tag == "SELECT" ||
                    tag == "BUTTON" || tag == "OPTION") {
                    isEditableControl = true;
                    break;
                }
            }
            // A replaced element (canvas, image, video) holds no text a press
            // could put a caret in. Outside an editing host the press clears
            // the selection and starts none — a double-click on a game canvas
            // does not word-select the HUD text beside it.
            bool replaced = false;
            if (target && !inEditableHost(target)) {
                const std::string& tag = target->tagName();
                replaced = tag == "CANVAS" || tag == "IMG" || tag == "VIDEO" || tag == "TERMINAL";
            }
            bool suppressed = target && isSelectionSuppressed(target);
            if (replaced && !isEditableControl && !suppressed) {
                document_->selection()->removeAllRanges();
                selectionDragging_ = false;
                selectionAnchorNode_.reset();
                markAppBaseDirty();
            } else if (!isEditableControl && !suppressed) {
                // The caret goes into the text of the element pressed, not
                // the nearest text anywhere: a press on an empty block used to
                // land the caret in whatever paragraph was closest (possibly
                // a contenteditable one). Editing hosts scope to the host.
                auto* editHost = editableHostOf(target);
                dom::Element* scope = editHost ? editHost : target;
                auto hit = layout::hitTestText(document_.get(), docX, docY,
                                               *textMetrics_, scope);
                auto* sel = document_->selection();
                if (hit.textNode && document_->ownsNode(hit.textNode)) {
                    int detail = intent.ordinal;
                    if (detail >= 3) {
                        sel->setRange(hit.textNode, 0,
                                      hit.textNode,
                                      static_cast<int>(hit.textNode->length()),
                                      dom::Selection::Forward);
                        selectionDragging_ = false;
                    } else if (detail == 2) {
                        const std::string& s = hit.textNode->data();
                        int off = std::max(0, std::min(hit.srcOffset,
                            static_cast<int>(s.size())));
                        auto isWordChar = [](unsigned char c) {
                            return std::isalnum(c) || c == '_';
                        };
                        int lo = off;
                        while (lo > 0 && isWordChar(
                            static_cast<unsigned char>(s[lo - 1]))) lo--;
                        int hi = off;
                        while (hi < static_cast<int>(s.size()) &&
                               isWordChar(static_cast<unsigned char>(s[hi]))) hi++;
                        sel->setRange(hit.textNode, lo, hit.textNode, hi,
                                      dom::Selection::Forward);
                        selectionDragging_ = false;
                    } else {
                        sel->collapse(hit.textNode, hit.srcOffset);
                        selectionAnchorNode_.assign(document_.get(), hit.textNode);
                        selectionAnchorOffset_ = hit.srcOffset;
                        selectionDragging_ = true;
                        selectionPressX_ = docX;
                        selectionPressY_ = docY;
                        selectionPastThreshold_ = false;
                    }
                    markAppBaseDirty();
                } else if (target && document_->ownsNode(target) &&
                           inEditableHost(target)) {
                    const int idx = static_cast<int>(target->childNodes().size());
                    sel->collapse(target, idx);
                    selectionDragging_ = false;
                    selectionAnchorNode_.reset();
                    markAppBaseDirty();
                } else if (target && document_->ownsNode(target)) {
                    // A block with no text of its own: the caret goes into
                    // it (Chromium's answer), not into text elsewhere.
                    sel->collapse(target, 0);
                    selectionDragging_ = false;
                    selectionAnchorNode_.reset();
                    markAppBaseDirty();
                } else {
                    sel->removeAllRanges();
                    selectionDragging_ = false;
                    selectionAnchorNode_.reset();
                    markAppBaseDirty();
                }
            }
        }
    }
}

void Engine::handleMouseUp(float x, float y, int button) {
    noteUserActivity();
    if (inputAssist_.swapButtons && (button == 1 || button == 3)) button = 4 - button;
    // A click (down, up and its click event) used sticky keys' modifiers:
    // the one-shot ones let go once it is done.
    struct ClickDone {
        KeyboardAssist* k;
        ~ClickDone() { if (k) k->consumeLatch(); }
    } clickDone{keyAssist_.get()};
    if (lockedElement_.held() && !lockedElement_.get()) exitPointerLock();
    dom::Element* lockedUp = lockedElement_.get();
    const float prevMouseX = lastMouseX_, prevMouseY = lastMouseY_;
    const float evtX = lockedUp ? lockedMouseX_ : x;
    const float evtY = lockedUp ? lockedMouseY_ : y;
    const float movX = lockedUp ? 0.0f : (x - prevMouseX);
    const float movY = lockedUp ? 0.0f : (y - prevMouseY);
    const float docX = evtX, docY = evtY - static_cast<float>(contentTop()) + scrollY_;
    uiDirty_ = true;

    lastMouseX_ = evtX;
    lastMouseY_ = evtY;

    if (!lockedUp) remotePointer(x, y, 0.0f, 0.0f, button, false);

    button = sdlToDomButton(button);
    pressedButtons_ &= ~domButtonMask(button);
    gameInput_->dispatchMouseButtonAction(button, false);

    if (const OverlayContext oc = overlayContextNow(); overlayMgr_->handleMouseUp(x, overlayMouseY(y), button)) {
        markOverlayLayerDirty(oc);
        return;
    }

    if (viewportScrollbar_.isDragging()) {
        viewportScrollbar_.endDrag();
        draggingViewportScrollbar_ = false;
        uiDirty_ = true;
    }
    if (elementScrollbar_.isDragging()) {
        elementScrollbar_.endDrag();
        scrollbarDragTarget_.reset();
        if (scrollbarDragSystemDoc_) {
            systemPanels_->markDirty();
            scrollbarDragSystemDoc_ = nullptr;
        }
        uiDirty_ = true;
        return;
    }

    if (systemHandleMouseUp(x, y, button)) {
        return;
    }

    if (gizmoHandleMouseUp(docX, docY, button)) {
        return;
    }

    if (document_) {
        auto* activeEl = document_->activeElement();
        auto* input = getElInput(activeEl);
        if (input && input->isDragging()) {
            input->setDragging(false);
            dom::Event changeEvt("change");
            dispatchEvent(activeEl, changeEvt);
            uiDirty_ = true;
        }
    }

    if (button == 0) {
        selectionDragging_ = false;
        controlDragElement_.reset();
    }
    terminalMouseUp(docX, docY, button);

    if (document_) {
        dom::Element* target = lockedUp ? lockedUp : hitTest(docX, docY);
        int mod = currentModState();
        float ct = static_cast<float>(contentTop());
        float clientY = evtY - ct;
        float pageY = clientY + scrollY_;

        if (target && target->iframeDoc() &&
            iframeHandleMouseUp(target, docX, docY, button, movX, movY, mod)) {
            markAppBaseDirty();
            return;
        }

        scene::HtmlNode* hnHit = nullptr;
        dom::Element* hnEl = nullptr;
        float hnPxX = 0.0f, hnPxY = 0.0f;
        bool hnReleaseHit = (target && pickHtmlNodeUnderMouse(target, docX, docY,
                                                                hnHit, hnEl, hnPxX, hnPxY));
        if (htmlNodeMouseDownNode_) {
            dom::Element* downEl = htmlNodeMouseDownElement_.get();
            if (hnReleaseHit && hnHit == htmlNodeMouseDownNode_) {
                dispatchHtmlNodeMouseEvent("mouseup", hnEl, hnPxX, hnPxY,
                                            button, pressedButtons_, mod,
                                            movX, movY, /*bubbles=*/true);
                if (button == 0 && hnEl == downEl) {
                    dispatchHtmlNodeMouseEvent("click", hnEl, hnPxX, hnPxY,
                                                button, pressedButtons_, mod,
                                                movX, movY, /*bubbles=*/true);
                }
            } else {
                dispatchHtmlNodeMouseEvent("mouseup", downEl,
                                            hnPxX, hnPxY,
                                            button, pressedButtons_, mod,
                                            movX, movY, /*bubbles=*/true);
            }
            htmlNodeMouseDownNode_ = nullptr;
            htmlNodeMouseDownElement_.reset();
            return;
        }

        dom::MouseEvent upEvt("mouseup");
        populateMouseEvent(upEvt, evtX, evtY, button, pressedButtons_,
                           movX, movY, scrollY_, mod, ct);
        if (target) applyMouseOffset(upEvt, target);

        ControlContext cctx{document_.get(), renderer_.get(), window_.get(),
                            &uiDirty_, overlayMgr_.get(), OverlayContext::App,
                            contentWidth(), contentHeight()};

        if (dragDrop_.finish(target, evtX, evtY)) {
            markAppBaseDirty();
            return;
        }

        dispatchPointerAlias("pointerup", target, upEvt);
        dispatchDocMouseRelease(cctx, appMouseState_, target, upEvt,
                                evtX, clientY, button, pressedButtons_, mod,
                                movX, movY, evtX, pageY,
                                clickClockMs(),
                                inputConfig_.doubleClickThresholdMs,
                                inputConfig_.doubleClickDistancePx,
                                [this, docX, docY]() {
                                    flushLayoutForRead(document_.get());
                                    if (dom::Element* held = lockedElement_.get()) return held;
                                    return hitTest(docX, docY);
                                });
    }
}

void Engine::updateCursorFromHover(dom::Element* target) {
    std::string css;
    if (auto* term = target ? target->terminalControl() : nullptr) {
        // I-beam over text, pointer over a link, the program's own shape
        // (OSC 22), the arrow while the program has the mouse.
        css = term->pointerCursor(currentModState());
    } else if (auto* rv = target ? target->remoteViewControl() : nullptr; rv && !rv->cursorCss().empty()) {
        // The remote screen's own pointer shape.
        css = rv->cursorCss();
    } else if (target) {
        const auto& cs = target->computedStyle();
        auto it = cs.find("cursor");
        if (it != cs.end()) css = it->second;
    }
    platform::CursorShape shape = cursorShapeFromCss(css);
    const char* shapeName = cursorShapeName(shape);
    // Under DRM the composite keys the cursor's shape; nothing to re-record.
    if (resolvedCursor_ != shapeName) resolvedCursor_ = shapeName;
    if (displayMode_ == DisplayMode::Windowed && window_ && !lockedElement_.get()) {
        window_->cursor().setShape(shape);
    }
}

bool Engine::requestPointerLock(dom::Element* target) {
    if (!target || !document_ || !document_->isNodeLive(target)) return false;
    if (lockedElement_.get() == target) return true;

    lockedElement_.assign(document_.get(), target);
    lockedMouseX_ = lastMouseX_;
    lockedMouseY_ = lastMouseY_;

    if (window_) {
        window_->cursor().setRelativeMode(true);
    }

    if (document_ && document_->documentElement()) {
        dom::Event evt("pointerlockchange", true, false);
        evt.setIsTrusted(true);
        dispatchEvent(document_->documentElement(), evt);
    }
    return true;
}

void Engine::setPageVisibility(bool visible) {
    // Edge-triggered, as the web's is: focus-lost and minimized both call
    // this with false, and a page must not see two visibilitychange events
    // for one transition.
    if (pageVisible_ == visible) return;
    pageVisible_ = visible;
    if (document_ && document_->documentElement()) {
        dom::Event evt("visibilitychange", true, false);
        evt.setIsTrusted(true);
        dispatchEvent(document_->documentElement(), evt);
    }
}

void Engine::setFullscreenState(bool fullscreen) {
    if (document_ && document_->documentElement()) {
        dom::Event evt("fullscreenchange", true, false);
        evt.setIsTrusted(true);
        dispatchEvent(document_->documentElement(), evt);
    }
}

void Engine::exitPointerLock() {
    if (!lockedElement_.held()) return;
    lockedElement_.reset();
    lastMouseX_ = lockedMouseX_;
    lastMouseY_ = lockedMouseY_;

    if (window_) {
        window_->cursor().warp(lockedMouseX_, lockedMouseY_);
        window_->cursor().setRelativeMode(false);
    }

    if (document_ && document_->documentElement()) {
        dom::Event evt("pointerlockchange", true, false);
        evt.setIsTrusted(true);
        dispatchEvent(document_->documentElement(), evt);
    }
}

void Engine::dispatchTapAsMouse(float x, float y) {
    if (!document_) return;

    const float clientY = y - static_cast<float>(contentTop());
    dom::Element* target = hitTest(x, clientY + scrollY_);
    const int mod = currentModState();
    const double nowMs = clickClockMs();

    ControlContext cctx{document_.get(),
                        renderer_.get(), window_.get(), &uiDirty_,
                        overlayMgr_.get(), OverlayContext::App,
                        contentWidth(), contentHeight()};

    auto populate = [&](dom::MouseEvent& evt, int buttons) {
        evt.setIsTrusted(true);
        evt.setClientX(static_cast<double>(x));
        evt.setClientY(static_cast<double>(clientY));
        evt.setScreenX(static_cast<double>(x));
        evt.setScreenY(static_cast<double>(y));
        evt.setPageX(static_cast<double>(x));
        evt.setPageY(static_cast<double>(clientY + scrollY_));
        evt.setButton(0);
        evt.setButtons(buttons);
        evt.setCtrlKey((mod & platform::kmod::Ctrl) != 0);
        evt.setShiftKey((mod & platform::kmod::Shift) != 0);
        evt.setAltKey((mod & platform::kmod::Alt) != 0);
        evt.setMetaKey((mod & platform::kmod::Gui) != 0);
        if (target) applyMouseOffset(evt, target);
    };

    // mousedown with full focus-transition semantics: a tap focuses inputs
    // exactly like a click. pressOrdinal keeps the rolling double-click
    // streak, so a quick double-tap produces dblclick like a double-click.
    dom::MouseEvent downEvt("mousedown");
    populate(downEvt, /*buttons=*/1);
    PressIntent intent;
    intent.ordinal = pressOrdinal(appMouseState_, target, x, clientY, nowMs,
                                  inputConfig_.doubleClickThresholdMs,
                                  inputConfig_.doubleClickDistancePx);
    dispatchDocMousePress(cctx, appMouseState_, target, downEvt, x, clientY, intent);

    // mouseup + click / dblclick via the shared release helper.
    dom::MouseEvent upEvt("mouseup");
    populate(upEvt, /*buttons=*/0);
    dispatchDocMouseRelease(cctx, appMouseState_, target, upEvt,
                            x, clientY, /*button=*/0, /*buttons=*/0, mod,
                            /*movementX=*/0.0f, /*movementY=*/0.0f,
                            x, clientY + scrollY_,
                            nowMs,
                            inputConfig_.doubleClickThresholdMs,
                            inputConfig_.doubleClickDistancePx);
    // Focus/caret chrome lives in the cached base layer.
    markAppBaseDirty();
}

} // namespace bro::engine
