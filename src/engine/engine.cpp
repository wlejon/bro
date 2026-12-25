#include "layout/svg_hit.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/audio_acoustics.h"
#include "engine/caret_moves.h"
#include "engine/input_common.h"
#include "engine/audio_output.h"
#include "engine/audio_timeline.h"
#include "engine/audio_emitter_manager.h"
#include "engine/inspector.h"
#include "engine/inspector_highlight.h"
#include "engine/key_mapping.h"
#include "layout/box.h"
#include "layout/el_video.h"
#include "video/video_pipeline.h"
#include "layout/layout_node_adapter.h"
#include "layout/pseudo_style.h"
#include "layout/top_layer_hit.h"
#include "engine/overflow.h"
#include "engine/replaced_elements.h"
#include "engine/touch_input.h"
#include "engine/viewer_style.h"
#include "dom/element_geometry.h"

#include <filesystem>
#include <fstream>

#include "dom/event_dispatch.h"
#include "platform/window.h"
#include "platform/event_loop.h"
#include "render/renderer.h"
#include "render/raster_renderer.h"
#include "render/recording_renderer.h"

#include "audio_inference/audio_inference.h"
#include "engine/scene_audio_sync.h"
#include "scene/scene_graph.h"
#include <broaudio/engine.h>
#include "canvas/canvas_scene.h"
#include "webgl/webgl2_context.h"
#include "dom/document.h"
#include "dom/composed_path.h"
#include "dom/element.h"
#include "dom/node.h"
#include "dom/event.h"
#include "dom/shadow_root.h"
#include "dom/range.h"
#include "dom/selection.h"
#include "layout/selection_geometry.h"

#include <cstring>
#include "layout/draw_traversal.h"
#include "layout/element_ref_adapter.h"
#include "layout/shaped_text_metrics.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/el_select.h"
#include "layout/el_svg.h"
#include "engine/default_styles.h"
#include "util/interrupt.h"
#include "util/log.h"
#include "util/time.h"


#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <functional>
#include <string>
#include <thread>
#include <unordered_map>

namespace bro::engine {

using bromath::cfromColor8;

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------






// ---------------------------------------------------------------------------
// bro.time — global pause + timescale
// ---------------------------------------------------------------------------

void Engine::setTimePaused(bool paused)
{
    if (impl_->clock_.paused() == paused) return;
    impl_->clock_.setPaused(paused);
    paused = impl_->clock_.halted();   // (or the viewer's pause holds it)
    // Suspend/resume audio output with the clock. broaudio's master pause is
    // a transport freeze (silence out, engine clock stops), not a mute — so
    // scheduled notes/clips resume exactly in place. Timescale is deliberately
    // NOT forwarded: audio always renders at real rate (no pitch shift).
    if (impl_->audioEngine_) impl_->audioEngine_->setMasterPaused(paused);
}


// ---------------------------------------------------------------------------
// Resize
// ---------------------------------------------------------------------------


// Input handling methods (handleMouse*, handleKey*, handleTextInput,
// handleWheel, advanceFocus, dispatchInputEvent) are in the input_*.cpp files.


dom::Element* Engine::hitTest(float x, float y) {
    // x, y are already in document space (scroll-adjusted by callers)
    if (!impl_->document_ || !impl_->document_->documentElement())
        return impl_->document_ ? impl_->document_->body() : nullptr;

    auto* root = impl_->document_->layoutRoot();
    if (!root) return impl_->document_->body();
    // The top layer first: a modal dialog, and everything outside it inert.
    if (auto top = layout::hitTestTopLayer(impl_->document_.get(), root, x, y, impl_->scrollY_, impl_->renderer_.get()); top.handled)
        return top.element;
    // A fixed box against the viewport is found where it paints, the
    // viewport scroll added back (x, y already carry it).
    auto* node = htmlayout::layout::hitTest(root, x, y, 0.0f, impl_->scrollY_);
    auto* hit = layout::hitElement(node, x, y, 0.0f, impl_->renderer_.get());
    // The <html> element fills the viewport — stray clicks outside any
    // laid-out content should still resolve to the document element.
    if (!hit) return impl_->document_->documentElement();
    return hit;
}

// ---------------------------------------------------------------------------
// Event dispatch
// ---------------------------------------------------------------------------

void Engine::Impl::dispatchEvent(dom::Element* target, dom::Event& event) {
    if (!target) return;
    dom::dispatchDomEvent(target, event);
}

// The public halves of the same thing. Separate names rather than a public
// dispatchEvent because the private one is the input pipeline's spelling and
// is called from a dozen places inside the engine; a host reaching in gets a
// name that says which target kind it means.
void Engine::dispatchElementEvent(dom::Element* target, dom::Event& event) {
    if (!target) return;
    dom::dispatchDomEvent(target, event);
}

void Engine::dispatchWindowEvent(dom::Event& event) {
    if (!impl_->document_) return;
    dom::dispatchWindowEvent(impl_->document_.get(), event);
}

void Engine::requestTopLayerClose(dom::Document* doc) {
    if (!doc || !impl_->topLayerCloseRequest_) return;
    if (impl_->hostBridge().askCloseWatchers(doc, /*aheadOfTopLayer=*/true)) return;
    // A copy: the handler closes the entry (and runs page code) as it goes.
    std::vector<dom::Element*> order;
    for (const auto& e : doc->topLayer()) order.push_back(e.element);
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        if (!doc->isInTopLayer(*it)) continue;
        if (impl_->topLayerCloseRequest_(*it)) return;
    }
    if (impl_->hostBridge().askCloseWatchers(doc, /*aheadOfTopLayer=*/false)) return;
    // The document element shown fullscreen is in no top layer.
    if (dom::Element* el = doc->fullscreenElement()) impl_->topLayerCloseRequest_(el);
}

