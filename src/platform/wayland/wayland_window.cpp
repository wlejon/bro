#include "platform/wayland/wayland_window.h"

#include "platform/clipboard_html.h"
#include "platform/linux/linux_services.h"
#include "platform/window_system.h"

#include "util/log.h"
#include "util/time.h"

#include "broimage/decode.h"

// VK_KHR_wayland_surface without wayland-client.h: the create info only
// carries the two pointers.
struct wl_display;
struct wl_surface;
#include <vulkan/vulkan_wayland.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace bro::platform::wl {

namespace {

// The states whose size is the compositor's to say.
constexpr uint32_t kPinned = browl::window_state::Maximized | browl::window_state::Fullscreen |
                             browl::window_state::TiledLeft | browl::window_state::TiledRight |
                             browl::window_state::TiledTop | browl::window_state::TiledBottom;

browl::CursorShape browlCursor(CursorShape s) {
    using B = browl::CursorShape;
    switch (s) {
        case CursorShape::Default:    return B::Default;
        case CursorShape::Pointer:    return B::Pointer;
        case CursorShape::Text:       return B::Text;
        case CursorShape::Move:       return B::Move;
        case CursorShape::Crosshair:  return B::Crosshair;
        case CursorShape::Wait:       return B::Wait;
        case CursorShape::Progress:   return B::Progress;
        case CursorShape::NotAllowed: return B::NotAllowed;
        case CursorShape::ResizeEW:   return B::EwResize;
        case CursorShape::ResizeNS:   return B::NsResize;
        case CursorShape::ResizeNESW: return B::NeswResize;
        case CursorShape::ResizeNWSE: return B::NwseResize;
        case CursorShape::None:       return B::Hidden;
        case CursorShape::Count_:     break;
    }
    return B::Default;
}

}  // namespace

browl::CursorShape toBrowlCursor(CursorShape s) { return browlCursor(s); }

WaylandWindow::WaylandWindow(Connection& conn, const WindowConfig& cfg)
    : conn_(conn), title_(cfg.title), width_(cfg.width), height_(cfg.height),
      resizable_(cfg.resizable), borderless_(cfg.borderless), alwaysOnTop_(cfg.alwaysOnTop),
      transparent_(cfg.transparent && cfg.backend == GraphicsBackend::Vulkan),
      vsyncPref_(cfg.vsync), backend_(cfg.backend) {
    browl::WindowConfig wc;
    wc.title = cfg.title;
    wc.app_id = cfg.appId;
    wc.server_side_decorations = !cfg.borderless;
    wc.mapped = !cfg.hidden;
    window_ = conn_.display().create_window(wc);
    if (!window_) throw std::runtime_error("the Wayland compositor would not make a window");

    logicalW_ = static_cast<int>(std::max<uint32_t>(1, cfg.width));
    logicalH_ = static_cast<int>(std::max<uint32_t>(1, cfg.height));
    conn_.addWindow(this);
    if (!resizable_) applyResizable();
    // Placement (cfg.x/y, displayId, fitToWorkArea) is the compositor's on
    // Wayland: a client cannot place its windows.
    if (window_->mapped()) waitForConfigure();
    updateLogicalSize();

    LOG_INFO("Created Wayland window \"%s\" (%dx%d logical, scale %.2f) with %s", title_.c_str(),
             logicalW_, logicalH_, scale120_ / 120.0,
             backend_ == GraphicsBackend::Vulkan ? "Vulkan" : "software presentation");
}

WaylandWindow::~WaylandWindow() {
    if (relative_) {
        if (browl::Seat* seat = conn_.seat()) seat->unlock_pointer();
    }
    conn_.removeWindow(this);
    keepAwake_.reset();
    askedAwake_.reset();
    frame_.reset();
    window_.reset();
    conn_.display().flush();
}

bool WaylandWindow::setKeepAwake(bool on) {
    if (on == (askedAwake_ != nullptr)) return true;
    askedAwake_ = on ? conn_.display().create_idle_inhibitor(window_->wl_surface_ptr()) : nullptr;
    conn_.display().flush();
    return !on || askedAwake_ != nullptr;
}

