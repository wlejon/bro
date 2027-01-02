#include "layout/svg_hit.h"
#include "engine/app_permissions.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/host_runtime_bridge.h"
#include "engine/game_input.h"
#include "engine/inspector.h"
#include "engine/caret_moves.h"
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
#include "layout/shaped_text_metrics.h"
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

double Engine::Impl::clickClockMs() const {
    return windowedPipeline() ? util::currentTimeMs() : clock_.virtualNow();
}

OverlayContext Engine::Impl::overlayContextNow() const {
    const Overlay* active = overlayMgr_->active();
    return active ? active->context() : OverlayContext::App;
}

void Engine::Impl::markOverlayLayerDirty(OverlayContext ctx) {
    if (ctx == OverlayContext::System) {
        systemPanels_->markDirty();
        uiDirty_ = true;
    } else {
        markAppBaseDirty();
    }
}

float Engine::Impl::overlayMouseY(float y) const {
    const Overlay* active = overlayMgr_->active();
    if (active && active->context() == OverlayContext::App) {
        return y - static_cast<float>(engine_.contentTop());
    }
    return y;
}

dom::Element* Engine::Impl::iframeHitTest(IframeDoc* dp, float lx, float ly) {
    if (!dp || !dp->document) return nullptr;
    auto* root = dp->document->layoutRoot();
    if (!root) return nullptr;
    if (auto top = layout::hitTestTopLayer(dp->document.get(), root, lx, ly, 0.0f, renderer_.get()); top.handled)
        return top.element;
    auto* node = htmlayout::layout::hitTest(root, lx, ly);
    auto* hit = layout::hitElement(node, lx, ly, 0.0f, renderer_.get());
    if (!hit || hit == dp->document->documentElement()) return nullptr;
    return hit;
}

bool Engine::Impl::iframeHandleMouseDown(dom::Element* frameEl, float docX, float docY,
                                   int button, float movementX, float movementY, int mod) {
    if (!frameEl || !frameEl->iframeDoc()) return false;
    auto* dp = static_cast<IframeDoc*>(frameEl->iframeDoc());
    if (!dp->document) return false;
    dom::AbsoluteRect box = dom::absoluteContentBox(frameEl);
    float lx = docX - box.x, ly = docY - box.y;
    dom::Element* sub = iframeHitTest(dp, lx, ly);
    if (sub && iframeHandleMouseDown(sub, lx, ly, button, movementX, movementY, mod)) return true;   // a frame in it
    if (sub) {
        dom::MouseEvent evt("mousedown");
        populateMouseEvent(evt, lx, ly, button, input_.pressedButtons, movementX, movementY,
                           0.0f, mod, 0.0f);
        applyMouseOffset(evt, sub);
        ControlContext cctx{dp->document.get(), renderer_.get(), window_.get(),
                            &uiDirty_, overlayMgr_.get(), OverlayContext::App, dp->boxW, dp->boxH};
        PressIntent intent;
        intent.ordinal = pressOrdinal(dp->mouseState, sub, lx, ly, clickClockMs(), input_.config.doubleClickThresholdMs,
                                      input_.config.doubleClickDistancePx);
        dispatchDocMousePress(cctx, dp->mouseState, sub, evt, lx, ly, intent);
    }
    return true;
}

bool Engine::Impl::iframeHandleMouseUp(dom::Element* frameEl, float docX, float docY,
                                 int button, float movementX, float movementY, int mod) {
    if (!frameEl || !frameEl->iframeDoc()) return false;
    auto* dp = static_cast<IframeDoc*>(frameEl->iframeDoc());
    if (!dp->document) return false;
    dom::AbsoluteRect box = dom::absoluteContentBox(frameEl);
    float lx = docX - box.x, ly = docY - box.y;
    dom::Element* sub = iframeHitTest(dp, lx, ly);
    if (sub && iframeHandleMouseUp(sub, lx, ly, button, movementX, movementY, mod)) return true;
    if (sub) {
        dom::MouseEvent upEvt("mouseup");
        populateMouseEvent(upEvt, lx, ly, button, input_.pressedButtons, movementX, movementY,
                           0.0f, mod, 0.0f);
        applyMouseOffset(upEvt, sub);
        ControlContext cctx{dp->document.get(), renderer_.get(), window_.get(),
                            &uiDirty_, overlayMgr_.get(), OverlayContext::App, dp->boxW, dp->boxH};
        dispatchDocMouseRelease(cctx, dp->mouseState, sub, upEvt,
                                lx, ly, button, input_.pressedButtons, mod,
                                movementX, movementY, lx, ly,
                                clickClockMs(),
                                input_.config.doubleClickThresholdMs,
                                input_.config.doubleClickDistancePx);
    }
    return true;
}