dom::Element* Engine::pointerCaptureFor(int pointerId) const {
    auto it = impl_->input_.pointerCaptures.find(pointerId);
    return it == impl_->input_.pointerCaptures.end() ? nullptr : it->second.get();
}

void Engine::Impl::describePointer(dom::MouseEvent& pe) {
    using platform::PointerSample;
    const auto pointOf = [](const PointerSample& s) {
        dom::PointerPoint p;
        p.pressure = s.pressure;
        p.tangentialPressure = s.tangentialPressure;
        p.tiltX = s.tiltX;
        p.tiltY = s.tiltY;
        p.twist = s.twist;
        return p;
    };
    const PointerSample& now = input_.pointerNow;
    if (now.device == PointerSample::Device::Pen) {
        pe.setPointerType("pen");
        dom::PointerPoint p = pointOf(now);
        if (pe.buttons() == 0) p.pressure = 0.0;  // hovering, or just lifted
        pe.setPointerPoint(p);
        // An eraser's contact is a button of its own, the sixth.
        if (now.eraser && (pe.buttons() & 1)) pe.setButtons((pe.buttons() & ~1) | 32);
        if (now.eraser && pe.button() == 0 && (pe.type() == "pointerdown" || pe.type() == "pointerup"))
            pe.setButton(5);
    }
    if (pe.type() != "pointermove" || input_.pointerSamples.empty()) return;
    // Placed from the event's own position, which may be a panel's.
    const PointerSample& last = input_.pointerSamples.back();
    dom::PointerPoint here = pointOf(last);
    here.clientX = pe.clientX();
    here.clientY = pe.clientY();
    pe.setPredictedPoints(input_.pointerTrack.predict(here));
    if (input_.pointerSamples.size() < 2) return;
    std::vector<dom::PointerPoint> points;
    points.reserve(input_.pointerSamples.size());
    for (const PointerSample& s : input_.pointerSamples) {
        dom::PointerPoint p = pointOf(s);
        p.clientX = pe.clientX() + (s.x - last.x);
        p.clientY = pe.clientY() + (s.y - last.y);
        points.push_back(p);
    }
    pe.setCoalescedPoints(std::move(points));
}

void Engine::notePointerSamples(const std::vector<platform::PointerSample>& samples) {
    if (samples.empty()) return;
    EngineInputState& in = impl_->input_;
    // Reports no event followed (the system took the gesture) go with the
    // change of device, or when there are too many to be one move's.
    if (samples.back().device != in.pointerNow.device) {
        in.pointerSamples.clear();
        in.pointerTrack.clear();
    } else if (in.pointerSamples.size() > 1024) {
        in.pointerSamples.clear();
    }
    in.pointerNow = samples.back();
    in.pointerSamples.insert(in.pointerSamples.end(), samples.begin(), samples.end());
    for (const platform::PointerSample& s : samples) in.pointerTrack.add(s.time, s.x, s.y);
}

void Engine::pointerSamplesTold() { impl_->input_.pointerSamples.clear(); }

void Engine::Impl::dispatchPointerAlias(const char* type, dom::Element* target,
                                  const dom::MouseEvent& src, const dom::Document* doc) {
    // The pointer goes down with its first button and up with its last: one
    // pressed or let go beside another is a pointermove that names it.
    const int others = src.buttons() & ~domButtonMask(src.button());
    if (others && (std::strcmp(type, "pointerdown") == 0 || std::strcmp(type, "pointerup") == 0)) type = "pointermove";
    // Pointer capture: pointermove/pointerup/pointercancel retarget to the
    // captured element — the web's drag idiom, so the element that captured
    // on pointerdown keeps seeing the gesture wherever the cursor goes.
    // pointerdown never retargets (capture is taken during it, not before),
    // and cross-document targets (3D HtmlNode inner docs) are left alone —
    // their events carry panel-local coordinates, not app-document ones.
    // `doc` is the document of the window the pointer is in, whose element
    // may hold it with nothing of the page under it.
    // This is the MOUSE pointer's alias path (pointerId 1); touch contacts
    // route through TouchInput (touch_input.h) with their own ids.
    const bool isDown = std::strcmp(type, "pointerdown") == 0;
    dom::Element* captured = isDown ? nullptr : engine_.pointerCaptureFor(kMousePointerId);
    if (captured && captured->document() != (target ? target->document() : doc ? doc : document_.get())) {
        captured = nullptr;
    }
    // Self-heal: a buttons-free pointermove while captured means the release
    // never reached us (e.g. swallowed by a native dialog) — end the capture
    // rather than dragging forever.
    if (captured && !isDown && src.buttons() == 0 &&
        std::strcmp(type, "pointermove") == 0) {
        engine_.releasePointerCapture(captured, kMousePointerId);
        captured = nullptr;
    }
    if (captured) target = captured;
    if (!target) return;
    // Clone the already-populated mouse event under the pointer type. Handlers
    // read the shared MouseEvent fields; populateJsEvent() adds pointerId etc.
    // when the type begins with "pointer". Pointer events bubble and cancel
    // like their mouse analogs.
    dom::MouseEvent pe(type, /*bubbles=*/true, /*cancelable=*/true);
    pe.setIsTrusted(true);
    pe.setClientX(src.clientX());     pe.setClientY(src.clientY());
    pe.setScreenX(src.screenX());     pe.setScreenY(src.screenY());
    pe.setPageX(src.pageX());         pe.setPageY(src.pageY());
    pe.setOffsetX(src.offsetX());     pe.setOffsetY(src.offsetY());
    pe.setMovementX(src.movementX()); pe.setMovementY(src.movementY());
    pe.setButton(src.button());       pe.setButtons(src.buttons());
    pe.setCtrlKey(src.ctrlKey());     pe.setShiftKey(src.shiftKey());
    pe.setAltKey(src.altKey());       pe.setMetaKey(src.metaKey());
    // pointerId/isPrimary keep their MouseEvent defaults (1, primary); a pen
    // drives the mouse, with its own type, pressure and tilt.
    describePointer(pe);
    // offsetX/Y in `src` are relative to the hit target — recompute against
    // the element actually receiving the event.
    if (captured) applyMouseOffset(pe, captured);
    dom::dispatchDomEvent(target, pe);
    // Implicit release (spec): the pointerup/pointercancel that ends the
    // gesture also ends the capture.
    auto capIt = input_.pointerCaptures.find(kMousePointerId);
    if (!isDown && capIt != input_.pointerCaptures.end() && capIt->second.held() &&
        (std::strcmp(type, "pointerup") == 0 ||
         std::strcmp(type, "pointercancel") == 0)) {
        engine_.releasePointerCapture(capIt->second.get(), kMousePointerId);
    }
}