void WaylandWindow::waitForConfigure() {
    // The first configure says the size (and that a buffer may be attached).
    const double deadline = util::currentTimeMs() + 2000.0;
    while (!window_->snapshot().configured && util::currentTimeMs() < deadline) conn_.pump(20);
    if (!window_->snapshot().configured) LOG_WARN("Wayland: no configure for window \"%s\" within 2 s", title_.c_str());
    spendLaunchToken();
}

void WaylandWindow::spendLaunchToken() {
    if (launchTokenSpent_) return;
    launchTokenSpent_ = true;
    // The first window to map spends the token this process was launched
    // with: the launcher asked for it to come up focused.
    static bool spent = false;
    if (spent) return;
    spent = true;
    const std::string& token = launchActivationToken();
    if (!token.empty()) conn_.display().activate(token, window_->wl_surface_ptr());
}

bool WaylandWindow::applyConfigure(const browl::WindowSnapshot& snap) {
    bool changed = false;
    // Whether the frame is ours decides how much of the size is the page's.
    using namespace browl::window_state;
    const bool wantFrame = !borderless_ && !(snap.states & Fullscreen) &&
                           snap.decoration != browl::DecorationMode::ServerSide;
    const bool reframed = wantFrame != (frame_ != nullptr);
    if (reframed) {
        frame_ = wantFrame ? WindowFrame::make(conn_.display(), *window_) : nullptr;
        framed_ |= frame_ != nullptr;
    }
    const browl::Size size = snap.configured_size;
    const int contentH = std::max(1, size.height - barHeight());
    if (size.width > 0 && size.height > 0 && (size.width != logicalW_ || contentH != logicalH_)) {
        logicalW_ = size.width;
        logicalH_ = contentH;
        changed = true;
    }
    if (reframed) {
        applyResizable();
        updateLogicalSize();
    }
    // The display stays on while the window fills it, and only then.
    const bool awake = (snap.states & Fullscreen) && !(snap.states & Suspended);
    if (awake != (keepAwake_ != nullptr))
        keepAwake_ = awake ? conn_.display().create_idle_inhibitor(window_->wl_surface_ptr()) : nullptr;
    const uint32_t nextScale = snap.scale120 ? snap.scale120 : 120;
    if (nextScale != scale120_) {
        scale120_ = nextScale;
        scaleChanged_ = true;
        changed = true;
    }
    if (changed) {
        updateLogicalSize();
        resized_ = true;
    }
    if (snap.states & Activated) minimized_ = false;
    updateFrame();
    return changed;
}

bool WaylandWindow::applyScale(uint32_t scale120) {
    if (!scale120 || scale120 == scale120_) return false;
    scale120_ = scale120;
    updateLogicalSize();
    updateFrame();
    scaleChanged_ = true;
    return true;
}

void WaylandWindow::updateFrame() {
    if (frame_) frame_->update(logicalW_, logicalH_, window_->snapshot(), title_, portalColorScheme() == 1, resizable_);
}

void WaylandWindow::updateLogicalSize() {
    if (conn_.display().has_viewporter()) {
        // Any buffer size shows at the logical size: the drawable can follow
        // a fractional scale exactly.
        window_->set_logical_size(logicalW_, logicalH_);
    } else {
        window_->set_buffer_scale(std::max(1, static_cast<int>(scale120_ / 120)));
    }
    // The window is its content and the bar, not the margin around them.
    if (framed_) window_->set_window_geometry({0, -barHeight(), logicalW_, logicalH_ + barHeight()});
}

// --- Presentation ---

bool WaylandWindow::createVulkanSurface(VkInstance instance, VkSurfaceKHR* surface) {
    auto create = reinterpret_cast<PFN_vkCreateWaylandSurfaceKHR>(
        vkGetInstanceProcAddr(instance, "vkCreateWaylandSurfaceKHR"));
    if (!create) {
        LOG_ERROR("Vulkan: vkCreateWaylandSurfaceKHR unavailable (VK_KHR_wayland_surface not enabled?)");
        return false;
    }
    VkWaylandSurfaceCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
    info.display = conn_.display().wl_display_ptr();
    info.surface = window_->wl_surface_ptr();
    const VkResult r = create(instance, &info, nullptr, surface);
    if (r != VK_SUCCESS) {
        LOG_ERROR("vkCreateWaylandSurfaceKHR failed: %d", static_cast<int>(r));
        return false;
    }
    return true;
}

