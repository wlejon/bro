#include "engine/engine.h"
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
#include "layout/element_ref_adapter.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "dom/text_node.h"
#include "layout/control_text.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/layout_node_adapter.h"
#include "layout/selection_geometry.h"
#include "layout/skia_text_metrics.h"
#include "platform/keys.h"
#include "platform/window.h"

#include "layout/draw_traversal.h"
#include "render/skia_backend.h"
#include "scene/scene_graph.h"
#include "scene/nodes/html_node.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace bro::engine {

namespace {
// Whether an element paints a background of its own (a visible colour or an
// image / gradient): what makes an HtmlNode's <html>/<body> backdrop solid.
bool paintsBackground(dom::Element* el) {
    if (!el) return false;
    const auto& style = el->computedStyle();
    auto img = style.find("background-image");
    if (img != style.end() && !img->second.empty() && img->second != "none") return true;
    auto bg = style.find("background-color");
    bromath::Color c;
    return bg != style.end() && !bg->second.empty() &&
           layout::DrawTraversal::tryParseColor(bg->second, c) && c.a > 0.0f;
}
}  // namespace

dom::Element* Engine::iframeSetHover(dom::Element* frameEl, float docX, float docY) {
    if (!frameEl || !frameEl->iframeDoc()) return nullptr;
    auto* dp = static_cast<IframeDoc*>(frameEl->iframeDoc());
    if (!dp->document) return nullptr;
    dom::AbsoluteRect box = dom::absoluteContentBox(frameEl);
    dom::Element* sub = iframeHitTest(dp, docX - box.x, docY - box.y);
    dom::Element* prev = dp->hoveredElement.get();
    if (sub != prev || (!sub && dp->hoveredElement.held())) {
        if (prev) prev->markDirty();
        if (sub) sub->markDirty();
        dp->hoveredElement.assign(dp->document.get(), sub);
        uiDirty_ = true;
    }
    return sub;
}

bool Engine::iframeHandleMouseMove(dom::Element* frameEl, float docX, float docY,
                                   float movementX, float movementY, int mod) {
    if (!frameEl || !frameEl->iframeDoc()) return false;
    auto* dp = static_cast<IframeDoc*>(frameEl->iframeDoc());
    if (!dp->document) return false;
    dom::AbsoluteRect box = dom::absoluteContentBox(frameEl);
    float lx = docX - box.x, ly = docY - box.y;
    dom::Element* sub = iframeSetHover(frameEl, docX, docY);
    if (sub) {
        dom::MouseEvent moveEvt("mousemove");
        populateMouseEvent(moveEvt, lx, ly, 0, pressedButtons_, movementX, movementY,
                           0.0f, mod, 0.0f);
        applyMouseOffset(moveEvt, sub);
        dom::dispatchDomEvent(sub, moveEvt);
    }
    return true;
}

void Engine::setAppHover(dom::Element* target, float x, float y, float xrel, float yrel) {
    dom::Element* prevHover = hoveredElement_.get();
    if (target == prevHover) return;
    if (prevHover && prevHover->iframeDoc()) {
        auto* pdp = static_cast<IframeDoc*>(prevHover->iframeDoc());
        if (pdp->hoveredElement.held()) {
            if (dom::Element* prevSub = pdp->hoveredElement.get()) prevSub->markDirty();
            pdp->hoveredElement.reset();
            uiDirty_ = true;
        }
    }
    int mod = currentModState();
    // The hover transition, as the UI Events and Pointer Events
    // specs order it: out on the element left, leave on it and each
    // ancestor the pointer is no longer inside (innermost first),
    // over on the element entered, enter on each ancestor it is now
    // inside that it was not (outermost first) and on the element.
    // Each mouse event follows its pointer alias (pointerId 1).
    auto fire = [&](const char* type, dom::Element* el, bool bubbles,
                    dom::Element* related) {
        dom::MouseEvent evt(type, bubbles, bubbles);
        populateMouseEvent(evt, x, y, -1, pressedButtons_,
                          xrel, yrel, scrollY_, mod, static_cast<float>(contentTop()));
        evt.setRelatedTarget(related);
        applyMouseOffset(evt, el);
        dispatchEvent(el, evt);
    };
    std::vector<dom::Element*> left, entered;
    for (dom::Element* e = prevHover; e; e = e->parentElement()) left.push_back(e);
    for (dom::Element* e = target; e; e = e->parentElement()) entered.push_back(e);
    // Drop the shared ancestors (the pointer is still inside them).
    while (!left.empty() && !entered.empty() && left.back() == entered.back()) {
        left.pop_back();
        entered.pop_back();
    }

    if (prevHover) {
        fire("pointerout", prevHover, true, target);
        fire("mouseout", prevHover, true, target);
    }
    for (dom::Element* e : left) {
        fire("pointerleave", e, false, target);
        fire("mouseleave", e, false, target);
    }
    if (target) {
        fire("pointerover", target, true, prevHover);
        fire("mouseover", target, true, prevHover);
    }
    for (auto it = entered.rbegin(); it != entered.rend(); ++it) {
        fire("pointerenter", *it, false, prevHover);
        fire("mouseenter", *it, false, prevHover);
    }

    if (document_ && document_->cascade().usesHoverPseudo()) {
        markHoverChainDirty(document_->cascade(), hoveredElement_.get(), target);
        uiDirty_ = true;
    }
    hoveredElement_.assign(document_.get(), target);
    // Script's selector queries (matches(':hover'), querySelector) run on
    // this thread and read its hovered element.
    layout::ElementRefAdapter::setHoveredElement(target);
}

