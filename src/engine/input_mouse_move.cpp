#include "layout/svg_hit.h"
#include "engine/engine.h"
#include "render/surface_renderer.h"
#include "engine/engine_impl.h"
#include "engine/inspector.h"
#include "engine/input_common.h"
#include "engine/overflow.h"
#include "engine/overlay.h"
#include "engine/replaced_elements.h"
#include "engine/settings.h"
#include "engine/iframe.h"
#include "dom/control_state.h"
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
#include "layout/shaped_text_metrics.h"
#include "platform/keys.h"
#include "platform/window.h"

#include "layout/draw_traversal.h"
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

// The pointer left `frameEl`: nothing in its document, or in a frame in that,
// is hovered.
void Engine::Impl::iframeClearHover(dom::Element* frameEl) {
    auto* dp = frameEl ? static_cast<IframeDoc*>(frameEl->iframeDoc()) : nullptr;
    if (!dp || !dp->hoveredElement.held()) return;
    if (dom::Element* sub = dp->hoveredElement.get()) {
        iframeClearHover(sub);
        sub->markDirty();
    }
    dp->hoveredElement.reset();
    uiDirty_ = true;
}

dom::Element* Engine::Impl::iframeSetHover(dom::Element* frameEl, float docX, float docY) {
    if (!frameEl || !frameEl->iframeDoc()) return nullptr;
    auto* dp = static_cast<IframeDoc*>(frameEl->iframeDoc());
    if (!dp->document) return nullptr;
    dom::AbsoluteRect box = dom::absoluteContentBox(frameEl);
    dom::Element* sub = iframeHitTest(dp, docX - box.x, docY - box.y);
    if (sub && sub->iframeDoc()) iframeSetHover(sub, docX - box.x, docY - box.y);
    dom::Element* prev = dp->hoveredElement.get();
    if (sub != prev || (!sub && dp->hoveredElement.held())) {
        if (prev) iframeClearHover(prev);
        if (prev) prev->markDirty();
        if (sub) sub->markDirty();
        dp->hoveredElement.assign(dp->document.get(), sub);
        uiDirty_ = true;
    }
    return sub;
}

bool Engine::Impl::iframeHandleMouseMove(dom::Element* frameEl, float docX, float docY,
                                   float movementX, float movementY, int mod) {
    if (!frameEl || !frameEl->iframeDoc()) return false;
    auto* dp = static_cast<IframeDoc*>(frameEl->iframeDoc());
    if (!dp->document) return false;
    dom::AbsoluteRect box = dom::absoluteContentBox(frameEl);
    float lx = docX - box.x, ly = docY - box.y;
    dom::Element* sub = iframeSetHover(frameEl, docX, docY);
    if (sub && iframeHandleMouseMove(sub, lx, ly, movementX, movementY, mod)) return true;   // a frame in it
    if (sub) {
        dom::MouseEvent moveEvt("mousemove");
        populateMouseEvent(moveEvt, lx, ly, 0, input_.pressedButtons, movementX, movementY,
                           0.0f, mod, 0.0f);
        applyMouseOffset(moveEvt, sub);
        dom::dispatchDomEvent(sub, moveEvt);
    }
    return true;
}

