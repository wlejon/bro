// What the compositor places in the page (a canvas, a 3D scene, an iframe, a
// remote view) as a picture of its own, for a view transition's recordings:
// they are drawn with the page around them, and an old one shows what was
// there however long ago that was.

#include "engine/view_transitions.h"

#include "engine/engine_impl.h"
#include "engine/remote_view_host.h"

#include "canvas/canvas_scene.h"
#include "gfx/canvas.h"
#include "gfx/gpu.h"
#include "render/kernel_canvas.h"
#include "render/layer_image.h"
#include "render/surface.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"
#include "webgl/webgl2_context.h"
#include "webgpu/gpu/canvas_context.h"

#include <algorithm>
#include <cmath>
#include <variant>

namespace bro::engine {

namespace {

constexpr gfx::Sampling kSmooth{gfx::Sampling::Filter::Linear, false};

gfx::Rect whole(const gfx::ImageRef& img) {
    return gfx::Rect::xywh(0, 0, static_cast<float>(img->width()), static_cast<float>(img->height()));
}

// The image where the engine keeps it, to be drawn at once: it is the
// engine's, and changes.
gfx::ImageRef borrowed(const render::LayerImage& img) {
    if (!img || img.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) return nullptr;
    const int w = static_cast<int>(img.width), h = static_cast<int>(img.height);
    return gfx::Image::of(gfx::Texture::borrow(img.image, img.view, img.format, w, h, nullptr), w, h);
}

// A texture of `w` x `h` with what `draw` draws.
template <class Draw>
gfx::ImageRef drawn(gfx::Gpu* gpu, int w, int h, Draw&& draw) {
    if (!gpu || w <= 0 || h <= 0) return nullptr;
    const gfx::TextureRef to = gpu->target(w, h);
    if (!to) return nullptr;
    gfx::DisplayList list;
    gfx::Canvas canvas(list, w, h);
    draw(canvas);
    gpu->draw(list, to);
    return gfx::Image::of(to, w, h);
}

}  // namespace

gfx::ImageRef ViewTransitions::copyOf(const render::LayerSurface& s) {
    if (!s) return nullptr;
    if (s.bitmap) return gfx::Image::copy(s.bitmap->data(), s.width(), s.height(), s.bitmap->stride(), true);
    const gfx::ImageRef from = gfx::Image::of(s.texture, s.width(), s.height());
    return drawn(engine_.impl().gpu_.get(), s.width(), s.height(),
                 [&](gfx::Canvas& c) { c.drawImage(from, whole(from), whole(from), kSmooth); });
}

gfx::ImageRef ViewTransitions::copyOf(const render::LayerImage& img) {
    const gfx::ImageRef from = borrowed(img);
    if (!from) return nullptr;
    return drawn(engine_.impl().gpu_.get(), from->width(), from->height(),
                 [&](gfx::Canvas& c) { c.drawImage(from, whole(from), whole(from), kSmooth); });
}

gfx::ImageRef ViewTransitions::stillOf(const layout::DrawTraversal::LayerBreak& lb) {
    Engine::Impl& im = engine_.impl();
    const float scale = im.deviceScale_.render;

    if (const auto* src = std::get_if<render::CanvasLayerSource>(&lb.source)) {
        canvas::CanvasScene* cs = im.canvasScenes_.byId(src->sceneId);
        return cs ? cs->snapshotImage() : nullptr;
    }
    if (const auto* src = std::get_if<render::IframeLayerSource>(&lb.source)) {
        const IframeDoc* d = im.iframes_->byId(src->docId);
        return d ? copyOf(d->published.surface()) : nullptr;
    }
    if (const auto* src = std::get_if<render::WebGLLayerSource>(&lb.source)) {
        webgl::WebGL2RenderingContext* ctx = im.gpuCanvases_->webglFor(src->elementId);
        return ctx ? copyOf(ctx->frameEnd(false)) : nullptr;
    }
    if (const auto* src = std::get_if<render::KernelCanvasLayerSource>(&lb.source)) {
        render::KernelCanvas* canvas = im.gpuCanvases_->kernelFor(src->elementId);
        if (!canvas) return nullptr;
        if (im.vulkanContext_) im.vulkanContext_->compute().flush();  // the copies its presents recorded
        return copyOf(canvas->image());
    }
    if (const auto* src = std::get_if<render::WebGPULayerSource>(&lb.source)) {
        webgpu::GPUCanvasContext* ctx = im.gpuCanvases_->webgpuFor(src->elementId);
        return ctx ? copyOf(ctx->frameEnd()) : nullptr;
    }
    if (const auto* src = std::get_if<render::SceneLayerSource>(&lb.source)) {
        for (auto& sg : im.sceneGraphs_) {
            if (!sg.graph || sg.elementId != src->elementId) continue;
            gfx::ImageRef base;
            if (sg.graph->renderer().hasMeshContent()) base = borrowed(sg.graph->renderer().outputImage());
            const int w = base ? base->width() : static_cast<int>(std::lround(lb.localW * scale));
            const int h = base ? base->height() : static_cast<int>(std::lround(lb.localH * scale));
            const float sx = static_cast<float>(w) / lb.localW, sy = static_cast<float>(h) / lb.localH;
            return drawn(im.gpu_.get(), w, h, [&](gfx::Canvas& c) {
                if (base) c.drawImage(base, whole(base), whole(base), kSmooth);
                // Its screen HtmlNodes, rastered at the page's scale.
                for (const scene::SceneGraph::ScreenHtml& s : sg.graph->screenHtml()) {
                    if (!s.image) continue;
                    const gfx::ImageRef img = gfx::Image::of(s.image, s.image->width(), s.image->height());
                    gfx::Paint paint;
                    paint.color.a = s.alpha;
                    c.drawImage(img, whole(img),
                                gfx::Rect::xywh(std::round(s.x * sx), std::round(s.y * sy),
                                                static_cast<float>(img->width()) * sx / scale,
                                                static_cast<float>(img->height()) * sy / scale),
                                kSmooth, paint);
                }
            });
        }
        return nullptr;
    }
    if (const auto* src = std::get_if<render::RemoteViewLayerSource>(&lb.source)) {
        if (!im.remote_.host) return nullptr;
        uint64_t serial = 0;
        const gfx::ImageRef from = borrowed(im.remote_.host->layerImage(src->viewId, serial));
        if (!from) return nullptr;
        // Its aspect kept, centred in the content box.
        const float w = lb.localW * scale, h = lb.localH * scale;
        const float fit = std::min(w / static_cast<float>(from->width()), h / static_cast<float>(from->height()));
        const float fw = static_cast<float>(from->width()) * fit, fh = static_cast<float>(from->height()) * fit;
        return drawn(im.gpu_.get(), static_cast<int>(std::lround(w)), static_cast<int>(std::lround(h)),
                     [&](gfx::Canvas& c) {
                         c.drawImage(from, whole(from), gfx::Rect::xywh((w - fw) / 2, (h - fh) / 2, fw, fh), kSmooth);
                     });
    }
    return nullptr;
}

} // namespace bro::engine