bool Engine::hoverRecheckDue() const {
    return hoverRecheckPending_ || (document_ && document_->scrollGeneration() != hoverScrollGen_);
}

// Chrome's fake mouse move: what is under a pointer that has not moved
// changes when the page does (an element replaced under it, one appearing,
// a scroll), and the hover follows it as a move would, :hover and the
// boundary events (over/out, enter/leave, pointer and mouse), with no
// mousemove or pointermove. Once a frame after a layout, a DOM change or a
// scroll, while no button is down, no pointer is captured or locked and no
// drag holds the pointer; the main document and an iframe under the pointer,
// each bro.window.open() window by its own pointer, system panels over the
// page.
void Engine::recheckHover() {
    hoverRecheckPending_ = false;
    if (document_) hoverScrollGen_ = document_->scrollGeneration();

    for (auto& hp : windowHosts_->all()) {
        if (!hp || hp->pendingClose || !hp->document || !hp->pointerIn || hp->pressedButtons != 0 ||
            hp->controlDragElement.get())
            continue;
        WindowHost& h = *hp;
        hostSetHover(h, windowHostHitTest(h, h.lastMouseX, h.lastMouseY), h.lastMouseX, h.lastMouseY, 0.0f, 0.0f);
        windowHostUpdateCursor(h, h.hoveredElement.get());
    }

    if (!pointerInWindow_ || pressedButtons_ != 0 || !pointerCaptures_.empty() || lockedElement_.held()) return;
    if (controlDragElement_.get() || selectionDragging_ || viewportScrollbar_.isDragging() ||
        elementScrollbar_.isDragging())
        return;
    if (inspector_->pickerMode() && inspector_->visible()) return;
    const float x = lastMouseX_, y = lastMouseY_;
    if (systemPanels_->anyVisible()) {
        SystemDocument* doc = nullptr;
        dom::Element* t = systemHoverHit(x, y, doc);
        systemSetHover(t, doc, x, y);
        if (t) return;  // a panel over the page has the pointer, as a move gives it
    }
    if (!document_ || !document_->documentElement() || overlayMgr_->hasActive()) return;
    const float docX = x, docY = y - static_cast<float>(contentTop()) + scrollY_;
    dom::Element* target = hitTest(docX, docY);
    if (target && target->iframeDoc()) iframeSetHover(target, docX, docY);
    setAppHover(target, x, y, 0.0f, 0.0f);
    updateCursorFromHover(hoveredElement_.get());
}