void Engine::handleMouseDown(float x, float y, int button) {
    noteUserActivity();
    notePersonActed();
    if (impl_->input_.inputAssist.swapButtons && (button == 1 || button == 3)) button = 4 - button;
    impl_->pressTitleTooltip();
    dom::Document::noteInputModality(false);   // a click does not show :focus-visible
    if (impl_->input_.lockedElement.held() && !impl_->input_.lockedElement.get()) exitPointerLock();
    dom::Element* locked = impl_->input_.lockedElement.get();
    const float prevMouseX = impl_->input_.lastMouseX, prevMouseY = impl_->input_.lastMouseY;
    const float evtX = locked ? impl_->input_.lockedMouseX : x;
    const float evtY = locked ? impl_->input_.lockedMouseY : y;
    const float movX = locked ? 0.0f : (x - prevMouseX);
    const float movY = locked ? 0.0f : (y - prevMouseY);
    const float docX = evtX, docY = evtY - static_cast<float>(contentTop()) + impl_->scrollY_;
    impl_->uiDirty_ = true;

    impl_->input_.lastMouseX = evtX;
    impl_->input_.lastMouseY = evtY;

    // A press on a <remoteview> goes to its screen too, and captures it.
    if (!locked) impl_->remotePointer(x, y, 0.0f, 0.0f, button, true);

    button = platformToDomButton(button);

    impl_->syncDatalist();  // a field's suggestions go with its focus
    if (const OverlayContext oc = impl_->overlayContextNow(); impl_->overlayMgr_->handleMouseDown(x, impl_->overlayMouseY(y), button)) {
        impl_->input_.pressedButtons |= domButtonMask(button);
        impl_->markOverlayLayerDirty(oc);
        return;
    }

    if (impl_->systemHandleMouseDown(x, y, button)) {
        impl_->input_.pressedButtons |= domButtonMask(button);
        return;
    }

    if (impl_->inspector_->pickerMode() && impl_->inspector_->visible() && button == 0) {
        dom::Element* hit = impl_->inspector_->pickerHover() ? impl_->inspector_->pickerHover() : hitTest(docX, docY);
        if (hit) impl_->inspector_->pick(hit);
        impl_->inspector_->setPickerMode(false);
        impl_->systemPanels_->notify("inspector", "__onInspectorChanged");
        impl_->input_.pressedButtons |= domButtonMask(button);
        return;
    }

    if (impl_->gizmoHandleMouseDown(docX, docY, button)) {
        impl_->input_.pressedButtons |= domButtonMask(button);
        return;
    }

    impl_->input_.pressedButtons |= domButtonMask(button);
    impl_->gameInput_->dispatchMouseButtonAction(button, true);

    if (!locked) {
        float ct = static_cast<float>(contentTop());
        float vh = static_cast<float>(contentHeight());
        auto& vs = impl_->viewportScrollbar_.style();
        auto m = impl_->viewportScrollbar_.layout(
            static_cast<float>(impl_->viewportWidth_) - vs.width - vs.margin,
            ct, vh, impl_->userScrollHeight(), vh, impl_->scrollY_);
        if (impl_->viewportScrollbar_.hitTest(x, y, m)) {
            if (impl_->viewportScrollbar_.thumbHitTest(x, y, m)) {
                impl_->viewportScrollbar_.beginDrag(y, m);
                impl_->input_.draggingViewportScrollbar = true;
            } else {
                impl_->setViewportScrollY(impl_->viewportScrollbar_.scrollToPosition(y,
                    impl_->documentHeight_, vh, m));
            }
            impl_->uiDirty_ = true;
            return;
        }
    }

    if (!locked && impl_->document_ && impl_->document_->documentElement()) {
        float cy = y - static_cast<float>(contentTop());
        ScrollbarMetrics em;
        dom::Element* hitElem = findElementScrollbarHit(
            impl_->document_->documentElement(), x, cy,
            0.0f, -impl_->scrollY_, impl_->elementScrollbar_, em);
        if (hitElem) {
            const float along = em.horizontal ? x : cy;
            if (impl_->elementScrollbar_.thumbHitTest(x, cy, em)) {
                impl_->elementScrollbar_.beginDrag(along, em);
                impl_->input_.scrollbarDragTarget.assign(impl_->document_.get(), hitElem);
            } else if (pageElementScrollbar(hitElem, impl_->elementScrollbar_, em, along)) {
                impl_->noteUserScroll(hitElem);
                impl_->dispatchScrollEvent(hitElem);
            }
            impl_->markAppBaseDirty();
            return;
        }
    }

    if (impl_->document_) {
        impl_->commitActiveComposition();

        dom::MouseEvent evt("mousedown");
        int mod = currentModState();
        populateMouseEvent(evt, evtX, evtY, button, impl_->input_.pressedButtons,
                           movX, movY, impl_->scrollY_, mod,
                           static_cast<float>(contentTop()));

        // A locked pointer has no place on the page: its buttons go to the
        // element that holds the lock, as its motion does.
        dom::Element* target = locked ? locked : hitTest(docX, docY);
        const dom::ElementHandle targetHandle(target ? target->document() : nullptr, target);
        hostRuntimeBridge().dismissPopovers(impl_->document_.get(), target);
        target = targetHandle.get();
        if (target && target->iframeDoc() &&
            impl_->iframeHandleMouseDown(target, docX, docY, button,
                                  movX, movY, mod)) {
            impl_->markAppBaseDirty();
            return;
        }
        if (target) applyMouseOffset(evt, target);

        scene::HtmlNode* hnHit = nullptr;
        dom::Element* hnEl = nullptr;
        float hnPxX = 0.0f, hnPxY = 0.0f;
        if (target && impl_->pickHtmlNodeUnderMouse(target, docX, docY,
                                              hnHit, hnEl, hnPxX, hnPxY)) {
            impl_->input_.htmlNodeMouseDownNode = hnHit;
            impl_->input_.htmlNodeMouseDownElement.assign(hnHit->document(), hnEl);
            impl_->dispatchHtmlNodeMouseEvent("mousedown", hnEl, hnPxX, hnPxY,
                                        button, impl_->input_.pressedButtons, mod,
                                        movX, movY,
                                        /*bubbles=*/true);
            return;
        }
        impl_->input_.htmlNodeMouseDownNode = nullptr;
        impl_->input_.htmlNodeMouseDownElement.reset();

        if (button == 0) impl_->input_.dragDrop.arm(target, evtX, evtY);

        ControlContext cctx{impl_->document_.get(), impl_->renderer_.get(), impl_->window_.get(),
                            &impl_->uiDirty_, impl_->overlayMgr_.get(), OverlayContext::App,
                            contentWidth(), contentHeight()};

        const float focusX = evtX, focusY = evtY - static_cast<float>(contentTop());
        PressIntent intent;
        intent.ordinal = pressOrdinal(impl_->input_.appMouseState, target, focusX, focusY,
                                      impl_->clickClockMs(),
                                      impl_->input_.config.doubleClickThresholdMs,
                                      impl_->input_.config.doubleClickDistancePx);
        intent.extend = (mod & platform::kmod::Shift) != 0;

        impl_->input_.controlDragElement.reset();
        if (button == 0 && isCaretControl(target)) {
            impl_->input_.controlDragElement.assign(impl_->document_.get(), target);
            impl_->input_.controlDragIsPanel = false;
        }

        dom::ElementHandle pressed(impl_->document_.get(), target);
        impl_->dispatchPointerAlias("pointerdown", target, evt);
        dispatchDocMousePress(cctx, impl_->input_.appMouseState, target, evt,
                              focusX, focusY, intent);
        // A cancelled press put no caret in a control, so it drags no selection there either.
        if (evt.defaultPrevented()) impl_->input_.controlDragElement.reset();
        // A <terminal> acts on the press the page left alone.
        if (pressed.get() && !evt.defaultPrevented())
            impl_->terminalMouseDown(pressed.get(), docX, docY, button, mod, intent.ordinal);
        impl_->updateTextInputArea();
        impl_->markAppBaseDirty();

        target = impl_->input_.appMouseState.mouseDownTarget.get();
        if (target && impl_->document_ && !impl_->document_->isNodeLive(target)) {
            target = nullptr;
        }

        // The press's default action on the selection. None at all when the
        // page cancelled the mousedown — that is how a canvas or a custom
        // widget says "this drag is mine" — and none inside a form control,
        // which keeps its own caret: a press on the <b> inside a toolbar
        // <button> leaves the document's selection where it was, exactly as
        // a press on the button itself does.
        if (button == 0 && impl_->document_ && impl_->textMetrics_ && !evt.defaultPrevented()) {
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
            // A press on something draggable begins its drag, not a selection.
            bool suppressed = target && (isSelectionSuppressed(target) || impl_->input_.dragDrop.armed());
            if (replaced && !isEditableControl && !suppressed) {
                impl_->document_->selection()->removeAllRanges();
                impl_->input_.selectionDragging = false;
                impl_->input_.selectionAnchorNode.reset();
                impl_->markAppBaseDirty();
            } else if (!isEditableControl && !suppressed && intent.ordinal == 1 && !intent.extend &&
                       impl_->armSelectionDrag(target, docX, docY, evtX, evtY)) {
                impl_->input_.selectionDragging = false;
                impl_->input_.selectionAnchorNode.reset();
            } else if (!isEditableControl && !suppressed) {
                // The caret goes into the text of the element pressed, not
                // the nearest text anywhere: a press on an empty block used to
                // land the caret in whatever paragraph was closest (possibly
                // a contenteditable one). Editing hosts scope to the host.
                auto* editHost = editableHostOf(target);
                dom::Element* scope = editHost ? editHost : target;
                auto hit = layout::hitTestText(impl_->document_.get(), docX, docY,
                                               *impl_->textMetrics_, scope);
                auto* sel = impl_->document_->selection();
                // A line with nothing on it takes the caret too.
                if (editHost) {
                    const edit::Place at = edit::placeAt(impl_->document_.get(), *impl_->textMetrics_, editHost, docX, docY);
                    if (at.node && at.node != hit.textNode) {
                        if (dom::TextNode* t = edit::asText(at.node)) {
                            hit = {t, at.offset};
                        } else {
                            sel->collapse(at.node, at.offset);
                            impl_->input_.selectionDragging = false;
                            impl_->input_.selectionAnchorNode.reset();
                            impl_->markAppBaseDirty();
                            return;
                        }
                    }
                }
                if (hit.textNode && impl_->document_->ownsNode(hit.textNode)) {
                    int detail = intent.ordinal;
                    if (detail >= 2) {
                        const edit::Place at{hit.textNode, std::clamp(hit.srcOffset, 0, static_cast<int>(hit.textNode->length()))};
                        dom::Element* root = editHost ? editHost : impl_->document_->body();
                        const edit::Stretch s = detail == 2 ? edit::wordAround(root, at) : edit::lineAround(root, at);
                        sel->setRange(s.from.node, s.from.offset, s.to.node, s.to.offset, dom::Selection::Forward);
                        impl_->input_.selectionDragging = false;
                    } else {
                        sel->collapse(hit.textNode, hit.srcOffset);
                        impl_->input_.selectionAnchorNode.assign(impl_->document_.get(), hit.textNode);
                        impl_->input_.selectionAnchorOffset = hit.srcOffset;
                        impl_->input_.selectionDragging = true;
                        impl_->input_.selectionPressX = docX;
                        impl_->input_.selectionPressY = docY;
                        impl_->input_.selectionPastThreshold = false;
                    }
                    impl_->markAppBaseDirty();
                } else if (target && impl_->document_->ownsNode(target) &&
                           inEditableHost(target)) {
                    const int idx = static_cast<int>(target->childNodes().size());
                    sel->collapse(target, idx);
                    impl_->input_.selectionDragging = false;
                    impl_->input_.selectionAnchorNode.reset();
                    impl_->markAppBaseDirty();
                } else if (target && impl_->document_->ownsNode(target)) {
                    // A block with no text of its own: the caret goes into
                    // it (Chromium's answer), not into text elsewhere.
                    sel->collapse(target, 0);
                    impl_->input_.selectionDragging = false;
                    impl_->input_.selectionAnchorNode.reset();
                    impl_->markAppBaseDirty();
                } else {
                    sel->removeAllRanges();
                    impl_->input_.selectionDragging = false;
                    impl_->input_.selectionAnchorNode.reset();
                    impl_->markAppBaseDirty();
                }
            }
        }
    }
}