bool Engine::setPointerCapture(dom::Element* target, int pointerId) {
    // Validate the JS-supplied element against the document of a window, the
    // app's or one of bro.window.open()'s (same soundness policy as
    // requestPointerLock).
    if (!target) return false;
    dom::Document* doc = impl_->document_ && impl_->document_->isNodeLive(target) ? impl_->document_.get() : nullptr;
    const TouchInput* touch = impl_->touch_.get();
    if (!doc) {
        for (const auto& h : impl_->windowHosts_->all()) {
            if (!h->document || !h->document->isNodeLive(target)) continue;
            doc = h->document.get();
            touch = h->touch.get();
            break;
        }
    }
    if (!doc) return false;
    // A touch pointerId must name a live contact; the mouse pointer (id 1)
    // is always live. Unknown ids are a silent no-op (the web throws
    // NotFoundError; bro's binding layer stays exception-free here).
    if (pointerId != kMousePointerId && !(touch && touch->hasPointer(pointerId))) return false;
    auto& handle = impl_->input_.pointerCaptures[pointerId];
    if (handle.get() == target) return true;
    handle.assign(doc, target);
    dom::Event evt("gotpointercapture", /*bubbles=*/true, /*cancelable=*/false);
    evt.setIsTrusted(true);
    impl_->dispatchEvent(target, evt);
    return true;
}

void Engine::releasePointerCapture(dom::Element* target, int pointerId) {
    auto it = impl_->input_.pointerCaptures.find(pointerId);
    if (it == impl_->input_.pointerCaptures.end() || !it->second.held()) return;
    dom::Element* cur = it->second.get();
    // Only the holder may release; a stale (freed) holder always releases.
    if (cur && target != cur) return;
    impl_->input_.pointerCaptures.erase(it);
    if (cur) {
        dom::Event evt("lostpointercapture", /*bubbles=*/true,
                       /*cancelable=*/false);
        evt.setIsTrusted(true);
        impl_->dispatchEvent(cur, evt);
    }
}

bool Engine::hasPointerCapture(const dom::Element* target, int pointerId) const {
    if (!target) return false;
    return pointerCaptureFor(pointerId) == target;
}

