#pragma once

#include "engine/window_frames.h"

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace bro::platform {
class DrmSeatPlatform;
class DrmInputPlatform;
struct DrmInputEvent;
struct DragSource;
}

namespace bro::compositor {
class WaylandCompositor;
struct LeasedSurfaceFrame;
}

namespace bro::engine {

// Seat and input types are Linux-only (src/platform/CMakeLists.txt).
struct DrmPlatformContext {
    DrmPlatformContext();
    ~DrmPlatformContext();
#ifdef __linux__
    std::unique_ptr<platform::DrmSeatPlatform> seat;
    std::unique_ptr<platform::DrmInputPlatform> input;
#endif
    std::unique_ptr<compositor::WaylandCompositor> compositor;
    std::vector<compositor::LeasedSurfaceFrame> leasedFrames;
    // The last presented frame's leases, held until its flip lands (the
    // flip's vblank is when they reached the screen).
    std::vector<compositor::LeasedSurfaceFrame> flipLeases;
    // A direct scanout's leases once its flip has landed: its buffer is on
    // screen until the next flip lands, and goes back then.
    std::vector<compositor::LeasedSurfaceFrame> onScreenLeases;
    // The flip in flight scans a client buffer out directly.
    bool flipIsDirect = false;
    // Where each held key's press went, so its auto-repeats and its release
    // follow it (engine_drm_input.cpp). Keyed by scancode.
    std::set<uint32_t> keysToClient;
    std::set<uint32_t> keysToShell;

    // The frames the shell draws around client windows (window_frames.h),
    // synced with the compositor's stack after every poll.
    WindowFrames frames;
    // Set when a paint pass's client-window breaks composited the windows
    // this frame; otherwise (an app with no such break) they go on top.
    bool clientLayersComposited = false;
    // Where the held pointer button's press went, so its moves and its
    // release follow it: the shell document, or a client window.
    bool pressToShell = false;
    bool pressToClient = false;
    // The pointer is over a client surface (its cursor is the client's).
    bool pointerOnClient = false;

    // The shell page's drag carried to the clients (Engine::startShellDrag):
    // the compositor's id for it (0: none), whether the pointer is over a
    // client (which then has the drag) or the shell (the page's own drag
    // events), and the label drawn at the pointer, premultiplied BGRA with
    // the pixel under the pointer at (hotX, hotY).
    uint64_t shellDrag = 0;
    bool shellDragOverClient = false;
    std::vector<uint8_t> shellDragIcon;
    int shellDragIconW = 0, shellDragIconH = 0;
    int shellDragHotX = 0, shellDragHotY = 0;

    // DRM pacing, flip tracking, and KMS hardware cursor plane state.
    double workPeakMs = 0.0;
    uint64_t flipFrame = 0;
    std::string hwCursorKey;
    bool hwCursorFits = false;
    int32_t hwCursorHotX = 0, hwCursorHotY = 0;
};

} // namespace bro::engine
