// Engine canvas/scene/font/GPU subsystem initialization (split from engine_init.cpp).
#include "engine/engine.h"
#include "render/surface_renderer.h"
#include "engine/engine_impl.h"
#include "engine/app_loader.h"
#include "engine/gizmo.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "layout/box.h"
#include "render/renderer.h"
#include "render/vulkan_context.h"
#include "canvas/canvas_scene.h"
#include "webgl/webgl2_context.h"
#include "webgl/client/webgl_thread.h"
#include "scene/scene_graph.h"
#include "util/log.h"
#include "util/subresource_access.h"
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <utility>

namespace bro::engine {

std::shared_ptr<canvas::CanvasScene> Engine::makeOffscreenScene() {
    return std::make_shared<canvas::CanvasScene>(impl_->renderer_.get());
}

canvas::CanvasScene* Engine::createCanvasContext(dom::Element* canvas) {
    if (!canvas) return nullptr;
    if (canvas->canvasScene()) {
        return static_cast<canvas::CanvasScene*>(canvas->canvasScene());
    }

    auto canvasScene = std::make_unique<canvas::CanvasScene>(impl_->renderer_.get());
    // Seed the bitmap size only from width/height attributes that were
    // assigned before getContext() ran. A canvas WITHOUT them stays
    // layout-driven (intrinsic 0 → CanvasScene::queryLayoutWidth falls
    // through to the content box), which is what ctx.canvasWidth and the
    // arcade apps' full-viewport canvases depend on. Pinning 300x150 here
    // would stretch every attribute-less canvas to its CSS box.
    const std::string wAttr = canvas->getAttribute("width");
    const std::string hAttr = canvas->getAttribute("height");
    if (!wAttr.empty()) canvasScene->setIntrinsicWidth(std::atoi(wAttr.c_str()));
    if (!hAttr.empty()) canvasScene->setIntrinsicHeight(std::atoi(hAttr.c_str()));
    return impl_->bindCanvasScene(canvas, std::move(canvasScene));
}

canvas::CanvasScene* Engine::Impl::bindCanvasScene(dom::Element* canvas,
                                                   std::unique_ptr<canvas::CanvasScene> canvasScene) {
    canvasScene->setLayoutCallback([](void* ud, float& ox, float& oy, float& ow, float& oh) {
        auto* elem = static_cast<dom::Element*>(ud);
        if (!elem->parentNode()) {
            ox = oy = ow = oh = 0;
            return;
        }
        dom::AbsoluteRect r = dom::absoluteContentBox(elem);
        ox = r.x; oy = r.y; ow = r.width; oh = r.height;
    }, canvas);
    canvasScene->setDetachedCallback([](void* ud) -> bool {
        auto* n = static_cast<dom::Element*>(ud);
        while (n->parentNode()) n = static_cast<dom::Element*>(n->parentNode());
        return n->tagName() != "html" && n->tagName() != "HTML";
    }, canvas);
    canvasScene->setLiveCheck([](void* doc, void* node) -> bool {
        return static_cast<dom::Document*>(doc)->isNodeLive(
            static_cast<dom::Element*>(node));
    }, canvas->document());

    auto* csPtr = canvasScene.get();
    canvas->setCanvasScene(csPtr, &canvas::CanvasScene::onBackingElementDestroyed);

    // A canvas in a sub-document (secondary window, <iframe>, system panel)
    // is parked in THAT document's list, unbound: those documents composite
    // by drawing the scene inline from their own draw path, with the renderer it
    // is to raster with (sub_document.cpp replayBufferWithInlineCanvas,
    // system_panels.cpp drawSystemPanelDoc). No
    // composited layer names it, so it is not in the compositor's registry:
    // its document's list owns it, and it goes with that list.
    dom::Document* doc = canvas->document();
    if (doc) {
        auto parkInSubDoc = [&](std::vector<std::unique_ptr<canvas::CanvasScene>>& list) {
            list.push_back(std::move(canvasScene));
        };
        for (auto& h : windowHosts_->all()) {
            if (h && h->document.get() == doc) {
                parkInSubDoc(h->canvasScenes);
                return csPtr;
            }
        }
        for (auto& d : iframes_->docs()) {
            if (d && d->document.get() == doc) {
                parkInSubDoc(d->canvasScenes);
                return csPtr;
            }
        }
        for (auto& s : systemPanels_->docs()) {
            if (s.document.get() == doc) {
                parkInSubDoc(s.canvasScenes);
                return csPtr;
            }
        }
    }

    // The main document: the one path that registers a scene the compositor
    // rasterizes (CanvasScenes::add); the scene-context factory below goes
    // through it too.
    canvasScenes_.add(std::move(canvasScene));
    return csPtr;
}

static void severSceneGraphLink(dom::Element* el);

scene::SceneGraph* Engine::createSceneContext(dom::Element* canvas) {
    if (!impl_->vulkanContext_) return nullptr;

    // A CanvasScene for `canvas` — the 2D layer a graph's sprites and shapes
    // draw into — registered with the compositor and linked to the element.
    auto bindSceneCanvas = [this](dom::Element* canvas) -> canvas::CanvasScene* {
        return impl_->bindCanvasScene(canvas, std::make_unique<canvas::CanvasScene>(impl_->renderer_.get()));
    };

    if (canvas && canvas->sceneGraph()) {
        if (auto* existing = impl_->sceneGraphForElement(canvas)) return existing;
    }
    if (!canvas) return nullptr;

    auto graph = std::make_unique<scene::SceneGraph>();
    graph->setCanvasSize(impl_->viewportWidth_, impl_->viewportHeight_);
    graph->setDeviceScale(impl_->deviceScale_.render);
    auto* graphPtr = graph.get();
    graphPtr->setGizmoProvider([this](scene::SceneGraph* g) {
        // Not in a scene whose canvas has no box (a picture taken off the page): the handles
        // are not of it, and its camera is not the one they are picked and dragged with.
        return impl_->gizmo_ && impl_->gizmoShownIn(g) ? impl_->gizmo_->meshesForRender(g)
                      : std::vector<scene::MeshNode*>{};
    });
    // The one path that binds a graph to a canvas — at creation below, and
    // for SceneGraph.attachTo / detach / keepAlive afterwards.
    graphPtr->setCanvasRebinder([this, graphPtr, bindSceneCanvas](void* targetPtr) -> bool {
        auto* target = static_cast<dom::Element*>(targetPtr);
        auto it = std::find_if(impl_->sceneGraphs_.begin(), impl_->sceneGraphs_.end(),
            [graphPtr](const SceneGraphEntry& e) { return e.graph.get() == graphPtr; });
        if (it == impl_->sceneGraphs_.end()) return false;
        dom::Element* old = impl_->liveElementOf(*it);
        if (target && target == old && !graphPtr->parked()) return true;
        if (target && target->sceneGraph()) return false;  // another graph's canvas

        // Unbind: the old canvas stops compositing the graph, and the old
        // CanvasScene is retired (the frame loop's detached sweep drops it).
        // Nothing the nodes hold on the GPU is touched.
        severSceneGraphLink(old);
        if (auto* oldCs = graphPtr->canvasScene()) {
            if (old && old->canvasScene() == oldCs) old->setCanvasScene(nullptr);
            oldCs->onElementFinalized();
        }
        graphPtr->setCanvasScene(nullptr);
        graphPtr->setLayerCallback({});
        it->element = nullptr;
        it->document = nullptr;
        it->elementId = 0;
        graphPtr->setParked(true);
        if (!target) return true;

        auto* csPtr = bindSceneCanvas(target);
        graphPtr->setCanvasScene(csPtr);
        int cw = graphPtr->canvasWidth(), ch = graphPtr->canvasHeight();
        const auto& box = target->layoutBox();
        if (box.contentRect.width > 0) cw = static_cast<int>(box.contentRect.width);
        if (box.contentRect.height > 0) ch = static_cast<int>(box.contentRect.height);
        graphPtr->setCanvasSize(cw, ch);
        target->setSceneGraph(graphPtr);
        const bool hosted = target->document() != impl_->document_.get();
        graphPtr->setLayerCallback([target, hosted](const render::LayerImage& layer) {
            const bool ready = static_cast<bool>(layer);
            // A frame's or a window's document records again to take the layer in.
            if (hosted && ready != target->sceneLayerReady()) target->markPaintDirty();
            target->setSceneLayerReady(ready);
        });
        target->markPaintDirty();
        it->element = target;
        it->document = target->document();
        it->elementId = target->nodeId();
        graphPtr->setParked(false);
        return true;
    });
    graph->renderer().setHdrOutput(impl_->hdrOutput_);
    impl_->sceneGraphs_.push_back({std::move(graph), nullptr, nullptr, 0, canvas->document()});
    graphPtr->setParked(true);
    graphPtr->rebindCanvas(canvas);
    return graphPtr;
}

size_t Engine::sceneContextCount() const {
    return impl_->sceneGraphs_.size();
}

dom::Element* Engine::Impl::liveElementOf(const SceneGraphEntry& entry) const {
    if (!entry.element || !entry.document) return nullptr;
    if (!dom::Document::isLiveDocument(entry.document)) return nullptr;
    auto* node = entry.document->resolveNode(entry.element, entry.elementId);
    return node ? static_cast<dom::Element*>(node) : nullptr;
}

static void severSceneGraphLink(dom::Element* el) {
    if (!el) return;
    el->setSceneGraph(nullptr);
    el->setSceneLayerReady(false);
}

void Engine::Impl::pruneDetachedSceneGraphs() {
    // A keepAlive graph whose canvas left the DOM (or died) is parked, not
    // destroyed: its GPU state waits for SceneGraph.attachTo on a new canvas.
    // Parked entries have no element, which the sweep below skips.
    for (auto& sg : sceneGraphs_) {
        if (!sg.element || !sg.graph || !sg.graph->keepAlive()) continue;
        dom::Element* el = liveElementOf(sg);
        bool detached = !el;
        if (el) {
            auto* n = el;
            while (n->parentNode()) n = static_cast<dom::Element*>(n->parentNode());
            detached = n->tagName() != "html" && n->tagName() != "HTML";
        }
        if (detached) sg.graph->rebindCanvas(nullptr);
    }
    sceneGraphs_.erase(
        std::remove_if(sceneGraphs_.begin(), sceneGraphs_.end(),
            [this](SceneGraphEntry& sg) {
                if (!sg.element || !sg.document) return false;
                dom::Element* el = liveElementOf(sg);
                if (!el) return true;

                auto* n = el;
                while (n->parentNode()) n = static_cast<dom::Element*>(n->parentNode());
                const bool detached =
                    n->tagName() != "html" && n->tagName() != "HTML";
                if (detached) severSceneGraphLink(el);
                return detached;
            }),
        sceneGraphs_.end());
}

void Engine::Impl::clearSceneGraphs() {
    for (auto& sg : sceneGraphs_) severSceneGraphLink(liveElementOf(sg));
    sceneGraphs_.clear();
}

void Engine::Impl::releaseCanvasesOf(dom::Document* doc) {
    if (!doc) return;
    // Another document's graph shown here is parked if it asked to be kept
    // (SceneGraph.keepAlive), as when its canvas leaves the page.
    for (auto& sg : sceneGraphs_)
        if (sg.graph && sg.document == doc && sg.home != doc && sg.graph->keepAlive()) sg.graph->rebindCanvas(nullptr);
    std::erase_if(sceneGraphs_, [&](SceneGraphEntry& sg) {
        if (sg.home != doc && sg.document != doc) return false;
        severSceneGraphLink(liveElementOf(sg));
        return true;
    });
    if (gpuCanvases_) gpuCanvases_->release(doc);
}

dom::ListenerHandle Engine::addWindowEventListener(const std::string& type,
                                                   dom::EventCallback cb,
                                                   dom::ListenerOptions opts) {
    if (!impl_->document_) return dom::ListenerHandle{};
    return impl_->document_->windowListeners().add(type, std::move(cb), opts);
}

bool Engine::removeWindowEventListener(dom::ListenerHandle handle) {
    if (!impl_->document_) return false;
    return impl_->document_->windowListeners().remove(handle);
}

void Engine::Impl::resetMenuBarDefaults() {
    menuBar_.roots.clear();

    MenuBar::Item file;
    file.id = "file"; file.label = "File";
    MenuBar::Item quit;
    quit.id = "__system.quit"; quit.label = "Quit"; quit.accel = "Ctrl+Q";
    file.children.push_back(std::move(quit));

    MenuBar::Item edit;
    edit.id = "edit"; edit.label = "Edit";
    MenuBar::Item prefs;
    prefs.id = "__system.preferences"; prefs.label = "Preferences...";
#if defined(__APPLE__)
    prefs.accel = "Cmd+,";   // input_keyboard.cpp isPreferencesChord
#else
    prefs.accel = "Ctrl+,";
#endif
    edit.children.push_back(std::move(prefs));

    MenuBar::Item view;
    view.id = "view"; view.label = "View";
    MenuBar::Item insp;
    insp.id = "__system.inspector"; insp.label = "Inspector";
    view.children.push_back(std::move(insp));

    menuBar_.roots.push_back(std::move(file));
    menuBar_.roots.push_back(std::move(edit));
    menuBar_.roots.push_back(std::move(view));
    menuBar_.dirty = true;
}

} // namespace bro::engine

namespace bro::engine {

// Drawing on the engine's device. False when the device cannot, which the
// caller makes fatal: every layer is drawn on the GPU.
bool Engine::Impl::createGpu() {
    if (vulkanContext_) gpu_ = gfx::Gpu::make(*vulkanContext_);
    return gpu_ != nullptr;
}

std::unique_ptr<render::SurfaceRenderer> Engine::Impl::makeSurfaceRenderer() {
    auto renderer = std::make_unique<render::SurfaceRenderer>();
    renderer->setGpu(gpu_.get());
    return renderer;
}

} // namespace bro::engine