void WaylandWindow::beforePresent(uint64_t tag) {
    // The frame callback paces the loop (waitForFrame) when presents are
    // vsynced; an unthrottled loop (vsync off) has nothing to wait for.
    const browl::RequestId frame = vsyncPref_ ? conn_.display().request_frame_callback(window_->wl_surface_ptr()) : 0;
    const browl::RequestId id = conn_.display().request_presentation_feedback(window_->wl_surface_ptr());
    std::lock_guard<std::mutex> lock(presentMu_);
    frameRequest_ = frame;
    if (id) {
        if (pendingFeedback_.size() > 512) pendingFeedback_.clear();
        pendingFeedback_[id] = tag;
    }
}

bool WaylandWindow::holdFrame() {
    // Without vsync nothing paces the loop but the present.
    if (!vsyncPref_ || !window_) return false;
    const browl::RequestId frame = conn_.display().request_frame_callback(window_->wl_surface_ptr());
    if (!frame) return false;
    {
        std::lock_guard<std::mutex> lock(presentMu_);
        frameRequest_ = frame;
    }
    // A commit with nothing attached: the compositor keeps the buffer it has
    // and answers the frame callback when it would have shown a new one.
    window_->commit();
    conn_.display().flush();
    return true;
}

bool WaylandWindow::startDrag(const DragSource& drag) {
    browl::Seat* seat = conn_.seat();
    if (!seat || !window_ || drag.data.empty()) return false;
    browl::SelectionContents contents;
    contents.reserve(drag.data.size());
    for (const auto& [mime, bytes] : drag.data) {
        const std::string data = mime == "text/html" ? markupOffered(bytes) : bytes;
        contents.emplace_back(mime, std::vector<uint8_t>(data.begin(), data.end()));
    }
    browl::Seat::DragIcon icon;
    const bool hasIcon = drag.iconWidth > 0 && drag.iconHeight > 0 &&
                         drag.iconBgra.size() >= static_cast<size_t>(drag.iconWidth) * drag.iconHeight * 4;
    if (hasIcon) {
        icon.width = drag.iconWidth;
        icon.height = drag.iconHeight;
        icon.pixels = drag.iconBgra;  // premultiplied BGRA is wl_shm ARGB8888 in memory
        icon.hotspot_x = drag.hotX;
        icon.hotspot_y = drag.hotY;
    }
    uint32_t actions = 0;
    if (drag.allowCopy) actions |= browl::dnd_action::Copy;
    if (drag.allowMove) actions |= browl::dnd_action::Move;
    if (!seat->start_drag(window_->wl_surface_ptr(), std::move(contents), hasIcon ? &icon : nullptr,
                          actions ? actions : browl::dnd_action::Copy))
        return false;
    conn_.ownDrag = true;
    return true;
}

void WaylandWindow::frameDone(browl::RequestId request) {
    std::lock_guard<std::mutex> lock(presentMu_);
    if (request == frameRequest_) {
        frameRequest_ = 0;
        earlyFrame_ = false;
    }
}

bool WaylandWindow::waitForFrame(double timeoutMs) {
    const double until = util::currentTimeMs() + timeoutMs;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(presentMu_);
            if (!frameRequest_) return true;
            // Input (or a configure) while waiting: one frame now, rather
            // than at the next callback, so its answer reaches the
            // compositor in time for the compositor's next frame. One per
            // callback: input streaming in (pointer motion) still paces at
            // the compositor's rate. (The present does not block: the
            // swapchain is MAILBOX where this paces, pacesPresents.)
            if (!earlyFrame_ && conn_.frameWorthyPending()) {
                earlyFrame_ = true;
                return true;
            }
        }
        // Hidden (suspended): the compositor answers nothing until shown.
        if (conn_.lost() || isMinimized()) break;
        const double left = until - util::currentTimeMs();
        if (left <= 0.0) break;
        conn_.pump(std::max(1, static_cast<int>(std::ceil(left))));
    }
    // Not answered (a compositor that stopped drawing the window without
    // saying so): give up on this one; the present paces as it can.
    std::lock_guard<std::mutex> lock(presentMu_);
    frameRequest_ = 0;
    return false;
}