void Engine::handleMouseMove(float x, float y, float xrel, float yrel) {
    noteUserActivity();
    // The viewer's sensitivity and inversion shape the motion (movementX/Y);
    // the pointer's position stays where the system put it.
    xrel *= inputAssist_.sensitivity;
    yrel *= inputAssist_.invertY ? -inputAssist_.sensitivity : inputAssist_.sensitivity;
    pointerInWindow_ = true;
    if (lockedElement_.held() && !lockedElement_.get()) exitPointerLock();

    // Over a <remoteview> the motion goes to its screen too; while that
    // screen's pointer is locked, only there (input_remote.cpp).
    if (!lockedElement_.get()) {
        remotePointer(x, y, xrel, yrel, 0, false);
        if (remoteLockedView_) return;
    }

    if (dom::Element* locked = lockedElement_.get()) {
        if (document_) {
            int mod = currentModState();
            dom::MouseEvent moveEvt("mousemove", true, true);
            populateMouseEvent(moveEvt, lockedMouseX_, lockedMouseY_, -1,
                               pressedButtons_, xrel, yrel, scrollY_, mod,
                               static_cast<float>(contentTop()));
            applyMouseOffset(moveEvt, locked);
            dispatchPointerAlias("pointermove", locked, moveEvt);
            dispatchEvent(locked, moveEvt);
        }
        lastMouseX_ = lockedMouseX_;
        lastMouseY_ = lockedMouseY_;
        return;
    }

    float docX = x, docY = y - static_cast<float>(contentTop()) + scrollY_;

    bool overlayActive = overlayMgr_->hasActive();
    if (const OverlayContext oc = overlayContextNow(); overlayActive && overlayMgr_->handleMouseMove(x, overlayMouseY(y))) {
        markOverlayLayerDirty(oc);
    }
    // A passive overlay (datalist suggestions) holds the pointer only over
    // itself; elsewhere the page keeps its hover.
    if (overlayActive && !overlayMgr_->hasModal() && overlayMgr_->active() &&
        !overlayMgr_->active()->pointInBounds(x, overlayMouseY(y))) {
        overlayActive = false;
    }

    if (auto* dragEl = controlDragElement_.get()) {
        float cx = x;
        float cy = controlDragIsPanel_ ? y : y - static_cast<float>(contentTop());
        if (auto* input = getElInput(dragEl)) {
            input->caretToPoint(cx, cy, /*extend=*/true);
        } else if (auto* ta = getElTextarea(dragEl)) {
            ta->caretToPoint(cx, cy, /*extend=*/true);
        }
        if (controlDragIsPanel_) systemPanels_->markDirty();
        else markAppBaseDirty();

        if (!controlDragIsPanel_ && document_) {
            if (dom::Element* target = hitTest(docX, docY)) {
                int mod = currentModState();
                dom::MouseEvent moveEvt("mousemove", true, true);
                populateMouseEvent(moveEvt, x, y, -1, pressedButtons_,
                                   xrel, yrel, scrollY_, mod,
                                   static_cast<float>(contentTop()));
                applyMouseOffset(moveEvt, target);
                dispatchPointerAlias("pointermove", target, moveEvt);
                dispatchEvent(target, moveEvt);
            }
        }
        lastMouseX_ = x;
        lastMouseY_ = y;
        return;
    }

    if (systemPanels_->anyVisible() && !elementScrollbar_.isDragging() &&
        systemHandleMouseMove(x, y)) {
        lastMouseX_ = x;
        lastMouseY_ = y;
        return;
    }

    if (inspector_->pickerMode() && inspector_->visible()) {
        dom::Element* hit = hitTest(docX, docY);
        if (hit != inspector_->pickerHover()) {
            inspector_->setPickerHover(hit);
            markAppBaseDirty();
        }
        lastMouseX_ = x;
        lastMouseY_ = y;
        return;
    }

    if (gizmoHandleMouseMove(docX, docY)) {
        lastMouseX_ = x;
        lastMouseY_ = y;
        return;
    }

    dom::TextNode* selAnchor = selectionAnchorNode_.get();
    if (selectionDragging_ && document_ && textMetrics_ && selAnchor) {
        if (!selectionPastThreshold_) {
            const float kThreshold = 4.0f;
            float dx = docX - selectionPressX_;
            float dy = docY - selectionPressY_;
            if (dx*dx + dy*dy < kThreshold * kThreshold) {
            } else {
                selectionPastThreshold_ = true;
            }
        }
        auto* dragHost = editableHostOf(selAnchor);
        auto hit = selectionPastThreshold_
            ? layout::hitTestText(document_.get(), docX, docY, *textMetrics_,
                                  dragHost)
            : layout::TextHit{};
        if (hit.textNode && document_->ownsNode(hit.textNode) &&
            document_->ownsNode(selAnchor)) {
            auto* sel = document_->selection();
            dom::Range probe;
            probe.setStart(selAnchor, selectionAnchorOffset_);
            bool backward = probe.comparePoint(hit.textNode, hit.srcOffset) < 0;
            if (backward) {
                sel->setRange(hit.textNode, hit.srcOffset,
                              selAnchor, selectionAnchorOffset_,
                              dom::Selection::Backward);
            } else {
                sel->setRange(selAnchor, selectionAnchorOffset_,
                              hit.textNode, hit.srcOffset,
                              dom::Selection::Forward);
            }
            markAppBaseDirty();
        }
    }

    if (viewportScrollbar_.isDragging()) {
        float ct = static_cast<float>(contentTop());
        float vh = static_cast<float>(contentHeight());
        auto& vs = viewportScrollbar_.style();
        auto m = viewportScrollbar_.layout(
            static_cast<float>(viewportWidth_) - vs.width - vs.margin,
            ct, vh, userScrollHeight(), vh, scrollY_);
        float maxScroll = std::max(0.0f, documentHeight_ - vh);
        setViewportScrollY(std::clamp(
            viewportScrollbar_.updateDrag(y, documentHeight_, vh, m),
            0.0f, maxScroll));
        uiDirty_ = true;
        lastMouseX_ = x;
        lastMouseY_ = y;
        return;
    }

    if (elementScrollbar_.isDragging() && scrollbarDragTarget_) {
        auto* elem = scrollbarDragTarget_.get();
        float dragY = scrollbarDragSystemDoc_
            ? y : y - static_cast<float>(contentTop());
        const float along = elementScrollbar_.dragHorizontal() ? x : dragY;
        if (dragElementScrollbar(elem, elementScrollbar_, along)) {
            if (scrollbarDragSystemDoc_) {
                if (scrollbarDragSystemDoc_->document)
                    scrollbarDragSystemDoc_->document->markDirty();
                systemPanels_->markDirty();
            } else {
                dispatchScrollEvent(elem);
                markAppBaseDirty();
            }
        }
        uiDirty_ = true;
        lastMouseX_ = x;
        lastMouseY_ = y;
        return;
    }

    {
        float ct = static_cast<float>(contentTop());
        float vh = static_cast<float>(contentHeight());
        auto& vs = viewportScrollbar_.style();
        auto m = viewportScrollbar_.layout(
            static_cast<float>(viewportWidth_) - vs.width - vs.margin,
            ct, vh, userScrollHeight(), vh, scrollY_);
        bool wasHovered = viewportScrollbar_.isHovered();
        viewportScrollbar_.setHovered(viewportScrollbar_.thumbHitTest(x, y, m));
        if (wasHovered != viewportScrollbar_.isHovered()) uiDirty_ = true;
    }

    if (document_ && document_->documentElement()) {
        float cyEl = y - static_cast<float>(contentTop());
        ScrollbarMetrics em;
        dom::Element* hitElem = findElementScrollbarHit(
            document_->documentElement(), x, cyEl,
            0.0f, -scrollY_, elementScrollbar_, em);
        dom::Element* prevHovered = scrollbarHoveredElement_.get();
        if (hitElem && elementScrollbar_.thumbHitTest(x, cyEl, em)) {
            scrollbarHoveredElement_.assign(document_.get(), hitElem);
        } else {
            scrollbarHoveredElement_.reset();
        }
        if (prevHovered != scrollbarHoveredElement_.get()) uiDirty_ = true;
    }

    if (document_) {
        auto* activeEl = document_->activeElement();
        auto* rangeInput = getElInput(activeEl);
        if (rangeInput && rangeInput->isDragging()) {
            auto dp = rangeInput->lastDrawPos();
            float thumbR = rangeInput->shownThumbRadius();
            float trackStart = dp.x + thumbR;
            float trackEnd = dp.x + dp.w - thumbR;
            float pct = (trackEnd > trackStart) ?
                std::clamp((x - trackStart) / (trackEnd - trackStart), 0.0f, 1.0f) : 0.0f;
            float mn = rangeInput->rangeMin(), mx = rangeInput->rangeMax();
            float val = mn + pct * (mx - mn);
            float step = rangeInput->rangeStep();
            if (step > 0) {
                val = mn + std::round((val - mn) / step) * step;
                val = std::clamp(val, mn, mx);
            }
            char buf[64];
            snprintf(buf, sizeof(buf), "%g", static_cast<double>(val));
            activeEl->setAttribute("value", buf);
            dispatchInputEvent(activeEl);
            uiDirty_ = true;
        }
    }

    if (document_ && !overlayActive) {
        dom::Element* target = hitTest(docX, docY);

        if (target && target->iframeDoc()) {
            iframeHandleMouseMove(target, docX, docY, xrel, yrel,
                                  currentModState());
        }

        dom::Element* prevHover = hoveredElement_.get();
        setAppHover(target, x, y, xrel, yrel);

        // Selection drags, reports and link hover (before the cursor, which
        // follows the link under the pointer).
        terminalMouseMove(target, prevHover, docX, docY);
        updateCursorFromHover(hoveredElement_.get());

        scene::HtmlNode* hnNode = nullptr;
        dom::Element* hnEl = nullptr;
        float hnPxX = 0.0f, hnPxY = 0.0f;
        // A drag begun on the page (a press not on an HtmlNode) stays the
        // page's: crossing a node on the way neither hovers it nor takes the
        // moves from the element that has the press.
        const bool pageDrag = pressedButtons_ != 0 && !htmlNodeMouseDownNode_;
        bool hnHit = (target && !pageDrag && pickHtmlNodeUnderMouse(target, docX, docY,
                                                                    hnNode, hnEl, hnPxX, hnPxY));
        dom::Element* prevHnEl = hoveredHtmlElement_.get();
        if (hnEl != prevHnEl) {
            int mod = currentModState();
            if (prevHnEl) {
                dispatchHtmlNodeMouseEvent("mouseout", prevHnEl,
                                            hnPxX, hnPxY, -1, pressedButtons_,
                                            mod, xrel, yrel, /*bubbles=*/true,
                                            hnEl);
                dispatchHtmlNodeMouseEvent("mouseleave", prevHnEl,
                                            hnPxX, hnPxY, -1, pressedButtons_,
                                            mod, xrel, yrel, /*bubbles=*/false,
                                            hnEl);
                if (auto* ph = hoveredHtmlElement_.get()) ph->markDirty();
            }
            if (hnEl) {
                dispatchHtmlNodeMouseEvent("mouseover", hnEl,
                                            hnPxX, hnPxY, -1, pressedButtons_,
                                            mod, xrel, yrel, /*bubbles=*/true,
                                            prevHnEl);
                dispatchHtmlNodeMouseEvent("mouseenter", hnEl,
                                            hnPxX, hnPxY, -1, pressedButtons_,
                                            mod, xrel, yrel, /*bubbles=*/false,
                                            prevHnEl);
                hnEl->markDirty();
            }
            hoveredHtmlElement_.assign(hnNode ? hnNode->document() : nullptr, hnEl);
            hoveredHtmlNode_ = hnNode;
            uiDirty_ = true;
        }

        if (hnHit) {
            int mod = currentModState();
            dispatchHtmlNodeMouseEvent("mousemove", hnEl, hnPxX, hnPxY,
                                        -1, pressedButtons_, mod,
                                        xrel, yrel, /*bubbles=*/true);
        } else if (target) {
            int mod = currentModState();
            dom::MouseEvent moveEvt("mousemove", true, true);
            populateMouseEvent(moveEvt, x, y, -1, pressedButtons_,
                              xrel, yrel, scrollY_, mod, static_cast<float>(contentTop()));
            applyMouseOffset(moveEvt, target);
            dispatchPointerAlias("pointermove", target, moveEvt);
            dispatchEvent(target, moveEvt);
        }

        dragDrop_.update(target, x, y, pressedButtons_);
        if (dragDrop_.takeStarted()) beginNativeDrag();
    }

    lastMouseX_ = x;
    lastMouseY_ = y;
    if (displayMode_ == DisplayMode::Drm) cursorVisible_ = true;
}

