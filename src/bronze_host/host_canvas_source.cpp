#include "bronze_host/host_canvas_source.h"

#include "bronze_host/host_runtime.h"
#include "bronze_host/webgpu_bindings.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "scene/scene_graph.h"
#include "webgl/webgl2_context.h"

#include <cstddef>

namespace bro::bronze_host {

bool isGpuCanvas(const dom::Element* el) {
    return el && (el->sceneGraph() || el->webglContext() || el->webgpuContext());
}

bool readSceneCanvas(dom::Element* el, std::vector<uint8_t>& rgba, int& width, int& height) {
    width = height = 0;
    auto* graph = el ? static_cast<scene::SceneGraph*>(el->sceneGraph()) : nullptr;
    if (!graph) return false;
    if (engine::Engine* eng = hostEngine()) {
        eng->renderPendingScenes(/*forRead=*/true);
        if (graph->renderer().renderSerial() == 0) {
            eng->beginReadFrame();
            graph->renderForRead();
        }
        eng->redrawSkippedScenes();
    }
    rgba = graph->readTonemapPixelsRGBA(width, height);
    return width > 0 && height > 0 && rgba.size() >= static_cast<size_t>(width) * height * 4;
}

gfx::ImageRef gpuCanvasPicture(dom::Element* el) {
    if (!el) return nullptr;
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    bool premultiplied = false;
    if (el->sceneGraph()) {
        if (!readSceneCanvas(el, px, w, h)) return nullptr;
    } else if (auto* gl = static_cast<webgl::WebGL2RenderingContext*>(el->webglContext())) {
        if (!gl->readCanvasPixels(px)) return nullptr;
        w = gl->canvasWidth();
        h = gl->canvasHeight();
        premultiplied = gl->attributes().premultipliedAlpha;
    } else if (!el->webgpuContext() || !readWebGPUCanvas(el, px, w, h)) {
        return nullptr;
    }
    if (w <= 0 || h <= 0 || px.size() < static_cast<size_t>(w) * h * 4) return nullptr;
    return gfx::Image::copy(px.data(), w, h, static_cast<size_t>(w) * 4, premultiplied);
}

}  // namespace bro::bronze_host