// Pump any pending HTMLMediaElement events (loadedmetadata, timeupdate,
// ended) on each ElVideo in the document's composed tree, in document order.
// The document keeps the elements with one (Document::videoElements), so a
// frame does not walk every element to find the few videos. Called from the
// main thread; ElVideo::draw() runs on the raster thread.
static void pumpDocumentVideos(dom::Document* doc, bool& anyPlaying,
                               bool advancePicture, bool advanceClock) {
    dom::Element* root = doc->documentElement();
    if (!root || doc->videoElements().empty()) return;
    struct Found { std::vector<uint32_t> path; dom::Element* el; };
    std::vector<Found> found;
    std::vector<dom::Element*> stale, chain;
    for (dom::Element* el : doc->videoElements()) {
        if (!doc->ownsNode(el) || el->document() != doc || !el->videoControl()) {
            stale.push_back(el);
            continue;
        }
        Found f{{}, el};
        // One out of the document (`new Audio(url)`) plays as any other, after those in it.
        if (!dom::composedPathFrom(root, el, chain, f.path)) f.path = {UINT32_MAX};
        found.push_back(std::move(f));
    }
    for (dom::Element* el : stale) doc->noteVideoElement(el, false);
    std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.path < b.path; });
    for (const Found& f : found) {
        // An event handler before it may have freed it, taken its control or
        // taken it out of the document.
        if (!doc->ownsNode(f.el)) continue;
        auto* v = f.el->videoControl();
        if (!v) continue;
        std::vector<uint32_t> path;
        const bool here = dom::composedPathFrom(root, f.el, chain, path);
        if (v->inDocument && !here && v->isPlaying()) {
            // Taken out of the document, it stops.
            v->inDocument = false;
            v->pause();
            dom::Event evt("pause", false, false);
            evt.setIsTrusted(true);
            dom::dispatchDomEvent(f.el, evt);
            continue;
        }
        v->inDocument = here;
        const bool landing = v->isLanding();
        if (v->isPlaying() || landing) {
            if (advancePicture) {
                v->advancePipeline();
            } else if (auto* p = v->pipeline(); p && advanceClock && p->hasVideo()) {
                // Whether or not it is painted (one a script made to draw on a
                // canvas never is), it moves with its clock. Waits for nothing.
                auto lock = p->lockCaller();
                p->advance();
            }
        }
        // One that is paused may still be waiting for its first picture, or for
        // the one it was sent to. Redrawn as a playing one is. One that plays is
        // redrawn whatever its events do: the picture just taken may be its last,
        // which ends and pauses it.
        if (v->takeFirstPicture() || landing || v->isPlaying()) anyPlaying = true;
        v->pumpEvents(advanceClock);
        if (v->isPlaying()) anyPlaying = true;
    }
}
void Engine::Impl::pumpVideoEvents() {
    // The engine's initial layout flush runs BEFORE user script, so
    // dispatching loadedmetadata / timeupdate there would drop events on
    // the floor (no listeners registered yet). Wait until the user code
    // has had a chance to run — the windowed main loop and any JS-driven
    // flush() set this flag before pumping.
    if (!mediaEventsArmed_) return;
    if (!document_) return;
    bool anyPlaying = false;
    // Headless has no raster thread and only renders when a script asks for a
    // screenshot, so ElVideo::draw() — which is what normally pulls the
    // pipeline forward — may never run. Drive it from here instead: a playing
    // <video> then advances across flush() the way the documentation has
    // always said it does, and there is no concurrent reader to race.
    //
    // Except inside an advanceTime step once the step has moved media to its
    // instant (`mediaHeldForStep_`): the rest of that step — its rAF, a flush()
    // a callback makes, the step's own closing flush — is one frame and reads
    // one position, as the windowed frame's callbacks do. Events still pump.
    const bool hold = mediaHeldForStep_;
    // Headless frames run through the windowed pipeline (runPipelineFrames)
    // have the raster thread drawing the video, as a window does.
    const bool advanceHere = (displayMode_ == DisplayMode::Headless) && !headless_.pipeline && !hold;
    pumpDocumentVideos(document_.get(), anyPlaying, advanceHere, !hold);
    // Playing <video> elements don't mutate the DOM, so nothing else would
    // mark the document dirty. Force a re-raster each frame while any video
    // is advancing so ElVideo::draw() keeps calling pipeline_->advance() and
    // presenting new frames.
    if (anyPlaying) {
        // Paint-dirty: a playing video changes pixels, never geometry, so it
        // must not drag the document through a layout pass on every frame.
        document_->markPaintDirty();
        // markDirty alone isn't enough in the windowed main loop: if no
        // layout pass runs this frame, nothing sets uiDirty_ so the
        // raster signal path is skipped. Set uiDirty_ directly so the
        // "no layout this frame" branch at engine.cpp still signals raster.
        uiDirty_ = true;
    }
}

// Is this node inside a subtree marked contenteditable? Walks up the DOM
// to find the nearest ancestor element with a contenteditable attribute.
// Treats contenteditable="false" as explicitly *not* editable (matches spec).
// The nearest Element ancestor (or the node itself if already an Element) —
// used to look up the CSS transform chain that applies to a Range endpoint,
// since htmlayout's selection/caret geometry (below) is transform-unaware.
static bro::dom::Element* nearestElementAncestor(bro::dom::Node* node) {
    for (bro::dom::Node* n = node; n; n = n->parentNode()) {
        if (n->nodeType() == bro::dom::NodeType::Element)
            return static_cast<bro::dom::Element*>(n);
    }
    return nullptr;
}

static bool inContenteditableHost(bro::dom::Node* node) {
    for (bro::dom::Node* n = node; n; n = n->parentNode()) {
        if (n->nodeType() != bro::dom::NodeType::Element) continue;
        auto* el = static_cast<bro::dom::Element*>(n);
        if (!el->hasAttribute("contenteditable")) continue;
        const std::string& v = el->getAttribute("contenteditable");
        if (v == "false") return false;
        return true;
    }
    return false;
}

float Engine::docContentOffsetY() const {
    return static_cast<float>(contentTop()) - impl_->scrollY_;
}

Engine::ContentInsets Engine::contentInsets() const {
    ContentInsets c;
    // Headless is deliberately NOT special-cased: the menu bar is opt-in
    // (bro.menu.show()), so an app that shows one gets the same reserved
    // inset in every display mode. Suppressing it headless made headless
    // rendering diverge from windowed and hid inset-dependent compositing
    // bugs from the entire headless test surface.
    c.top = impl_->menuBar_.visible ? impl_->menuBar_.height : 0;
    if (impl_->inspector_->visible()) {
        if (impl_->inspector_->dock() == InspectorDock::Right) {
            c.right = impl_->inspector_->width();
        } else {
            c.bottom = impl_->inspector_->height();
        }
    }
    return c;
}