void WaylandWindow::addPresentation(const browl::PresentationFeedbackEvent& ev) {
    std::lock_guard<std::mutex> lock(presentMu_);
    auto it = pendingFeedback_.find(ev.request);
    if (it == pendingFeedback_.end()) return;
    PresentedFrame f;
    f.tag = it->second;
    f.presented = ev.presented;
    f.presentedMs = static_cast<double>(ev.time_ns) / 1e6;
    f.refreshMs = static_cast<double>(ev.refresh_ns) / 1e6;
    f.sequence = ev.sequence;
    pendingFeedback_.erase(it);
    presented_.push_back(f);
    // A consumer that never asks must not grow this without bound.
    if (presented_.size() > 512) presented_.erase(presented_.begin(), presented_.begin() + 256);
}

std::vector<PresentedFrame> WaylandWindow::takePresentedFrames() {
    std::lock_guard<std::mutex> lock(presentMu_);
    std::vector<PresentedFrame> out;
    out.swap(presented_);
    return out;
}

bool WaylandWindow::reportsPresentation() const { return conn_.display().has_presentation(); }

// --- Geometry ---

void WaylandWindow::getSize(int& w, int& h) const {
    w = logicalW_;
    h = logicalH_;
}

void WaylandWindow::getSizeInPixels(int& w, int& h) const {
    const float d = getPixelDensity();
    w = std::max(1, static_cast<int>(std::lround(logicalW_ * d)));
    h = std::max(1, static_cast<int>(std::lround(logicalH_ * d)));
}

float WaylandWindow::getPixelDensity() const {
    if (conn_.display().has_viewporter()) return static_cast<float>(scale120_) / 120.0f;
    return static_cast<float>(std::max<uint32_t>(1, scale120_ / 120));
}

float WaylandWindow::getDisplayScale() const { return static_cast<float>(scale120_) / 120.0f; }

void WaylandWindow::setWindowSize(uint32_t width, uint32_t height) {
    width_ = width;
    height_ = height;
    // The client picks its own size unless the compositor pinned it: the
    // next commit shows it.
    if (window_->snapshot().states & kPinned) return;
    const int w = std::max(1, static_cast<int>(width)), h = std::max(1, static_cast<int>(height));
    if (w == logicalW_ && h == logicalH_) return;
    logicalW_ = w;
    logicalH_ = h;
    if (!resizable_) applyResizable();
    updateLogicalSize();
    updateFrame();
    resized_ = true;
}

void WaylandWindow::setPosition(int, int) {}  // the compositor places windows

void WaylandWindow::getPosition(int& x, int& y) const { x = y = 0; }

void WaylandWindow::setMinimumSize(int w, int h) {
    minW_ = std::max(0, w);
    minH_ = std::max(0, h);
    if (resizable_) applyResizable();
}

void WaylandWindow::getMinimumSize(int& w, int& h) const {
    w = minW_;
    h = minH_;
}

void WaylandWindow::setMaximumSize(int w, int h) {
    maxW_ = std::max(0, w);
    maxH_ = std::max(0, h);
    if (resizable_) applyResizable();
}

void WaylandWindow::getMaximumSize(int& w, int& h) const {
    w = maxW_;
    h = maxH_;
}

void WaylandWindow::applyResizable() {
    // A fixed size is min == max (what xdg-shell has for "not resizable").
    if (resizable_) setSizeLimits(minW_, minH_, maxW_, maxH_);
    else setSizeLimits(logicalW_, logicalH_, logicalW_, logicalH_);
}