scene::SceneGraph* Engine::sceneGraphForElement(const dom::Element* el) const {
    if (!el) return nullptr;
    for (auto& sg : sceneGraphs_) {
        if (sg.element == el && sg.graph) return sg.graph.get();
    }
    return nullptr;
}

bool Engine::elementAbsoluteOrigin(dom::Element* el, float& outX, float& outY) const {
    if (!el) return false;
    dom::AbsolutePoint p = dom::absoluteContentOrigin(el);
    outX = p.x;
    outY = p.y;
    return true;
}

void Engine::materializeSceneHtml() {
    auto* skia = dynamic_cast<render::SkiaRenderer*>(renderer_.get());
    if (!skia || sceneGraphs_.empty()) return;
    // Their documents match :hover against the node element under the
    // pointer; the page's own target is put back after.
    layout::ElementRefAdapter::setHoveredElement(hoveredHtmlElement_.get());
    for (auto& sg : sceneGraphs_)
        if (sg.graph) sg.graph->materializeHtmlNodes(skia, deviceScale_.render);
    layout::ElementRefAdapter::setHoveredElement(hoveredElement_.get());
}

bool Engine::pickHtmlNodeUnderMouse(dom::Element* canvasEl, float docX, float docY,
                                    scene::HtmlNode*& outNode, dom::Element*& outEl,
                                    float& outLocalPxX, float& outLocalPxY) {
    outNode = nullptr;
    outEl = nullptr;
    auto* sg = sceneGraphForElement(canvasEl);
    if (!sg) return false;

    float originX = 0.0f, originY = 0.0f;
    if (!elementAbsoluteOrigin(canvasEl, originX, originY)) return false;
    const float canvasLocalX = docX - originX;
    const float canvasLocalY = docY - originY;

    // A billboard takes the pointer only where it shows content: the hit
    // test inside its document must land on an element (pointer-events:
    // none content is skipped by the hit test itself), and a landing on the
    // bare backdrop (<html>, <body>, and the shell's root wrapper the node's
    // html is parsed into) counts only if that backdrop is painted.
    // Otherwise the pointer passes to the next billboard behind, and past
    // the last one to the canvas, as it would through a transparent overlay.
    std::vector<scene::SceneGraph::HtmlNodePick> picks;
    sg->pickHtmlNodes(canvasLocalX, canvasLocalY, picks);
    for (const auto& pick : picks) {
        if (!pick.node) continue;
        auto* doc = pick.node->document();
        if (!doc) continue;
        auto* root = doc->layoutRoot();
        if (!root) continue;

        auto* layoutNode = htmlayout::layout::hitTest(root, pick.localPxX, pick.localPxY);
        auto* hitEl = layout::LayoutNodeAdapter::elementFor(layoutNode);
        if (!hitEl) continue;
        const bool onBackdropBox =
            static_cast<layout::LayoutNodeAdapter*>(layoutNode)->element() == hitEl &&
            (hitEl == doc->documentElement() || hitEl == doc->body() || hitEl == pick.node->root());
        if (onBackdropBox &&
            !paintsBackground(doc->documentElement()) && !paintsBackground(doc->body()) &&
            !paintsBackground(pick.node->root())) continue;

        outNode = pick.node;
        outEl = hitEl;
        outLocalPxX = pick.localPxX;
        outLocalPxY = pick.localPxY;
        return true;
    }
    return false;
}