void Engine::Impl::updateSelectionSnapshot() {
    input_.selectionSnapshot.rects.clear();
    input_.selectionSnapshot.hasCaret = false;
    input_.selectionSnapshot.compUnderlines.clear();
    // Default: translucent accent blue (#3377ff at 1/3 alpha), legible because
    // the highlight paints OVER the glyphs.
    input_.selectionSnapshot.highlight = bromath::cfromColor8({0x33, 0x77, 0xff, 0x55});
    if (!document_ || !textMetrics_) return;

    // Contenteditable IME preedit: a thin underline segment per line the
    // composition range covers — the same visual cue the controls draw under
    // their preedit, in the composition host's text color. Computed before
    // the Selection logic below (it does not depend on the live range: the
    // preedit's provisional splice IS the range's neighborhood, and the
    // collapsed-caret path underneath still paints the composition cursor).
    if (input_.editComp.active) {
        auto* tn = editableCompositionTarget();   // drops a stale composition
        if (tn && input_.editComp.length > 0) {
            auto rects = layout::getSelectionRects(
                document_.get(), tn, input_.editComp.start,
                tn, input_.editComp.start + input_.editComp.length, *textMetrics_);
            auto* ctxEl = nearestElementAncestor(tn);
            input_.selectionSnapshot.compColor = bromath::Color{0.0f, 0.0f, 0.0f, 1.0f};
            if (auto* host = input_.editComp.host.get()) {
                auto& style = host->computedStyle();
                auto cIt = style.find("color");
                bromath::Color parsed;
                if (cIt != style.end() && !cIt->second.empty() &&
                    layout::DrawTraversal::tryParseColor(cIt->second, parsed)) {
                    input_.selectionSnapshot.compColor = parsed;
                }
            }
            for (const auto& r : rects) {
                // Same transform-unaware-geometry projection as the
                // selection rects below.
                auto pr = ctxEl ? dom::projectRectThroughAncestors(
                                      ctxEl, r.x, r.y, r.width, r.height)
                                : dom::AbsoluteRect{r.x, r.y, r.width, r.height};
                // 1px line hugging the bottom of the line box (glyphs sit on
                // the baseline above it — reads as the IME underline).
                input_.selectionSnapshot.compUnderlines.push_back(
                    {pr.x, pr.y + pr.height - 2.0f, pr.width, 1.0f});
            }
        }
    }
    auto* sel = document_->selection();
    if (!sel || sel->rangeCount() == 0) return;
    const auto* range = sel->getRangeAt(0);
    if (!range) return;
    // Validate the Range endpoints are still live. A hit-test textnode can
    // be orphaned or freed via a path that bypasses freeNode (or slips past
    // the onNodeDestroyed safety net), leaving the Range with a dangling
    // pointer. Dereferencing it in getSelectionRects / inContenteditableHost
    // crashes. If either endpoint is stale, clear the selection and bail.
    if (!document_->ownsNode(range->startContainer()) ||
        !document_->ownsNode(range->endContainer())) {
        sel->removeAllRanges();
        return;
    }

    if (!sel->isCollapsed()) {
        auto rects = layout::getSelectionRects(document_.get(),
                                               range->startContainer(),
                                               range->startOffset(),
                                               range->endContainer(),
                                               range->endOffset(),
                                               *textMetrics_);
        // getSelectionRects returns transform-unaware document-space rects
        // (htmlayout has no notion of CSS transform). Project through the
        // ancestor chain of the selection's start — the common-case approx.
        // (a selection normally stays within one transformed subtree, e.g.
        // one panned/zoomed node-forge card) — or the highlight renders at
        // its raw pre-transform position while the selected text itself
        // paints correctly transformed, same symptom as the dropdown/
        // slider/canvas-layer bugs already fixed this session.
        auto* ctxEl = nearestElementAncestor(range->startContainer());
        // ::selection background-color, scoped to the element at the selection
        // start (the common case is a selection within one styled subtree).
        // The overlay paints over the glyphs, so a fully opaque author color
        // would hide the text it highlights — cap the alpha at 0.5.
        if (ctxEl) {
            auto selStyle = layout::resolveStyledPseudo(ctxEl, "selection");
            bromath::Color bg;
            if (!selStyle.empty() &&
                layout::pseudoColor(selStyle, "background-color", bg) &&
                bg.a > 0.0f) {
                if (bg.a > 0.5f) bg.a = 0.5f;
                input_.selectionSnapshot.highlight = bg;
            }
        }
        input_.selectionSnapshot.rects.reserve(rects.size());
        for (const auto& r : rects) {
            auto pr = ctxEl ? dom::projectRectThroughAncestors(ctxEl, r.x, r.y, r.width, r.height)
                             : dom::AbsoluteRect{r.x, r.y, r.width, r.height};
            input_.selectionSnapshot.rects.push_back({pr.x, pr.y, pr.width, pr.height});
        }
        return;
    }

    // Collapsed selection inside a contenteditable host: compute caret rect.
    // Bro's inputs/textareas manage their own carets; the DOM Selection caret
    // only shows outside form fields.
    if (!inContenteditableHost(range->startContainer())) return;
    edit::CaretBox box;
    if (!edit::caretBox(document_.get(), *textMetrics_, editableHostOf(range->startContainer()),
                        {range->startContainer(), range->startOffset()}, box)) return;
    // Same transform-unaware-geometry caveat as the selection rects above.
    const auto pr = dom::projectRectThroughAncestors(box.in, box.x, box.y, 0.0f, box.height);
    // In the text's colour, or the caret-color given.
    input_.selectionSnapshot.caretColor = bromath::Color{0.0f, 0.0f, 0.0f, 1.0f};
    for (const char* property : {"color", "caret-color"}) {
        const auto it = box.in->computedStyle().find(property);
        if (it != box.in->computedStyle().end() && !it->second.empty() && it->second != "auto" && it->second != "currentcolor")
            input_.selectionSnapshot.caretColor = layout::DrawTraversal::parseColor(it->second);
    }
    input_.selectionSnapshot.hasCaret = true;
    input_.selectionSnapshot.caretX = pr.x;
    input_.selectionSnapshot.caretY = pr.y;
    input_.selectionSnapshot.caretHeight = pr.height;
}