void Engine::handleMouseUp(float x, float y, int button) {
    noteUserActivity();
    if (impl_->input_.inputAssist.swapButtons && (button == 1 || button == 3)) button = 4 - button;
    // A click (down, up and its click event) used sticky keys' modifiers:
    // the one-shot ones let go once it is done.
    struct ClickDone {
        KeyboardAssist* k;
        ~ClickDone() { if (k) k->consumeLatch(); }
    } clickDone{impl_->input_.keyAssist.get()};
    if (impl_->input_.lockedElement.held() && !impl_->input_.lockedElement.get()) exitPointerLock();
    dom::Element* lockedUp = impl_->input_.lockedElement.get();
    const float prevMouseX = impl_->input_.lastMouseX, prevMouseY = impl_->input_.lastMouseY;
    const float evtX = lockedUp ? impl_->input_.lockedMouseX : x;
    const float evtY = lockedUp ? impl_->input_.lockedMouseY : y;
    const float movX = lockedUp ? 0.0f : (x - prevMouseX);
    const float movY = lockedUp ? 0.0f : (y - prevMouseY);
    const float docX = evtX, docY = evtY - static_cast<float>(contentTop()) + impl_->scrollY_;
    impl_->uiDirty_ = true;

    impl_->input_.lastMouseX = evtX;
    impl_->input_.lastMouseY = evtY;

    if (!lockedUp) impl_->remotePointer(x, y, 0.0f, 0.0f, button, false);

    button = platformToDomButton(button);
    impl_->input_.pressedButtons &= ~domButtonMask(button);
    impl_->gameInput_->dispatchMouseButtonAction(button, false);

    if (const OverlayContext oc = impl_->overlayContextNow(); impl_->overlayMgr_->handleMouseUp(x, impl_->overlayMouseY(y), button)) {
        impl_->markOverlayLayerDirty(oc);
        return;
    }

    if (impl_->viewportScrollbar_.isDragging()) {
        impl_->viewportScrollbar_.endDrag();
        impl_->input_.draggingViewportScrollbar = false;
        impl_->uiDirty_ = true;
    }
    if (impl_->elementScrollbar_.isDragging()) {
        impl_->elementScrollbar_.endDrag();
        impl_->input_.scrollbarDragTarget.reset();
        if (impl_->input_.scrollbarDragSystemDoc) {
            impl_->systemPanels_->markDirty();
            impl_->input_.scrollbarDragSystemDoc = nullptr;
        }
        impl_->uiDirty_ = true;
        return;
    }

    if (impl_->systemHandleMouseUp(x, y, button)) {
        return;
    }

    if (impl_->gizmoHandleMouseUp(docX, docY, button)) {
        return;
    }

    if (impl_->document_) {
        auto* activeEl = impl_->document_->activeElement();
        auto* input = getElInput(activeEl);
        if (input && input->isDragging()) {
            input->setDragging(false);
            dom::Event changeEvt("change");
            impl_->dispatchEvent(activeEl, changeEvt);
            impl_->uiDirty_ = true;
        }
    }

    if (button == 0) {
        impl_->input_.selectionDragging = false;
        impl_->input_.controlDragElement.reset();
    }
    impl_->terminalMouseUp(docX, docY, button);

    if (impl_->document_) {
        dom::Element* target = lockedUp ? lockedUp : hitTest(docX, docY);
        int mod = currentModState();
        float ct = static_cast<float>(contentTop());
        float clientY = evtY - ct;
        float pageY = clientY + impl_->scrollY_;

        // An element that holds the pointer hears of the release wherever it is.
        if (target && target->iframeDoc() && !pointerCaptureFor(kMousePointerId) &&
            impl_->iframeHandleMouseUp(target, docX, docY, button, movX, movY, mod)) {
            impl_->markAppBaseDirty();
            return;
        }

        scene::HtmlNode* hnHit = nullptr;
        dom::Element* hnEl = nullptr;
        float hnPxX = 0.0f, hnPxY = 0.0f;
        bool hnReleaseHit = (target && impl_->pickHtmlNodeUnderMouse(target, docX, docY,
                                                                hnHit, hnEl, hnPxX, hnPxY));
        if (impl_->input_.htmlNodeMouseDownNode) {
            dom::Element* downEl = impl_->input_.htmlNodeMouseDownElement.get();
            if (hnReleaseHit && hnHit == impl_->input_.htmlNodeMouseDownNode) {
                impl_->dispatchHtmlNodeMouseEvent("mouseup", hnEl, hnPxX, hnPxY,
                                            button, impl_->input_.pressedButtons, mod,
                                            movX, movY, /*bubbles=*/true);
                if (button == 0 && hnEl == downEl) {
                    impl_->dispatchHtmlNodeMouseEvent("click", hnEl, hnPxX, hnPxY,
                                                button, impl_->input_.pressedButtons, mod,
                                                movX, movY, /*bubbles=*/true);
                }
            } else {
                impl_->dispatchHtmlNodeMouseEvent("mouseup", downEl,
                                            hnPxX, hnPxY,
                                            button, impl_->input_.pressedButtons, mod,
                                            movX, movY, /*bubbles=*/true);
            }
            impl_->input_.htmlNodeMouseDownNode = nullptr;
            impl_->input_.htmlNodeMouseDownElement.reset();
            return;
        }

        dom::MouseEvent upEvt("mouseup");
        populateMouseEvent(upEvt, evtX, evtY, button, impl_->input_.pressedButtons,
                           movX, movY, impl_->scrollY_, mod, ct);
        if (target) applyMouseOffset(upEvt, target);

        ControlContext cctx{impl_->document_.get(), impl_->renderer_.get(), impl_->window_.get(),
                            &impl_->uiDirty_, impl_->overlayMgr_.get(), OverlayContext::App,
                            contentWidth(), contentHeight()};

        const bool onSelection = button == 0 && impl_->input_.dragDrop.selectionArmed();
        if (impl_->input_.dragDrop.finish(target, evtX, evtY,
                                          [&](dom::Element* on) { impl_->dropDragged(on, evtX, clientY); })) {
            impl_->markAppBaseDirty();
            return;
        }
        // The selected text was pressed and not dragged.
        if (onSelection) impl_->caretToPress(target, docX, docY);

        impl_->dispatchPointerAlias("pointerup", target, upEvt);
        dispatchDocMouseRelease(cctx, impl_->input_.appMouseState, target, upEvt,
                                evtX, clientY, button, impl_->input_.pressedButtons, mod,
                                movX, movY, evtX, pageY,
                                impl_->clickClockMs(),
                                impl_->input_.config.doubleClickThresholdMs,
                                impl_->input_.config.doubleClickDistancePx,
                                [this, docX, docY]() {
                                    flushLayoutForRead(impl_->document_.get());
                                    if (dom::Element* held = impl_->input_.lockedElement.get()) return held;
                                    return hitTest(docX, docY);
                                });
    }
}