void Engine::Impl::setAppHover(dom::Element* target, float x, float y, float xrel, float yrel) {
    dom::Element* prevHover = input_.hoveredElement.get();
    if (target == prevHover) return;
    iframeClearHover(prevHover);
    int mod = engine_.currentModState();
    // The hover transition, as the UI Events and Pointer Events
    // specs order it: out on the element left, leave on it and each
    // ancestor the pointer is no longer inside (innermost first),
    // over on the element entered, enter on each ancestor it is now
    // inside that it was not (outermost first) and on the element.
    // Each mouse event follows its pointer alias (pointerId 1).
    auto fire = [&](const char* type, dom::Element* el, bool bubbles,
                    dom::Element* related) {
        dom::MouseEvent evt(type, bubbles, bubbles);
        populateMouseEvent(evt, x, y, -1, input_.pressedButtons,
                          xrel, yrel, scrollY_, mod, static_cast<float>(engine_.contentTop()));
        evt.setRelatedTarget(related);
        applyMouseOffset(evt, el);
        if (type[0] == 'p') describePointer(evt);
        dispatchEvent(el, evt);
    };
    std::vector<dom::ElementHandle> left, entered;
    for (dom::Element* e = prevHover; e; e = e->parentElement()) left.emplace_back(document_.get(), e);
    for (dom::Element* e = target; e; e = e->parentElement()) entered.emplace_back(document_.get(), e);
    // Drop the shared ancestors (the pointer is still inside them).
    while (!left.empty() && !entered.empty() && left.back().get() == entered.back().get()) {
        left.pop_back();
        entered.pop_back();
    }
    const dom::ElementHandle prevH(document_.get(), prevHover);
    const dom::ElementHandle targetH(document_.get(), target);

    if (dom::Element* p = prevH.get()) {
        fire("pointerout", p, true, targetH.get());
        if (dom::Element* p2 = prevH.get()) fire("mouseout", p2, true, targetH.get());
    }
    for (const dom::ElementHandle& eh : left) {
        if (dom::Element* e = eh.get()) fire("pointerleave", e, false, targetH.get());
        if (dom::Element* e = eh.get()) fire("mouseleave", e, false, targetH.get());
    }
    if (dom::Element* t = targetH.get()) {
        fire("pointerover", t, true, prevH.get());
        if (dom::Element* t2 = targetH.get()) fire("mouseover", t2, true, prevH.get());
    }
    for (auto it = entered.rbegin(); it != entered.rend(); ++it) {
        if (dom::Element* e = it->get()) fire("pointerenter", e, false, prevH.get());
        if (dom::Element* e = it->get()) fire("mouseenter", e, false, prevH.get());
    }

    dom::Element* liveTarget = targetH.get();
    if (document_ && document_->cascade().usesHoverPseudo()) {
        markHoverChainDirty(document_->cascade(), input_.hoveredElement.get(), liveTarget);
        uiDirty_ = true;
    }
    input_.hoveredElement.assign(document_.get(), liveTarget);
    // Script's selector queries (matches(':hover'), querySelector) run on
    // this thread and read its hovered element.
    layout::ElementRefAdapter::setHoveredElement(liveTarget);
}