void Engine::Impl::drawSelectionHighlight(render::Renderer* renderer, float docOffsetY) {
    if (!renderer) return;
    // Fill resolved in updateSelectionSnapshot (::selection background-color,
    // or the translucent accent default). NOTE: bromath::Color is float 0-1 —
    // the old hardcoded {0x33, 0x77, 0xff, 0x55} int literals saturated every
    // channel to 1.0 and painted the highlight as OPAQUE WHITE over the text.
    for (const auto& r : input_.selectionSnapshot.rects) {
        renderer->fillRect(r.x, r.y + docOffsetY, r.w, r.h,
                           input_.selectionSnapshot.highlight);
    }
    if (input_.selectionSnapshot.hasCaret) {
        renderer->fillRect(input_.selectionSnapshot.caretX,
                           input_.selectionSnapshot.caretY + docOffsetY,
                           1.5f, input_.selectionSnapshot.caretHeight, input_.selectionSnapshot.caretColor);
    }
    // Contenteditable IME preedit underline (see updateSelectionSnapshot).
    for (const auto& r : input_.selectionSnapshot.compUnderlines) {
        renderer->fillRect(r.x, r.y + docOffsetY, r.w, r.h,
                           input_.selectionSnapshot.compColor);
    }
}

void Engine::Impl::drawWithElementScrollbars(layout::DrawTraversal& traversal, render::Renderer* renderer,
                                       dom::Element* root, float offsetX, float offsetY, float scale,
                                       ScrollLayerSet* layers, render::RecordingRenderer* recorder,
                                       const std::function<void()>& draw) {
    if (!renderer || !root || !root->document()) {
        draw();
        return;
    }
    dom::Document* doc = root->document();
    const bool preferDark = doc->mediaContext().colorScheme == "dark";
    auto displayNone = [](const dom::Element* el) {
        const auto& style = el->computedStyle();
        auto it = style.find("display");
        return it != style.end() && it->second == "none";
    };

    // Only a scroll container can show a bar, and the document keeps those
    // (Document::scrollContainers): each one rendered under `root` is placed
    // by its chain of composed ancestors and drawn in document order, as a
    // walk of the whole tree would (which cost a 10,000-element document
    // most of a record).
    struct Bars {
        std::vector<uint32_t> path;  // composed child indexes from `root`
        dom::Element* elem;
        float x, y;                  // its content box, in draw space
        bool nested = false;         // inside another scroll container
    };
    const auto& containers = doc->scrollContainers();
    std::vector<Bars> found;
    std::vector<dom::Element*> stale;
    std::vector<dom::Element*> chain;
    for (dom::Element* el : doc->scrollContainers()) {
        if (!doc->ownsNode(el) || el->document() != doc) {
            stale.push_back(el);
            continue;
        }
        Bars b{{}, el, offsetX, offsetY};
        if (!dom::composedPathFrom(root, el, chain, b.path)) continue;
        if (std::any_of(chain.begin(), chain.end(), displayNone)) continue;
        // A scroll layer with a scroller under it: these bars are painted
        // where its scroll puts them, so a scroll of it records the page.
        if (layers)
            for (size_t i = 1; i < chain.size(); ++i) layers->setHasNestedScroller(chain[i]->nodeId());
        for (size_t i = chain.size() - 1; i > 0; --i) {
            if (chain[i] != root && chain[i] != doc->documentElement() && chain[i] != doc->body() &&
                containers.count(chain[i]))
                b.nested = true;
            const auto& pbox = chain[i]->layoutBox();
            b.x += pbox.contentRect.x - dom::clampedScrollLeftOf(chain[i]);
            b.y += pbox.contentRect.y - dom::clampedScrollTopOf(chain[i]);
        }
        b.x += el->layoutBox().contentRect.x;
        b.y += el->layoutBox().contentRect.y;
        found.push_back(std::move(b));
    }
    for (dom::Element* el : stale) doc->forgetScrollContainer(el);
    std::sort(found.begin(), found.end(), [](const Bars& a, const Bars& b) { return a.path < b.path; });

    auto paint = [&](const Bars& b) {
        // Both bars (right edge, bottom edge) by the same rules; the offsets
        // are clamped like the draw traversal clamps, since an offset past the
        // end would otherwise put the thumb outside its track. The thumb
        // starts on a whole device pixel, where the compositor puts one it
        // moves.
        ElementScrollbarLayout bars = layoutElementScrollbars(b.elem, b.x, b.y, elementScrollbar_);
        if (!bars.v.visible && !bars.h.visible) return;
        Scrollbar::snapThumb(bars.v, scale);
        Scrollbar::snapThumb(bars.h, scale);
        const auto colors = Scrollbar::colorsFor(b.elem->computedStyle(), preferDark);
        const uint32_t id = b.elem->nodeId();
        if (!layers || !recorder || !layers->placed(id)) {
            if (bars.v.visible) elementScrollbar_.draw(renderer, bars.v, colors);
            if (bars.h.visible) elementScrollbar_.draw(renderer, bars.h, colors);
            return;
        }
        // Its scroll range and thumb travel as Scrollbar::layout has them.
        const auto& lbox = b.elem->layoutBox();
        for (int a = 0; a < 2; ++a) {
            const ScrollbarMetrics& m = a == 0 ? bars.v : bars.h;
            if (!m.visible) continue;
            elementScrollbar_.drawTrack(renderer, m, colors);
            const float view = a == 0 ? lbox.contentRect.height : lbox.contentRect.width;
            const float content = view + (a == 0 ? dom::maxScrollTopOf(b.elem) : dom::maxScrollLeftOf(b.elem));
            const float thumbRange = a == 0 ? m.trackH - m.thumbH : m.trackW - m.thumbW;
            layers->setThumb(id, a, m.thumbW, m.thumbH, a == 0 ? m.thumbX : m.thumbY, content - view, thumbRange,
                             elementScrollbar_.thumbColor(colors));
            // The compositor's thumb: a layer break over its track, its quad the thumb at scroll 0.
            render::LayerQuad quad;
            quad.x = a == 0 ? m.thumbX : m.trackX;
            quad.y = a == 0 ? m.trackY : m.thumbY;
            quad.w = m.thumbW;
            quad.h = m.thumbH;
            recorder->recordLayerBreak(
                render::ScrollLayerSource{id, layers->scrollLayerPass(),
                                          a == 0 ? render::ScrollLayerSource::ThumbV : render::ScrollLayerSource::ThumbH},
                quad);
        }
    };

    // Each where the walk puts its scroller; then the ones it did not reach.
    // One inside another scroll container is left to the end: the walk would
    // draw it on the page, where the outer one's scroll layer (when it is
    // one) covers it.
    std::unordered_map<const dom::Element*, size_t> index;
    std::vector<dom::Element*> order;
    order.reserve(found.size());
    for (size_t i = 0; i < found.size(); ++i) {
        if (found[i].nested) continue;
        index[found[i].elem] = i;
        order.push_back(found[i].elem);
    }
    std::vector<bool> drawn(found.size(), false);
    traversal.setScrollbarPainter(std::move(order), [&](dom::Element* e) {
        auto it = index.find(e);
        if (it == index.end() || drawn[it->second]) return;
        drawn[it->second] = true;
        paint(found[it->second]);
    });
    draw();
    traversal.setScrollbarPainter({}, nullptr);
    for (size_t i = 0; i < found.size(); ++i)
        if (!drawn[i]) paint(found[i]);
}