void Engine::dispatchHtmlNodeMouseEvent(const std::string& type,
                                        dom::Element* target,
                                        float localPxX, float localPxY,
                                        int button, int pressedButtons, int mods,
                                        float movX, float movY, bool bubbles,
                                        dom::Element* relatedTarget) {
    if (!target) return;
    dom::MouseEvent evt(type, bubbles, /*cancelable=*/true);
    evt.setIsTrusted(true);
    evt.setClientX(static_cast<double>(localPxX));
    evt.setClientY(static_cast<double>(localPxY));
    evt.setScreenX(static_cast<double>(localPxX));
    evt.setScreenY(static_cast<double>(localPxY));
    evt.setPageX(static_cast<double>(localPxX));
    evt.setPageY(static_cast<double>(localPxY));
    evt.setMovementX(static_cast<double>(movX));
    evt.setMovementY(static_cast<double>(movY));
    evt.setButton(button);
    evt.setButtons(pressedButtons);
    evt.setShiftKey((mods & platform::kmod::Shift) != 0);
    evt.setCtrlKey ((mods & platform::kmod::Ctrl ) != 0);
    evt.setAltKey  ((mods & platform::kmod::Alt  ) != 0);
    evt.setMetaKey ((mods & platform::kmod::Gui  ) != 0);
    if (relatedTarget) evt.setRelatedTarget(relatedTarget);

    evt.setOffsetX(static_cast<double>(localPxX));
    evt.setOffsetY(static_cast<double>(localPxY));

    const char* pointerType = (type == "mousedown") ? "pointerdown"
                            : (type == "mouseup")   ? "pointerup"
                            : (type == "mousemove") ? "pointermove"
                            : nullptr;
    if (pointerType) dispatchPointerAlias(pointerType, target, evt);

    dispatchEvent(target, evt);
}

} // namespace bro::engine