bool Engine::Impl::hoverRecheckDue() const {
    return input_.hoverRecheckPending || (document_ && document_->scrollGeneration() != input_.hoverScrollGen);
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
void Engine::Impl::recheckHover() {
    input_.hoverRecheckPending = false;
    if (document_) input_.hoverScrollGen = document_->scrollGeneration();

    std::vector<uint64_t> winIds;
    winIds.reserve(windowHosts_->all().size());
    for (const auto& hp : windowHosts_->all()) {
        if (hp && hp->id != 0) winIds.push_back(hp->id);
    }
    for (uint64_t id : winIds) {
        if (!input_.pointerCaptures.empty()) break;
        WindowHost* hp = windowHosts_->byId(id);
        if (!hp || hp->pendingClose || !hp->document || !hp->pointerIn || hp->pressedButtons != 0 ||
            hp->controlDragElement.get())
            continue;
        hostSetHover(*hp, windowHostHitTest(*hp, hp->lastMouseX, hp->lastMouseY), hp->lastMouseX, hp->lastMouseY, 0.0f, 0.0f);
        if (WindowHost* still = windowHosts_->byId(id); still && !still->pendingClose) {
            windowHostUpdateCursor(*still, still->hoveredElement.get());
        }
    }

    if (!input_.pointerInWindow || input_.pressedButtons != 0 || !input_.pointerCaptures.empty() || input_.lockedElement.held()) return;
    if (input_.controlDragElement.get() || input_.selectionDragging || viewportScrollbar_.isDragging() ||
        elementScrollbar_.isDragging())
        return;
    if (inspector_->pickerMode() && inspector_->visible()) return;
    const float x = input_.lastMouseX, y = input_.lastMouseY;
    if (systemPanels_->anyVisible()) {
        SystemDocument* doc = nullptr;
        dom::Element* t = systemHoverHit(x, y, doc);
        systemSetHover(t, doc, x, y);
        if (t) return;  // a panel over the page has the pointer, as a move gives it
    }
    if (!document_ || !document_->documentElement() || overlayMgr_->hasActive()) return;
    const float docX = x, docY = y - static_cast<float>(engine_.contentTop()) + scrollY_;
    dom::Element* target = engine_.hitTest(docX, docY);
    if (target && target->iframeDoc()) iframeSetHover(target, docX, docY);
    setAppHover(target, x, y, 0.0f, 0.0f);
    updateCursorFromHover(input_.hoveredElement.get());
}

void Engine::handleMouseMove(float x, float y, float xrel, float yrel) {
    noteUserActivity();
    // The viewer's sensitivity and inversion shape the motion (movementX/Y);
    // the pointer's position stays where the system put it.
    xrel *= impl_->input_.inputAssist.sensitivity;
    yrel *= impl_->input_.inputAssist.invertY ? -impl_->input_.inputAssist.sensitivity : impl_->input_.inputAssist.sensitivity;
    impl_->input_.pointerInWindow = true;
    if (impl_->input_.lockedElement.held() && !impl_->input_.lockedElement.get()) exitPointerLock();

    // Over a <remoteview> the motion goes to its screen too; while that
    // screen's pointer is locked, only there (input_remote.cpp).
    if (!impl_->input_.lockedElement.get()) {
        impl_->remotePointer(x, y, xrel, yrel, 0, false);
        if (impl_->remote_.lockedView) return;
    }

    if (dom::Element* locked = impl_->input_.lockedElement.get()) {
        if (impl_->document_) {
            const dom::ElementHandle lockedH(impl_->document_.get(), locked);
            int mod = currentModState();
            dom::MouseEvent moveEvt("mousemove", true, true);
            populateMouseEvent(moveEvt, impl_->input_.lockedMouseX, impl_->input_.lockedMouseY, -1,
                               impl_->input_.pressedButtons, xrel, yrel, impl_->scrollY_, mod,
                               static_cast<float>(contentTop()));
            applyMouseOffset(moveEvt, locked);
            impl_->dispatchPointerAlias("pointermove", locked, moveEvt);
            if (dom::Element* locked2 = lockedH.get()) impl_->dispatchEvent(locked2, moveEvt);
        }
        impl_->input_.lastMouseX = impl_->input_.lockedMouseX;
        impl_->input_.lastMouseY = impl_->input_.lockedMouseY;
        return;
    }

    float docX = x, docY = y - static_cast<float>(contentTop()) + impl_->scrollY_;

    bool overlayActive = impl_->overlayMgr_->hasActive();
    if (const OverlayContext oc = impl_->overlayContextNow(); overlayActive && impl_->overlayMgr_->handleMouseMove(x, impl_->overlayMouseY(y))) {
        impl_->markOverlayLayerDirty(oc);
    }
    // A passive overlay (datalist suggestions) holds the pointer only over
    // itself; elsewhere the page keeps its hover.
    if (overlayActive && !impl_->overlayMgr_->hasModal() && impl_->overlayMgr_->active() &&
        !impl_->overlayMgr_->active()->pointInBounds(x, impl_->overlayMouseY(y))) {
        overlayActive = false;
    }

    if (auto* dragEl = impl_->input_.controlDragElement.get()) {
        float cx = x;
        float cy = impl_->input_.controlDragIsPanel ? y : y - static_cast<float>(contentTop());
        if (auto* input = getElInput(dragEl)) {
            input->caretToPoint(cx, cy, /*extend=*/true);
        } else if (auto* ta = getElTextarea(dragEl)) {
            ta->caretToPoint(cx, cy, /*extend=*/true);
        }
        if (impl_->input_.controlDragIsPanel) impl_->systemPanels_->markDirty();
        else impl_->markAppBaseDirty();

        if (!impl_->input_.controlDragIsPanel && impl_->document_) {
            if (dom::Element* target = hitTest(docX, docY)) {
                const dom::ElementHandle targetH(impl_->document_.get(), target);
                int mod = currentModState();
                dom::MouseEvent moveEvt("mousemove", true, true);
                populateMouseEvent(moveEvt, x, y, -1, impl_->input_.pressedButtons,
                                   xrel, yrel, impl_->scrollY_, mod,
                                   static_cast<float>(contentTop()));
                applyMouseOffset(moveEvt, target);
                impl_->dispatchPointerAlias("pointermove", target, moveEvt);
                if (dom::Element* target2 = targetH.get()) impl_->dispatchEvent(target2, moveEvt);
            }
        }
        impl_->input_.lastMouseX = x;
        impl_->input_.lastMouseY = y;
        return;
    }

    if (impl_->systemPanels_->anyVisible() && !impl_->elementScrollbar_.isDragging() &&
        impl_->systemHandleMouseMove(x, y)) {
        impl_->input_.lastMouseX = x;
        impl_->input_.lastMouseY = y;
        return;
    }

    if (impl_->inspector_->pickerMode() && impl_->inspector_->visible()) {
        dom::Element* hit = hitTest(docX, docY);
        if (hit != impl_->inspector_->pickerHover()) {
            impl_->inspector_->setPickerHover(hit);
            impl_->markAppBaseDirty();
        }
        impl_->input_.lastMouseX = x;
        impl_->input_.lastMouseY = y;
        return;
    }

    if (impl_->gizmoHandleMouseMove(docX, docY)) {
        impl_->input_.lastMouseX = x;
        impl_->input_.lastMouseY = y;
        return;
    }

    dom::TextNode* selAnchor = impl_->input_.selectionAnchorNode.get();
    if (impl_->input_.selectionDragging && impl_->document_ && impl_->textMetrics_ && selAnchor) {
        if (!impl_->input_.selectionPastThreshold) {
            const float kThreshold = 4.0f;
            float dx = docX - impl_->input_.selectionPressX;
            float dy = docY - impl_->input_.selectionPressY;
            if (dx*dx + dy*dy < kThreshold * kThreshold) {
            } else {
                impl_->input_.selectionPastThreshold = true;
            }
        }
        auto* dragHost = editableHostOf(selAnchor);
        auto hit = impl_->input_.selectionPastThreshold
            ? layout::hitTestText(impl_->document_.get(), docX, docY, *impl_->textMetrics_,
                                  dragHost)
            : layout::TextHit{};
        if (hit.textNode && impl_->document_->ownsNode(hit.textNode) &&
            impl_->document_->ownsNode(selAnchor)) {
            auto* sel = impl_->document_->selection();
            dom::Range probe;
            probe.setStart(selAnchor, impl_->input_.selectionAnchorOffset);
            bool backward = probe.comparePoint(hit.textNode, hit.srcOffset) < 0;
            if (backward) {
                sel->setRange(hit.textNode, hit.srcOffset,
                              selAnchor, impl_->input_.selectionAnchorOffset,
                              dom::Selection::Backward);
            } else {
                sel->setRange(selAnchor, impl_->input_.selectionAnchorOffset,
                              hit.textNode, hit.srcOffset,
                              dom::Selection::Forward);
            }
            impl_->markAppBaseDirty();
        }
    }

    if (impl_->viewportScrollbar_.isDragging()) {
        float ct = static_cast<float>(contentTop());
        float vh = static_cast<float>(contentHeight());
        auto& vs = impl_->viewportScrollbar_.style();
        auto m = impl_->viewportScrollbar_.layout(
            static_cast<float>(impl_->viewportWidth_) - vs.width - vs.margin,
            ct, vh, impl_->userScrollHeight(), vh, impl_->scrollY_);
        float maxScroll = std::max(0.0f, impl_->documentHeight_ - vh);
        impl_->setViewportScrollY(std::clamp(
            impl_->viewportScrollbar_.updateDrag(y, impl_->documentHeight_, vh, m),
            0.0f, maxScroll));
        impl_->noteUserScroll(nullptr);
        impl_->uiDirty_ = true;
        impl_->input_.lastMouseX = x;
        impl_->input_.lastMouseY = y;
        return;
    }

    if (impl_->elementScrollbar_.isDragging() && impl_->input_.scrollbarDragTarget) {
        auto* elem = impl_->input_.scrollbarDragTarget.get();
        float dragY = impl_->input_.scrollbarDragSystemDoc
            ? y : y - static_cast<float>(contentTop());
        const float along = impl_->elementScrollbar_.dragHorizontal() ? x : dragY;
        if (dragElementScrollbar(elem, impl_->elementScrollbar_, along)) {
            if (impl_->input_.scrollbarDragSystemDoc) {
                if (impl_->input_.scrollbarDragSystemDoc->document)
                    impl_->input_.scrollbarDragSystemDoc->document->markDirty();
                impl_->systemPanels_->markDirty();
            } else {
                impl_->noteUserScroll(elem);
                impl_->dispatchScrollEvent(elem);
                impl_->markAppBaseDirty();
            }
        }
        impl_->uiDirty_ = true;
        impl_->input_.lastMouseX = x;
        impl_->input_.lastMouseY = y;
        return;
    }

    {
        float ct = static_cast<float>(contentTop());
        float vh = static_cast<float>(contentHeight());
        auto& vs = impl_->viewportScrollbar_.style();
        auto m = impl_->viewportScrollbar_.layout(
            static_cast<float>(impl_->viewportWidth_) - vs.width - vs.margin,
            ct, vh, impl_->userScrollHeight(), vh, impl_->scrollY_);
        bool wasHovered = impl_->viewportScrollbar_.isHovered();
        impl_->viewportScrollbar_.setHovered(impl_->viewportScrollbar_.thumbHitTest(x, y, m));
        if (wasHovered != impl_->viewportScrollbar_.isHovered()) impl_->uiDirty_ = true;
    }

    if (impl_->document_ && impl_->document_->documentElement()) {
        float cyEl = y - static_cast<float>(contentTop());
        ScrollbarMetrics em;
        dom::Element* hitElem = findElementScrollbarHit(
            impl_->document_->documentElement(), x, cyEl,
            0.0f, -impl_->scrollY_, impl_->elementScrollbar_, em);
        dom::Element* prevHovered = impl_->input_.scrollbarHoveredElement.get();
        if (hitElem && impl_->elementScrollbar_.thumbHitTest(x, cyEl, em)) {
            impl_->input_.scrollbarHoveredElement.assign(impl_->document_.get(), hitElem);
        } else {
            impl_->input_.scrollbarHoveredElement.reset();
        }
        if (prevHovered != impl_->input_.scrollbarHoveredElement.get()) impl_->uiDirty_ = true;
    }

    if (impl_->document_) {
        auto* activeEl = impl_->document_->activeElement();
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
            dom::setEditText(activeEl, buf);
            impl_->dispatchInputEvent(activeEl);
            impl_->uiDirty_ = true;
        }
    }

    if (impl_->document_ && !overlayActive) {
        dom::Element* target = hitTest(docX, docY);
        const dom::ElementHandle targetH(impl_->document_.get(), target);

        if (target && target->iframeDoc()) {
            impl_->iframeHandleMouseMove(target, docX, docY, xrel, yrel,
                                  currentModState());
            target = targetH.get();
        }

        const dom::ElementHandle prevHoverH(impl_->document_.get(), impl_->input_.hoveredElement.get());
        impl_->setAppHover(target, x, y, xrel, yrel);

        // Selection drags, reports and link hover (before the cursor, which
        // follows the link under the pointer).
        impl_->terminalMouseMove(targetH.get(), prevHoverH.get(), docX, docY);
        impl_->updateCursorFromHover(impl_->input_.hoveredElement.get());

        scene::HtmlNode* hnNode = nullptr;
        dom::Element* hnEl = nullptr;
        float hnPxX = 0.0f, hnPxY = 0.0f;
        // A drag begun on the page (a press not on an HtmlNode) stays the
        // page's: crossing a node on the way neither hovers it nor takes the
        // moves from the element that has the press.
        const bool pageDrag = impl_->input_.pressedButtons != 0 && !impl_->input_.htmlNodeMouseDownNode;
        dom::Element* liveTarget = targetH.get();
        bool hnHit = (liveTarget && !pageDrag && impl_->pickHtmlNodeUnderMouse(liveTarget, docX, docY,
                                                                    hnNode, hnEl, hnPxX, hnPxY));
        dom::Document* hnDoc = hnNode ? hnNode->document() : nullptr;
        const dom::ElementHandle hnElH(hnDoc, hnEl);
        dom::Element* prevHnEl = impl_->input_.hoveredHtmlElement.get();
        const dom::ElementHandle prevHnElH(prevHnEl ? prevHnEl->document() : nullptr, prevHnEl);
        if (hnEl != prevHnEl) {
            int mod = currentModState();
            if (dom::Element* p = prevHnElH.get()) {
                impl_->dispatchHtmlNodeMouseEvent("mouseout", p,
                                            hnPxX, hnPxY, -1, impl_->input_.pressedButtons,
                                            mod, xrel, yrel, /*bubbles=*/true,
                                            hnElH.get());
                if (dom::Element* p2 = prevHnElH.get()) {
                    impl_->dispatchHtmlNodeMouseEvent("mouseleave", p2,
                                                hnPxX, hnPxY, -1, impl_->input_.pressedButtons,
                                                mod, xrel, yrel, /*bubbles=*/false,
                                                hnElH.get());
                }
                if (auto* ph = impl_->input_.hoveredHtmlElement.get()) ph->markDirty();
            }
            if (dom::Element* cur = hnElH.get()) {
                impl_->dispatchHtmlNodeMouseEvent("mouseover", cur,
                                            hnPxX, hnPxY, -1, impl_->input_.pressedButtons,
                                            mod, xrel, yrel, /*bubbles=*/true,
                                            prevHnElH.get());
                if (dom::Element* cur2 = hnElH.get()) {
                    impl_->dispatchHtmlNodeMouseEvent("mouseenter", cur2,
                                                hnPxX, hnPxY, -1, impl_->input_.pressedButtons,
                                                mod, xrel, yrel, /*bubbles=*/false,
                                                prevHnElH.get());
                }
                if (dom::Element* cur3 = hnElH.get()) cur3->markDirty();
            }
            impl_->input_.hoveredHtmlElement.assign(hnDoc, hnElH.get());
            impl_->input_.hoveredHtmlNode = hnElH.get() ? hnNode : nullptr;
            impl_->uiDirty_ = true;
        }

        if (hnHit) {
            if (dom::Element* cur = hnElH.get()) {
                int mod = currentModState();
                impl_->dispatchHtmlNodeMouseEvent("mousemove", cur, hnPxX, hnPxY,
                                            -1, impl_->input_.pressedButtons, mod,
                                            xrel, yrel, /*bubbles=*/true);
            }
        } else if (dom::Element* curT = targetH.get()) {
            int mod = currentModState();
            dom::MouseEvent moveEvt("mousemove", true, true);
            populateMouseEvent(moveEvt, x, y, -1, impl_->input_.pressedButtons,
                              xrel, yrel, impl_->scrollY_, mod, static_cast<float>(contentTop()));
            applyMouseOffset(moveEvt, curT);
            impl_->dispatchPointerAlias("pointermove", curT, moveEvt);
            if (dom::Element* curT2 = targetH.get()) impl_->dispatchEvent(curT2, moveEvt);
        }

        impl_->input_.dragDrop.update(targetH.get(), x, y, impl_->input_.pressedButtons);
        if (impl_->input_.dragDrop.takeStarted()) beginNativeDrag();
    }

    impl_->input_.lastMouseX = x;
    impl_->input_.lastMouseY = y;
    if (impl_->displayMode_ == DisplayMode::Drm) impl_->input_.cursorVisible = true;
}