// ---------------------------------------------------------------------------
// Replaced element control initialization
// ---------------------------------------------------------------------------

void Engine::Impl::ensureReplacedElements(dom::Element* elem) {
    const auto run = [&] {
        bro::engine::ensureReplacedElements(elem, renderer_.get(), engine_.audioEngineSource());
    };
    // What a hosted document's elements load is asked of its own grants.
    dom::Document* const doc = elem ? elem->document() : nullptr;
    if (doc && doc != document_.get() && hostBridge().isWebHostGlobalsInstalled())
        hostBridge().runAsDocument(engine_, doc, run);
    else
        run();
}

// ---------------------------------------------------------------------------
// Subsystems made on first use. A page pays for audio, audio inference,
// networking and Steam only once it asks for them: each is a thread or
// several, and the audio device besides.
// ---------------------------------------------------------------------------

broaudio::Engine* Engine::audioEngine() {
    if (!impl_->audioEngine_ && !impl_->shutdownDone_) {
        if (impl_->audioWarm_.valid()) {
            // Opened on a thread while the GPU came up (beginAudioWarmup).
            impl_->audioEngine_ = impl_->audioWarm_.get();
        } else {
            impl_->audioEngine_ = std::make_unique<broaudio::Engine>();
            if (impl_->displayMode_ == DisplayMode::Windowed || impl_->audioStartup_.realAudio) {
                // The app's identity names its streams in the system mixer (the
                // PipeWire node), as it names the window.
                if (!impl_->audioEngine_->init(impl_->audioDeviceConfig())) impl_->audioEngine_->initHeadless();
            } else {
                impl_->audioEngine_->initHeadless();
            }
        }
        impl_->sceneAudioSync_.install(impl_->audioEngine_.get());
        applyAudioSettings();
        if (impl_->clock_.halted()) impl_->audioEngine_->setMasterPaused(true);
    }
    return impl_->audioEngine_.get();
}