void Engine::Impl::updateCursorFromHover(dom::Element* target) {
    std::string css;
    if (auto* term = target ? target->terminalControl() : nullptr) {
        // I-beam over text, pointer over a link, the program's own shape
        // (OSC 22), the arrow while the program has the mouse.
        css = term->pointerCursor(engine_.currentModState());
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
    if (input_.resolvedCursor != shapeName) input_.resolvedCursor = shapeName;
    if (displayMode_ == DisplayMode::Windowed && window_ && !input_.lockedElement.get()) {
        window_->cursor().setShape(shape);
    }
}

bool Engine::requestPointerLock(dom::Element* target) {
    if (!target || !impl_->document_ || !impl_->document_->isNodeLive(target)) return false;
    if (impl_->input_.lockedElement.get() == target) return true;

    impl_->input_.lockedElement.assign(impl_->document_.get(), target);
    impl_->input_.lockedMouseX = impl_->input_.lastMouseX;
    impl_->input_.lockedMouseY = impl_->input_.lastMouseY;

    if (impl_->window_) {
        impl_->window_->cursor().setRelativeMode(true);
    }

    if (impl_->document_) {
        dom::Event evt("pointerlockchange", true, false);
        evt.setIsTrusted(true);
        dom::dispatchDocumentEvent(impl_->document_.get(), evt);
    }
    return true;
}

void Engine::setPageVisibility(bool visible) {
    // Edge-triggered, as the web's is: focus-lost and minimized both call
    // this with false, and a page must not see two visibilitychange events
    // for one transition.
    if (impl_->pageVisible_ == visible) return;
    impl_->pageVisible_ = visible;
    if (!visible && impl_->viewTransitions_) impl_->viewTransitions_->skipCurrent("InvalidStateError", "the page was hidden");
    if (impl_->document_) {
        dom::Event evt("visibilitychange", true, false);
        evt.setIsTrusted(true);
        dom::dispatchDocumentEvent(impl_->document_.get(), evt);
    }
}

void Engine::exitPointerLock() {
    if (!impl_->input_.lockedElement.held()) return;
    impl_->input_.lockedElement.reset();
    impl_->input_.lastMouseX = impl_->input_.lockedMouseX;
    impl_->input_.lastMouseY = impl_->input_.lockedMouseY;

    if (impl_->window_) {
        impl_->window_->cursor().warp(impl_->input_.lockedMouseX, impl_->input_.lockedMouseY);
        impl_->window_->cursor().setRelativeMode(false);
    }

    if (impl_->document_) {
        dom::Event evt("pointerlockchange", true, false);
        evt.setIsTrusted(true);
        dom::dispatchDocumentEvent(impl_->document_.get(), evt);
    }
}

void Engine::dispatchTapAsMouse(float x, float y) {
    if (!impl_->document_) return;

    const float clientY = y - static_cast<float>(contentTop());
    dom::Element* target = hitTest(x, clientY + impl_->scrollY_);
    const int mod = currentModState();
    const double nowMs = impl_->clickClockMs();

    ControlContext cctx{impl_->document_.get(),
                        impl_->renderer_.get(), impl_->window_.get(), &impl_->uiDirty_,
                        impl_->overlayMgr_.get(), OverlayContext::App,
                        contentWidth(), contentHeight()};

    auto populate = [&](dom::MouseEvent& evt, int buttons) {
        evt.setIsTrusted(true);
        evt.setClientX(static_cast<double>(x));
        evt.setClientY(static_cast<double>(clientY));
        evt.setScreenX(static_cast<double>(x));
        evt.setScreenY(static_cast<double>(y));
        evt.setPageX(static_cast<double>(x));
        evt.setPageY(static_cast<double>(clientY + impl_->scrollY_));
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
    intent.ordinal = pressOrdinal(impl_->input_.appMouseState, target, x, clientY, nowMs,
                                  impl_->input_.config.doubleClickThresholdMs,
                                  impl_->input_.config.doubleClickDistancePx);
    dispatchDocMousePress(cctx, impl_->input_.appMouseState, target, downEvt, x, clientY, intent);

    // mouseup + click / dblclick via the shared release helper.
    dom::MouseEvent upEvt("mouseup");
    populate(upEvt, /*buttons=*/0);
    dispatchDocMouseRelease(cctx, impl_->input_.appMouseState, target, upEvt,
                            x, clientY, /*button=*/0, /*buttons=*/0, mod,
                            /*movementX=*/0.0f, /*movementY=*/0.0f,
                            x, clientY + impl_->scrollY_,
                            nowMs,
                            impl_->input_.config.doubleClickThresholdMs,
                            impl_->input_.config.doubleClickDistancePx);
    // Focus/caret chrome lives in the cached base layer.
    impl_->markAppBaseDirty();
}

} // namespace bro::engine