scene::SceneGraph* Engine::Impl::sceneGraphForElement(const dom::Element* el) const {
    if (!el) return nullptr;
    for (auto& sg : sceneGraphs_) {
        if (sg.element == el && sg.graph) return sg.graph.get();
    }
    return nullptr;
}

bool Engine::Impl::elementAbsoluteOrigin(dom::Element* el, float& outX, float& outY) const {
    if (!el) return false;
    dom::AbsolutePoint p = dom::absoluteContentOrigin(el);
    outX = p.x;
    outY = p.y;
    return true;
}

void Engine::Impl::materializeSceneHtml() {
    auto* surfaces = dynamic_cast<render::SurfaceRenderer*>(renderer_.get());
    if (!surfaces || sceneGraphs_.empty()) return;
    // Their documents match :hover against the node element under the
    // pointer; the page's own target is put back after.
    layout::ElementRefAdapter::setHoveredElement(input_.hoveredHtmlElement.get());
    for (auto& sg : sceneGraphs_)
        if (sg.graph) sg.graph->materializeHtmlNodes(surfaces, deviceScale_.render);
    layout::ElementRefAdapter::setHoveredElement(input_.hoveredElement.get());
}

bool Engine::Impl::pickHtmlNodeUnderMouse(dom::Element* canvasEl, float docX, float docY,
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
        auto* hitEl = layout::hitElement(layoutNode, pick.localPxX, pick.localPxY, 0.0f, renderer_.get());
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

void Engine::Impl::dispatchHtmlNodeMouseEvent(const std::string& type,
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

    const dom::ElementHandle targetH(target->document(), target);
    const char* pointerType = (type == "mousedown") ? "pointerdown"
                            : (type == "mouseup")   ? "pointerup"
                            : (type == "mousemove") ? "pointermove"
                            : nullptr;
    if (pointerType) dispatchPointerAlias(pointerType, target, evt);

    if (dom::Element* live = targetH.get()) dispatchEvent(live, evt);
}

} // namespace bro::engine