// The page's limits as the window's, which has the bar on top; 0 is none.
void WaylandWindow::setSizeLimits(int minW, int minH, int maxW, int maxH) {
    const int bar = barHeight();
    if (bar) {
        minW = std::max(minW, kTitleBarMinWidth);
        if (maxW) maxW = std::max(maxW, minW);
        minH = std::max(minH, 1);
    }
    window_->set_min_size(minW, minH ? minH + bar : 0);
    window_->set_max_size(maxW, maxH ? maxH + bar : 0);
}

// --- Style and state ---

void WaylandWindow::setTitle(const std::string& title) {
    title_ = title;
    window_->set_title(title);
    updateFrame();
}

void WaylandWindow::setOpacity(float opacity) {
    // xdg-shell has no window opacity; record the request (it reads back).
    opacity_ = std::clamp(opacity, 0.0f, 1.0f);
}

void WaylandWindow::setResizable(bool resizable) {
    resizable_ = resizable;
    applyResizable();
    updateFrame();
}

void WaylandWindow::setBorderless(bool borderless) {
    borderless_ = borderless;
    window_->set_server_side_decorations(!borderless);
    // A compositor with no say in it configures nothing: the frame comes and
    // goes here, and the window keeps the size it was given.
    browl::WindowSnapshot snap = window_->snapshot();
    if (snap.configured && snap.decoration == browl::DecorationMode::Unknown) {
        if (!(snap.states & kPinned)) snap.configured_size = {};
        applyConfigure(snap);
    }
}

void WaylandWindow::setFullscreen(bool fullscreen) { window_->set_fullscreen(fullscreen); }

bool WaylandWindow::isFullscreen() const {
    return (window_->snapshot().states & browl::window_state::Fullscreen) != 0;
}

void WaylandWindow::minimize() {
    window_->set_minimized();
    // Wayland never says a window was minimized; it is until it is activated.
    if (!minimized_) {
        minimized_ = true;
        minimizedNow_ = true;
    }
}

void WaylandWindow::maximize() { window_->set_maximized(true); }

void WaylandWindow::restore() {
    const uint32_t states = window_->snapshot().states;
    if (states & browl::window_state::Fullscreen) window_->set_fullscreen(false);
    else if (states & browl::window_state::Maximized) window_->set_maximized(false);
    if (minimized_) raise();
}

bool WaylandWindow::isMaximized() const {
    return (window_->snapshot().states & browl::window_state::Maximized) != 0;
}

void WaylandWindow::show() {
    if (window_->mapped()) return;
    window_->map();
    waitForConfigure();
    updateLogicalSize();
    updateFrame();
}

void WaylandWindow::hide() {
    if (!window_->mapped()) return;
    window_->unmap();
    conn_.display().flush();
}

void WaylandWindow::sync() {
    conn_.roundtrip();
    conn_.roundtrip();
}

void WaylandWindow::raise() { conn_.activate(this, conn_.takePendingToken()); }

bool WaylandWindow::flash(bool on) {
    if (on) conn_.requestAttention(this);
    return true;
}

void WaylandWindow::setIcon(const std::string& pngPath) {
    broimage::Image img;
    std::string err;
    if (!broimage::decode_file(pngPath, img, &err)) {
        LOG_INFO("Window icon: could not load '%s' (%s)", pngPath.c_str(), err.c_str());
        return;
    }
    setIconPixels(img.width, img.height, img.pixels.data());
}

bool WaylandWindow::setIconPixels(int width, int height, const uint8_t* rgba) {
    if (width <= 0 || height <= 0 || !rgba) return false;
    if (!window_->has_icon_protocol()) return false;
    if (width == height) return window_->set_icon(width, height, rgba);
    // xdg-toplevel-icon wants a square: center the image on a clear one.
    const int side = std::max(width, height);
    std::vector<uint8_t> square(static_cast<size_t>(side) * side * 4, 0);
    const int ox = (side - width) / 2, oy = (side - height) / 2;
    for (int y = 0; y < height; ++y)
        std::memcpy(&square[(static_cast<size_t>(y + oy) * side + ox) * 4],
                    rgba + static_cast<size_t>(y) * width * 4, static_cast<size_t>(width) * 4);
    return window_->set_icon(side, side, square.data());
}

