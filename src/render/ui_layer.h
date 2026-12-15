#pragma once

#include <cstdint>
#include <variant>

#include "render/command_buffer.h"
#include "render/layer_source.h"
#include "render/skia_image.h"

#include <include/core/SkImage.h>
#include <vulkan/vulkan.h>

namespace bro::render {

/// An HTML layer: the GPU image of a Skia surface from one of the raster
/// thread's pools. The layer covers the whole pass (content space for the
/// app document).
struct HtmlLayer {
    SkiaImageRef image;
    // A promoted element painted untransformed: where its image's corner is
    // at rest (device px), and how it is placed from there (CSS px).
    int originX = 0, originY = 0;
    LayerPlacement place;
};

/// A CPU-composited Wayland client surface (wl_shm: GTK3 portals, software
/// clients). Drawn into the frame segment at its exact stacking position.
struct ShmClientLayer {
    sk_sp<SkImage> image;
    uint64_t key = 0;
};

/// One entry in the per-frame composite list, built by the raster thread as
/// it replays a pass and breaks the HTML around separately composited
/// content; consumed by the main thread when it composites. A non-HTML
/// layer names its content by handle (render::LayerSource), resolved through
/// the engine's registries at composite time, so a layer that outlives what
/// it names draws nothing rather than dangling.
struct UILayer {
    using Content = std::variant<HtmlLayer, ShmClientLayer, CanvasLayerSource,
                                 WebGLLayerSource, SceneLayerSource,
                                 IframeLayerSource, TerminalLayerSource,
                                 DmabufLayerSource, ClientWindowsLayerSource,
                                 RemoteViewLayerSource, ScrollLayerSource,
                                 KernelCanvasLayerSource>;
    Content content;
    LayerQuad quad;  // non-HTML layers

    static UILayer of(const LayerSource& source, const LayerQuad& quad) {
        UILayer layer;
        layer.content = std::visit([](const auto& s) { return Content{s}; }, source);
        layer.quad = quad;
        return layer;
    }
};

} // namespace bro::render
