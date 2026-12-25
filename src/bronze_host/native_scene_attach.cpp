// native_scene_attach.cpp — moving a SceneGraph between canvases without
// rebuilding it (docs/scene-api.js, "Moving a scene to another canvas"):
// SceneGraph.attachTo(canvas), detach(), attached, keepAlive. The binding
// itself is the engine's (SceneGraph::rebindCanvas, installed by
// Engine::createSceneContext); this file validates the canvas and keeps the
// canvas side (getContext('scene') answering the moved scene) in step.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"
#include "dom/document.h"
#include "dom/element.h"
#include "util/string_utils.h"

#include <string>

namespace bro::bronze_host {

std::string adoptSceneContext(dom::Element* el, Value canvasValue, Value scene);

namespace {

// scene.attachTo(canvas): the graph moves to `canvas` with every node and GPU
// resource it has; the previous canvas (if any) stops showing it.
Value sgAttachTo(Value self, std::span<const Value> a) {
    const ev::Persistent sceneVal(self);
    const ev::Persistent canvasVal(a.empty() ? ev::undefined() : a[0]);
    HostSceneGraphCell* cell = unwrapSceneGraphCell(sceneVal.get());
    scene::SceneGraph* g = cell ? cell->graph() : nullptr;
    if (!g) return ev::throwTypeError("attachTo: the scene has been destroyed");

    dom::Element* el = ev::isObject(canvasVal.get()) ? hostElementOf(canvasVal.get()) : nullptr;
    if (!el || util::toLower(el->tagName()) != "canvas") {
        return ev::throwTypeError("attachTo: expected a <canvas> element");
    }

    auto* eng = hostEngine();
    dom::Document* doc = el->document();
    const bool shown = eng && doc && (doc == eng->document() || eng->windowHosts().isDocument(doc) ||
                                      eng->iframes().isDocument(doc));
    if (!shown || !mayDrawWithGpu())
        return ev::throwTypeError("attachTo: a scene is shown by a canvas of the page, a frame or a window of it");

    if (el->sceneGraph() == g && !g->parked()) return sceneVal.get();  // already there
    if (el->sceneGraph() != nullptr) {
        return ev::throwTypeError("attachTo: the canvas already shows another scene");
    }

    const std::string refusal = adoptSceneContext(el, canvasVal.get(), sceneVal.get());
    if (!refusal.empty()) return ev::throwTypeError("attachTo: " + refusal);
    if (!g->rebindCanvas(el)) return ev::throwTypeError("attachTo: the canvas could not take the scene");
    cell->canvas = el;
    return sceneVal.get();
}

// scene.detach(): parks the graph on no canvas. Not rendered, not reclaimed
// with its old canvas; attachTo brings it back.
Value sgDetach(Value self, std::span<const Value>) {
    auto* cell = unwrapSceneGraphCell(self);
    scene::SceneGraph* g = cell ? cell->graph() : nullptr;
    if (g) {
        g->rebindCanvas(nullptr);
        cell->canvas = nullptr;
    }
    return self;
}

}  // namespace

void installSceneAttachMethods(ev::ClassBinding<HostSceneGraphCell>& sg) {
    sg.rawMethod("attachTo", 1, sgAttachTo);
    sg.rawMethod("detach", 0, sgDetach);
    sg.rawProp("attached", [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        return ev::fromBool(g && !g->parked());
    });
    sg.rawProp("keepAlive",
        [](Value self, std::span<const Value>) -> Value {
            auto* g = unwrapSceneGraph(self);
            return ev::fromBool(g && g->keepAlive());
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* g = unwrapSceneGraph(self)) {
                g->setKeepAlive(!a.empty() && ev::toBool(a[0]));
            }
            return ev::undefined();
        });
}

}  // namespace bro::bronze_host
