#pragma once

#include "engine/published_frame.h"
#include "engine/mouse_dispatch_state.h"
#include "engine/sub_doc_animations.h"
#include "dom/document.h"
#include "dom/node_handle.h"
#include "render/command_buffer.h"
#include "render/skia_image.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::dom { class Element; }
namespace bro::canvas { class CanvasScene; }

namespace bro::engine {

/// An isolated sub-document hosted by an <iframe> element in the app document.
/// Owns its own DOM tree, canvas scenes, and input state.
struct IframeDoc {
    // Out of line (iframe.cpp), where CanvasScene is complete.
    IframeDoc();
    ~IframeDoc();
    IframeDoc(const IframeDoc&) = delete;
    IframeDoc& operator=(const IframeDoc&) = delete;

    // The <iframe> in the app document: a handle, since the app document may
    // free the element before syncIframes tears this sub-document down.
    dom::ElementHandle element;
    uint64_t id = 0;                  // registry id for compositor texture resolve
    std::string src;                  // resolved src currently loaded (change detection)
    std::vector<std::unique_ptr<canvas::CanvasScene>> canvasScenes;
    SubDocAnimations animations;      // its transitions and animations (before `document`: outlives it)
    std::unique_ptr<dom::Document> document;
    MouseDispatchState mouseState;    // per-doc click/dblclick tracking
    dom::ElementHandle hoveredElement;  // sub-doc :hover target (null once freed)
    int boxW = 0, boxH = 0;           // last content-box size laid out
    render::CommandBuffer cmdBuffer;
    // Drawn by the raster thread: `surface` this replay, `spare` the last
    // one's (a GPU image the compositor may still be sampling), swapped after.
    render::LayerSurface surface;
    render::LayerSurface spare;
    int surfW = 0, surfH = 0;
    PublishedFrame published;                  // what the compositor draws
    SubDocRecord recorded;                     // recordSubDoc / replaySubDoc
};

} // namespace bro::engine