void Engine::applyAudioSettings() {
    if (!impl_->audioEngine_ || !impl_->settings_) return;
    const auto& audio = impl_->settings_->audio();
    // In the background, at the viewer's background volume (attention.*).
    const float away = impl_->windowFocused_ ? 1.0f : backgroundVolume(*impl_->settings_);
    impl_->audioEngine_->setMasterGain(audio.muted ? 0.0f : audio.masterVolume * away);
    impl_->audioEngine_->setOutputLatencyOffsetSeconds(audio.outputLatencyOffsetMs * 1e-3);
    // The listener's settings over what is the app's (the limiter's on,
    // ceiling and release, set through the AudioContext).
    impl_->audioEngine_->output().edit([&](broaudio::OutputConfig& c) {
        c = buildOutputConfig(*impl_->settings_, impl_->audioOutputPolicy_, c);
        // A soloed group (the Audio panel's, never saved) mutes the others.
        if (impl_->audioSoloGroup_ >= 0)
            for (int g = 0; g < broaudio::kSoundGroups; ++g)
                if (g != impl_->audioSoloGroup_) c.groups[static_cast<size_t>(g)].muted = true;
    });
}

void Engine::soloAudioGroup(int group) {
    impl_->audioSoloGroup_ = (group >= 0 && group < broaudio::kSoundGroups) ? group : -1;
    applyAudioSettings();
}

void Engine::allowAudioOutput(const AudioOutputPolicy& policy) {
    impl_->audioOutputPolicy_ = policy;
    applyAudioSettings();
}

AudioTimeline& Engine::audioTimeline() {
    if (!impl_->audioTimeline_) impl_->audioTimeline_ = std::make_unique<AudioTimeline>();
    return *impl_->audioTimeline_;
}

WorldAudio& Engine::worldAudio() {
    if (!impl_->worldAudio_) {
        impl_->worldAudio_ = std::make_unique<WorldAudio>();
        impl_->worldAudio_->acoustics().setSceneAudioSync(&impl_->sceneAudioSync_);
    }
    impl_->sceneAudioSync_.setWorldAudio(impl_->worldAudio_.get());
    return *impl_->worldAudio_;
}

SceneAudioSync& Engine::sceneAudioSync() {
    return impl_->sceneAudioSync_;
}

void Engine::configureHeadlessRealtimeAudio(double simulatedLatencyMs, const std::function<void()>& beforeReplacing) {
    if (impl_->displayMode_ != DisplayMode::Headless) return;
    // Opened once and kept while the latency stays the same: a new engine
    // closes every stream the page opened and frees the buffers its analysers
    // read, so each runFrames({ realAudio }) reopening it cut the audio and
    // left an analyser reading freed memory.
    const double latencyMs = std::max(0.0, simulatedLatencyMs);
    if (impl_->audioEngine_ && impl_->headless_.realtimeAudioLatencyMs == latencyMs) return;
    impl_->headless_.realtimeAudioLatencyMs = latencyMs;
    if (impl_->audioEngine_) {
        if (beforeReplacing) beforeReplacing();
        impl_->audioEngine_->shutdown();
        impl_->audioEngine_.reset();
        // Its voices and buses went with it.
        if (impl_->worldAudio_) impl_->worldAudio_->audioEngineReplaced();
    }
    impl_->audioEngine_ = std::make_unique<broaudio::Engine>();
    broaudio::AudioDeviceConfig cfg = impl_->audioDeviceConfig();
    cfg.backend = broaudio::AudioApi::Null;
    cfg.periodFrames = 128;
    cfg.simulatedLatencySeconds = simulatedLatencyMs > 0.0 ? simulatedLatencyMs * 1e-3 : 0.0;
    if (!impl_->audioEngine_->init(cfg)) {
        impl_->audioEngine_->initHeadless();
    }
    impl_->sceneAudioSync_.install(impl_->audioEngine_.get());
    applyAudioSettings();
    if (impl_->clock_.halted()) impl_->audioEngine_->setMasterPaused(true);
}

broaudio::AudioDeviceConfig Engine::Impl::audioDeviceConfig() const {
    broaudio::AudioDeviceConfig cfg;
    cfg.appId = audioStartup_.appId;
    cfg.appName = audioStartup_.appName;
    return cfg;
}

AudioEngineSource Engine::audioEngineSource() {
    return [this] { return audioEngine(); };
}

AudioInference* Engine::audioInference() {
    if (!impl_->audioInference_ && !impl_->shutdownDone_) {
        impl_->audioInference_ = std::make_unique<AudioInference>();
        // Headless runs it inline from advanceTime until the windowed
        // pipeline is running.
        if (impl_->displayMode_ == DisplayMode::Windowed || impl_->headless_.pipelineStarted)
            impl_->audioInference_->startThread();
    }
    return impl_->audioInference_.get();
}

void Engine::setSubsystemActive(std::string name, bool active) {
    for (auto& [k, v] : impl_->activePackSubsystems_) {
        if (k == name) {
            v = active;
            return;
        }
    }
    impl_->activePackSubsystems_.emplace_back(std::move(name), active);
}

bool Engine::isPackEnabled(std::string_view pack) const {
    if (!impl_->packsRestricted_) return true;
    for (const auto& p : impl_->enabledPacks_) {
        if (p == pack) return true;
    }
    return false;
}

void Engine::Impl::fireFrameCallbacks(double dtMs) {
    tickInterest();
    auto cbs = frameCallbacks_;
    for (auto& cb : cbs) cb(dtMs);
}

// Headless/capture API (flush, advanceTime, eval, screenshot, capturePixels,
// querySelector, dispatchClickOn) is in headless_api.cpp.
} // namespace bro::engine