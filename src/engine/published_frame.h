#pragma once

#include "render/layer_source.h"
#include "render/surface.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace bro::render { class CommandBuffer; }

namespace bro::engine {

/// The last frame a sub-document (iframe, secondary window) rasterized, handed
/// from the thread that replays it to the thread that composites it.
///
/// It is the surface, published only once the work that drew it is submitted;
/// the raster thread then draws the next frame into its other
/// surface, so the image the compositor holds is never redrawn underneath it.
class PublishedFrame {
public:
    void publish(render::LayerSurface image) {
        std::lock_guard<std::mutex> lock(mutex_);
        surface_ = std::move(image);
        ++generation_;
    }
    /// Bumped by every publish (and clear): the compositor tells a new frame
    /// from the one it last showed by it, whatever image it lands in.
    uint64_t generation() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return generation_;
    }
    /// Empty before the first frame.
    render::LayerSurface surface() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return surface_;
    }
    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        surface_.reset();
        ++generation_;
    }

private:
    mutable std::mutex mutex_;
    uint64_t generation_ = 0;
    render::LayerSurface surface_;
};

/// What a sub-document's command buffer was last recorded under, so a frame
/// that changed nothing in it (its document clean, its canvases idle, the
/// same box and hover) neither re-records nor re-replays it, and the frame
/// it published stands. Written by the main thread at record time and read
/// by the raster thread at replay, ordered by the frame handshake.
struct SubDocRecord {
    /// A canvas the GPU draws, or a frame, drawn into the recording as it was
    /// then: `drawn` tells whether it has drawn since (sub_doc_layers.cpp).
    struct Layer {
        render::LayerSource source;
        uint64_t drawn = 0;
    };

    int boxW = -1, boxH = -1;
    const void* hovered = nullptr;
    bool done = false;         // recorded at all
    bool needsReplay = true;
    uint64_t serial = 0;       // counts its recordings
    std::vector<Layer> layers;
    /// A frame in a frame or in a secondary window has no surface of its own:
    /// the recording is `paint`, which the document around it draws in place.
    bool nested = false;
    std::shared_ptr<const render::CommandBuffer> paint;
};

} // namespace bro::engine