// --- Displays ---

uint32_t WaylandWindow::currentDisplay() const {
    const auto snap = window_->snapshot();
    return snap.outputs.empty() ? 0 : snap.outputs.front();
}

bool WaylandWindow::moveToDisplay(uint32_t displayId) {
    // A Wayland client cannot place its window; report whether it exists.
    return conn_.display().output_by_id(displayId) != nullptr;
}

// --- Click-through ---

bool WaylandWindow::setClickThrough(bool on) {
    if (on && !transparent_) return false;
    if (clickThrough_ == on) return true;
    clickThrough_ = on;
    applyInputRegion();
    return true;
}

void WaylandWindow::setInputRegion(const std::vector<WindowRect>& rects) {
    if (rects == inputRegion_) return;
    inputRegion_ = rects;
    if (clickThrough_) applyInputRegion();
}

void WaylandWindow::applyInputRegion() {
    if (!window_) return;
    if (clickThrough_) {
        // Surface-local logical px, which are the engine's window coordinates.
        std::vector<browl::Rect> wl;
        wl.reserve(inputRegion_.size());
        for (const WindowRect& r : inputRegion_) wl.push_back(browl::Rect{r.x, r.y, r.w, r.h});
        window_->set_input_region(wl);
    } else {
        window_->reset_input_region();
    }
    // Surface state is double-buffered: a bare commit (as holdFrame makes)
    // applies it now rather than with the next present.
    window_->commit();
    conn_.display().flush();
}

NativeHandle WaylandWindow::nativeHandle() const {
    NativeHandle h;
    h.kind = NativeHandle::Kind::Wayland;
    h.waylandDisplay = conn_.display().wl_display_ptr();
    h.waylandSurface = window_->wl_surface_ptr();
    return h;
}

// --- TextInput ---

void WaylandWindow::start() {
    if (textInputActive_) return;
    textInputActive_ = true;
    browl::Seat* seat = conn_.seat();
    if (seat && seat->has_text_input() && seat->keyboard_focus() == window_->id())
        seat->enable_text_input();
}

void WaylandWindow::stop() {
    if (!textInputActive_) return;
    textInputActive_ = false;
    browl::Seat* seat = conn_.seat();
    if (seat && seat->text_input_enabled() && seat->keyboard_focus() == window_->id())
        seat->disable_text_input();
}

void WaylandWindow::setArea(int x, int y, int w, int h, int cursor) {
    (void)w;
    browl::Seat* seat = conn_.seat();
    if (!seat || !seat->text_input_enabled()) return;
    seat->set_text_input_cursor_rect(browl::Rect{x + cursor, y, 1, std::max(1, h)});
}

// --- Cursor ---

void WaylandWindow::setShape(CursorShape shape) {
    if (shape == cursorShape_) return;
    cursorShape_ = shape;
    browl::Seat* seat = conn_.seat();
    // The seat shows one cursor: this window's, while the pointer is on it
    // (the EventLoop applies a window's shape as the pointer enters it).
    if (seat && seat->pointer_focus() == window_->id() && !relative_)
        seat->set_cursor(browlCursor(shape));
}

void WaylandWindow::setRelativeMode(bool enabled) {
    if (enabled == relative_) return;
    browl::Seat* seat = conn_.seat();
    if (!seat) return;
    if (enabled) {
        if (!seat->lock_pointer(window_->wl_surface_ptr())) {
            LOG_INFO("Wayland: pointer lock unavailable (no pointer constraints / relative pointer)");
            return;
        }
        relative_ = true;
        seat->set_cursor(browl::CursorShape::Hidden);
    } else {
        seat->unlock_pointer();
        relative_ = false;
        seat->set_cursor(browlCursor(cursorShape_));
    }
}

void WaylandWindow::warp(float x, float y) {
    if (browl::Seat* seat = conn_.seat()) seat->warp_pointer(window_->wl_surface_ptr(), x, y);
}

}  // namespace bro::platform::wl
