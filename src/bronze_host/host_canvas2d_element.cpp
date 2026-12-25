#include "bronze_host/host_canvas2d_element.h"

#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "canvas/canvas_scene.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "engine/view_transitions.h"
#include "gfx/canvas.h"
#include "layout/draw_traversal.h"
#include "render/command_buffer.h"
#include "render/commands_on_canvas.h"
#include "render/recording_renderer.h"

#include <cmath>
#include <memory>
#include <span>
#include <utility>
#include <variant>

namespace bro::bronze_host {

namespace {

bool isRendered(const dom::Element* el) {
    if (!dom::isConnected(el)) return false;
    for (const dom::Element* e = el; e; e = e->layoutParent()) {
        const auto& style = e->computedStyle();
        const auto display = style.find("display");
        if (display != style.end() && (display->second == "none" || (e == el && display->second == "contents"))) return false;
    }
    return true;
}

// `el` and what is in it as commands, its border box's corner at (0, 0). What
// is a layer of its own in the page is in it as the picture it shows now.
std::shared_ptr<const render::CommandBuffer> recorded(engine::Engine& eng, dom::Element* el) {
    auto commands = std::make_shared<render::CommandBuffer>();
    render::RecordingRenderer recorder(commands.get(), eng.renderer());
    layout::DrawTraversal traversal(&recorder);
    traversal.setBasePath(el->document()->basePath());
    traversal.setViewport(eng.viewportWidth(), eng.viewportHeight());
    traversal.setLayerBreakCallback([&](const layout::DrawTraversal::LayerBreak& lb) {
        if (lb.localW <= 0 || lb.localH <= 0) return;
        gfx::ImageRef still;
        if (std::holds_alternative<render::CanvasLayerSource>(lb.source)) {
            if (auto* scene = static_cast<canvas::CanvasScene*>(lb.element->canvasScene())) still = scene->snapshotImage();
        } else {
            still = eng.viewTransitions().stillOf(lb);
        }
        if (still)
            recorder.drawPicture(still, 0, 0, static_cast<float>(still->width()), static_cast<float>(still->height()),
                                 lb.localX, lb.localY, lb.localW, lb.localH);
    });
    traversal.drawAlone(el);
    return commands;
}

Value drawElementImage(Value self, std::span<const Value> a) {
    auto* cell = unwrapCanvas2D(self);
    if (!cell) return ev::throwTypeError("Illegal invocation");
    dom::Element* el = a.empty() ? nullptr : hostElementOf(a[0]);
    if (!el) return ev::throwTypeError("drawElementImage: an element is needed");
    if (a.size() != 3 && a.size() != 5)
        return ev::throwTypeError("drawElementImage: (element, x, y) or (element, x, y, width, height)");
    double at[4] = {0, 0, 0, 0};
    for (size_t i = 1; i < a.size(); ++i) at[i - 1] = ev::toDouble(a[i]);
    const bool sized = a.size() == 5;

    canvas::CanvasScene* cs = cell->scene();
    engine::Engine* eng = hostEngine();
    if (!cs || !eng || !eng->renderer() || !el->document()) return ev::undefined();
    for (const double v : at)
        if (!std::isfinite(v)) return ev::undefined();

    eng->flushLayoutForRead(el->document());
    if (!isRendered(el))
        return ev::throwValue(hostMakeDomError("InvalidStateError", "drawElementImage: the element is not rendered"));
    const float ownW = el->layoutBox().fullWidth(), ownH = el->layoutBox().fullHeight();
    float x = static_cast<float>(at[0]), y = static_cast<float>(at[1]);
    float w = sized ? static_cast<float>(at[2]) : ownW, h = sized ? static_cast<float>(at[3]) : ownH;
    if (w < 0) { x += w; w = -w; }
    if (h < 0) { y += h; h = -h; }
    if (!(ownW > 0) || !(ownH > 0) || w == 0 || h == 0) return ev::undefined();

    std::shared_ptr<const render::CommandBuffer> commands = recorded(*eng, el);
    if (commands->commandCount() == 0) return ev::undefined();
    cs->drawVector([commands = std::move(commands), faces = eng->renderer()->fontFaces(), x, y, sx = w / ownW,
                    sy = h / ownH](gfx::Canvas& c) {
        c.translate(x, y);
        c.scale(sx, sy);
        render::drawCommands(c, *commands, faces);
    });
    return ev::undefined();
}

}  // namespace

void installCanvas2DElement(ev::ClassBinding<HostCanvas2DCell>& cls) {
    cls.rawMethod("drawElementImage", 3, drawElementImage);
}

}  // namespace bro::bronze_host
