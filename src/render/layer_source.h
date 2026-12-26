#pragma once

#include <cstdint>
#include <variant>

namespace bro::render {

// What a separately composited layer shows, named by a typed handle rather
// than a pointer: a recorded layer can outlive what it names (the frame it was
// recorded in is replayed and composited later, on other threads), so the
// compositor resolves each handle through the engine's registries at use time
// and a stale one resolves to nothing instead of dangling.

/// A 2D canvas: CanvasScene::sceneId() (never recycled).
struct CanvasLayerSource { uint64_t sceneId = 0; };
/// A WebGL canvas: the <canvas> element's node id.
struct WebGLLayerSource { uint32_t elementId = 0; };
/// A 'kernel' canvas (render::KernelCanvas): the <canvas> element's node id.
struct KernelCanvasLayerSource { uint32_t elementId = 0; };
/// A 'webgpu' canvas (webgpu::GPUCanvasContext): the <canvas> element's node id.
struct WebGPULayerSource { uint32_t elementId = 0; };
/// A 3D scene's output image: the scene element's node id.
struct SceneLayerSource { uint32_t elementId = 0; };
/// An <iframe> sub-document: its IframeDoc id (never recycled).
struct IframeLayerSource { uint64_t docId = 0; };

/// A <terminal>'s screen: its ElTerminal::layerId() (never recycled).
struct TerminalLayerSource { uint64_t layerId = 0; };

/// A <remoteview>'s picture: its ElRemoteView::viewId() (never recycled),
/// resolved through the engine's RemoteViewHost.
struct RemoteViewLayerSource { uint64_t viewId = 0; };

/// A scroll container's content, composited as a layer of its own (a scroll
/// layer): the scroller's node id, resolved through the scroll layer set of
/// the pass that recorded it (`pass`: the engine's frame passes and its
/// headless capture keep a set each).
struct ScrollLayerSource {
    uint32_t elementId = 0;
    uint32_t pass = 0;
    /// What of the layer: its content, or a scrollbar thumb the compositor
    /// moves with the scroll (recorded after the page's scrollbars; its quad
    /// is the thumb at scroll 0). A thumb splits no HTML surface: it goes
    /// above the last one.
    /// A Piece is a run of its positioned descendants painted where the
    /// stacking-context walk puts them (`piece` of them, this pass).
    enum Part : uint8_t { Content = 0, ThumbV = 1, ThumbH = 2, Piece = 3 };
    uint8_t part = Content;
    uint32_t piece = 0;
};

/// A DMA-BUF client buffer: foreign toplevel or client surface imported via brodmabuf
struct DmabufLayerSource {
    uint64_t bufferId = 0;
    int fds[4] = {-1, -1, -1, -1};
    uint32_t strides[4] = {0, 0, 0, 0};
    uint32_t offsets[4] = {0, 0, 0, 0};
    uint64_t modifier = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t drmFormat = 0;
    uint32_t planeCount = 1;
    int syncFd = -1;  // explicit sync fence fd (<0 means none/implicit)
};

/// The client windows a shell host composites (bro as the display server),
/// reached where the shell's desktop level ends. One break is a run of
/// windows, bottom to top: entries [first, first + count) of the client-window
/// list recorded with the pass (`list` names it; the engine keeps the last
/// few, since a recorded pass is composited a frame or two later). A window
/// with a shell-drawn frame starts a new run, the frame painted in the HTML
/// below it. `parts` adds what is not a window: kClientLayersBelow (layer-shell
/// background / bottom surfaces, under the first run) and kClientLayersAbove
/// (override-redirect X11 surfaces, layer-shell top / overlay, the session
/// lock, over the last run).
struct ClientWindowsLayerSource {
    uint32_t list = 0;
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t parts = 0;
};
inline constexpr uint32_t kClientLayersBelow = 1u << 0;
inline constexpr uint32_t kClientLayersAbove = 1u << 1;

/// One client window in a recorded run. `pinned`: its frame was painted in
/// this pass, so the window is placed where that frame put it (x, y: the
/// client origin, CSS px), keeping frame and window in step; otherwise it is
/// placed where the compositor has it at composite time. A pinned window is
/// also shown at its frame's size (w, h: the client size that frame was laid
/// out around), its surfaces scaled to fit when that differs from the size
/// the client drew at: how a window glides between states. 0: its own size.
struct ClientWindowRef {
    uint64_t windowId = 0;
    bool pinned = false;
    float x = 0, y = 0;
    float w = 0, h = 0;
};

using LayerSource = std::variant<CanvasLayerSource, WebGLLayerSource, SceneLayerSource, IframeLayerSource,
                                 TerminalLayerSource, DmabufLayerSource, ClientWindowsLayerSource,
                                 RemoteViewLayerSource, ScrollLayerSource, KernelCanvasLayerSource,
                                 WebGPULayerSource>;

/// A rectangle with its corners rounded: their radii across and down, from the
/// top left one clockwise.
struct RoundedClip {
    float x = 0, y = 0, w = 0, h = 0;
    float rx[4] = {}, ry[4] = {};
    bool operator==(const RoundedClip&) const = default;
};

/// Where a layer lands, in the surface space of the HTML painted around it
/// (CSS px; content space for the app document), and the overflow/scroll
/// clip and opacity active where it was reached. The layer is composited
/// outside the canvas's clips and layers, so the compositor re-applies both.
struct LayerQuad {
    float x = 0, y = 0, w = 0, h = 0;
    float clipX = 0, clipY = 0, clipW = -1, clipH = -1;  // clipW < 0: unclipped
    float alpha = 1.0f;
    /// The rounded corners that cut it: its own box's, and those of what clips
    /// it, the nearest first (of more than kRounds, the rest cut squarely).
    static constexpr int kRounds = 2;
    RoundedClip rounds[kRounds];
    int roundCount = 0;

    bool clipped() const { return clipW >= 0.0f && clipH >= 0.0f; }
};

/// How the compositor places a layer drawn without its own transform and
/// opacity: scaled by (sx, sy) and moved by (tx, ty) in CSS px of the space
/// it was painted in, then drawn at `alpha`. A promoted element whose
/// animation is a scale, a move and a fade is painted once and placed so.
/// Its ancestors' clips, rects all, are the compositor's: placed, it is cut
/// to (clipX, clipY, clipW, clipH), in the same space (clipW < 0: uncut).
struct LayerPlacement {
    float sx = 1.0f, sy = 1.0f, tx = 0.0f, ty = 0.0f;
    float alpha = 1.0f;
    float clipX = 0.0f, clipY = 0.0f, clipW = -1.0f, clipH = -1.0f;
};

} // namespace bro::render
