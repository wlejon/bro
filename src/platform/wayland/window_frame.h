#pragma once
// The frame bro gives a window the compositor does not: a title bar above it
// (title_bar.h) and an invisible margin around both that starts a resize.
// Both are subsurfaces, so the window's own surface, its swapchain and its
// coordinates are the page's alone. Internal to src/platform/wayland.

#include "platform/wayland/title_bar.h"

#include <browl/browl.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace bro::platform::wl {

class WindowFrame {
public:
    /// Null when the compositor lacks what it takes (wl_subcompositor, wl_shm).
    static std::unique_ptr<WindowFrame> make(browl::Display& display, browl::Window& window);

    /// Show the frame around a content of width x height. What changes with
    /// the size shows with the window's next commit; the rest at once.
    void update(int width, int height, const browl::WindowSnapshot& snap, const std::string& title, bool dark,
                bool resizable);

    bool owns(browl::SurfaceId id) const { return id == bar_->id() || (margin_ && id == margin_->id()); }

    // --- Input on the frame's surfaces ---

    /// What a press or release asks of the window; moves, resizes and the
    /// window menu are the compositor's and already started.
    enum class Action { None, Close, Minimize, ToggleMaximize };

    void pointerMoved(browl::Seat& seat, browl::SurfaceId id, double x, double y);
    void pointerLeft();
    Action pointerButton(browl::Seat& seat, browl::SurfaceId id, uint32_t button, bool pressed, uint32_t serial,
                         uint32_t timeMs);
    Action touchDown(browl::Seat& seat, browl::SurfaceId id, double x, double y, uint32_t serial, uint32_t timeMs);

private:
    WindowFrame(browl::Display& display, browl::Window& window) : display_(display), window_(window) {}
    void paint(bool now);
    void restyle(TitlePart hover, TitlePart pressed);
    Action press(browl::Seat& seat, uint32_t serial, uint32_t timeMs);
    static Action actionOf(TitlePart part);

    browl::Display& display_;
    browl::Window& window_;
    std::unique_ptr<browl::Subsurface> bar_;
    std::unique_ptr<browl::Subsurface> margin_;  // null without wp_viewporter: no resizing by the edges
    TitleBarLook look_;
    TitleText title_;
    float titlePx_ = 0.0f;
    int titleRoom_ = 0;
    std::string titleOf_;
    int height_ = 0;  // the content's
    bool resizable_ = false;
    double x_ = 0.0, y_ = 0.0;
    uint32_t lastPressMs_ = 0;
    bool pressedBefore_ = false;

    struct Buffer {
        std::shared_ptr<browl::ShmPool> pool;
        std::shared_ptr<browl::ShmBuffer> pixels;
    };
    std::vector<Buffer> buffers_;  // painted into in turn, once the compositor is done with them
    Buffer clear_;                 // the margin's one transparent pixel
};

}  // namespace bro::platform::wl
