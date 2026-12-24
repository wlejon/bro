#include "platform/wayland/window_frame.h"

#include "platform/evdev_keymap.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::platform::wl {

namespace {

constexpr uint32_t kArgb8888 = 0;  // WL_SHM_FORMAT_ARGB8888
constexpr uint32_t kDoubleClickMs = 400;

browl::CursorShape cursorFor(browl::ResizeEdge edge) {
    using E = browl::ResizeEdge;
    using C = browl::CursorShape;
    switch (edge) {
        case E::Top:
        case E::Bottom: return C::NsResize;
        case E::Left:
        case E::Right: return C::EwResize;
        case E::TopLeft:
        case E::BottomRight: return C::NwseResize;
        case E::TopRight:
        case E::BottomLeft: return C::NeswResize;
        case E::None: break;
    }
    return C::Default;
}

}  // namespace

std::unique_ptr<WindowFrame> WindowFrame::make(browl::Display& display, browl::Window& window) {
    if (!display.has_shm()) return nullptr;
    std::unique_ptr<WindowFrame> f(new WindowFrame(display, window));
    f->bar_ = display.create_subsurface(window);
    if (!f->bar_) return nullptr;
    f->clear_.pool = display.create_shm_pool(4);
    if (f->clear_.pool) f->clear_.pixels = f->clear_.pool->allocate_buffer(1, 1, 4, kArgb8888);
    if (f->clear_.pixels && display.has_viewporter()) f->margin_ = display.create_subsurface(window);
    if (f->margin_) {
        *static_cast<uint32_t*>(f->clear_.pixels->data()) = 0;
        f->margin_->place_below_parent();
        f->margin_->set_position(-kResizeMargin, -kTitleBarHeight - kResizeMargin);
    }
    f->bar_->set_position(0, -kTitleBarHeight);
    return f;
}

void WindowFrame::update(int width, int height, const browl::WindowSnapshot& snap, const std::string& title,
                         bool dark, bool resizable) {
    using namespace browl::window_state;
    const uint32_t tiled = TiledLeft | TiledRight | TiledTop | TiledBottom;
    TitleBarLook next = look_;
    next.width = width;
    next.scale = static_cast<float>(snap.scale120 ? snap.scale120 : 120) / 120.0f;
    // Without a viewport a buffer is a whole multiple of the size it shows at.
    if (!display_.has_viewporter()) next.scale = std::max(1.0f, std::floor(next.scale));
    next.title = title;
    next.dark = dark;
    next.focused = (snap.states & Activated) != 0;
    next.maximized = (snap.states & Maximized) != 0;
    next.square = (snap.states & (Maximized | tiled)) != 0;
    next.canMinimize = (snap.wm_capabilities & browl::wm_capability::Minimize) != 0;
    next.canMaximize = resizable && (snap.wm_capabilities & browl::wm_capability::Maximize) != 0;

    const bool resized = next.width != look_.width || next.scale != look_.scale || buffers_.empty();
    const bool edges = resizable && !next.maximized;
    if (margin_ && (resized || height != height_ || edges != resizable_)) {
        margin_->set_logical_size(width + 2 * kResizeMargin, height + kTitleBarHeight + 2 * kResizeMargin);
        margin_->attach_buffer(edges ? clear_.pixels->wl_buffer_ptr() : nullptr);
        margin_->damage_all();
        margin_->commit();
    }
    height_ = height;
    resizable_ = edges;
    if (next == look_ && !resized) return;
    look_ = std::move(next);
    paint(/*now=*/!resized);
}

void WindowFrame::paint(bool now) {
    const float s = look_.scale;
    const int w = std::max(1, static_cast<int>(std::lround(look_.width * s)));
    const int h = std::max(1, static_cast<int>(std::lround(kTitleBarHeight * s)));
    const float px = titleFontPx(look_);
    const int room = titleTextRoom(look_);
    if (titleOf_ != look_.title || titlePx_ != px || titleRoom_ != room) {
        title_ = paintTitleText(look_.title, px, room);
        titleOf_ = look_.title;
        titlePx_ = px;
        titleRoom_ = room;
    }

    // Buffers of a size gone by go once the compositor has let go of them.
    std::erase_if(buffers_, [&](const Buffer& b) {
        return !b.pixels->is_busy() && (b.pixels->width() != w || b.pixels->height() != h);
    });
    auto free = std::find_if(buffers_.begin(), buffers_.end(), [](const Buffer& b) { return !b.pixels->is_busy(); });
    if (free == buffers_.end()) {
        Buffer b;
        b.pool = display_.create_shm_pool(static_cast<size_t>(w) * h * 4);
        if (b.pool) b.pixels = b.pool->allocate_buffer(w, h, w * 4, kArgb8888);
        if (!b.pixels) return;
        free = buffers_.insert(buffers_.end(), std::move(b));
    }
    paintTitleBar(look_, title_, static_cast<uint32_t*>(free->pixels->data()), w, h);
    free->pixels->set_busy(true);

    // At once when nothing else moves; with the window's next commit when its
    // size does, so the two never show apart.
    if (now) bar_->set_synchronized(false);
    if (!bar_->set_logical_size(look_.width, kTitleBarHeight)) bar_->set_buffer_scale(static_cast<int32_t>(s));
    bar_->attach_buffer(free->pixels->wl_buffer_ptr());
    bar_->damage_all();
    bar_->commit();
    if (now) {
        bar_->set_synchronized(true);
        display_.flush();
    }
}

void WindowFrame::restyle(TitlePart hover, TitlePart pressed) {
    if (hover == look_.hover && pressed == look_.pressed) return;
    look_.hover = hover;
    look_.pressed = pressed;
    paint(/*now=*/true);
}

void WindowFrame::pointerMoved(browl::Seat& seat, browl::SurfaceId id, double x, double y) {
    x_ = x;
    y_ = y;
    if (id != bar_->id()) {
        seat.set_cursor(cursorFor(resizeEdgeAt(look_.width, height_ + kTitleBarHeight, x, y)));
        return;
    }
    seat.set_cursor(browl::CursorShape::Default);
    // A button held down lights up only while the pointer is on it.
    TitlePart part = titlePartAt(look_, x, y);
    if (part == TitlePart::Caption || (look_.pressed != TitlePart::None && part != look_.pressed)) part = TitlePart::None;
    restyle(part, look_.pressed);
}

// (A move takes the pointer away too, so a leave does not end a double click.)
void WindowFrame::pointerLeft() {
    restyle(TitlePart::None, TitlePart::None);
}

WindowFrame::Action WindowFrame::actionOf(TitlePart part) {
    switch (part) {
        case TitlePart::Close: return Action::Close;
        case TitlePart::Minimize: return Action::Minimize;
        case TitlePart::Maximize: return Action::ToggleMaximize;
        default: return Action::None;
    }
}

// The bar itself pressed: the second of a double click maximizes, any other
// takes hold of the window.
WindowFrame::Action WindowFrame::press(browl::Seat& seat, uint32_t serial, uint32_t timeMs) {
    const bool twice = std::exchange(pressedBefore_, true) && timeMs - lastPressMs_ <= kDoubleClickMs;
    lastPressMs_ = timeMs;
    if (twice) {
        pressedBefore_ = false;
        return look_.canMaximize ? Action::ToggleMaximize : Action::None;
    }
    window_.start_move(seat, serial);
    display_.flush();
    return Action::None;
}

WindowFrame::Action WindowFrame::pointerButton(browl::Seat& seat, browl::SurfaceId id, uint32_t button,
                                               bool pressed, uint32_t serial, uint32_t timeMs) {
    if (id != bar_->id()) {
        const browl::ResizeEdge edge = resizeEdgeAt(look_.width, height_ + kTitleBarHeight, x_, y_);
        if (pressed && button == kEvdevBtnLeft && resizable_ && edge != browl::ResizeEdge::None) {
            window_.start_resize(seat, serial, edge);
            display_.flush();
        }
        return Action::None;
    }
    const TitlePart part = titlePartAt(look_, x_, y_);
    if (button == kEvdevBtnRight) {
        if (pressed && part == TitlePart::Caption) {
            window_.show_window_menu(seat, serial, static_cast<int32_t>(x_), static_cast<int32_t>(y_) - kTitleBarHeight);
            display_.flush();
        }
        return Action::None;
    }
    if (button != kEvdevBtnLeft) return Action::None;
    if (pressed) {
        if (part == TitlePart::Caption) return press(seat, serial, timeMs);
        pressedBefore_ = false;
        restyle(part, part);
        return Action::None;
    }
    const TitlePart held = look_.pressed;
    restyle(part == TitlePart::Caption ? TitlePart::None : part, TitlePart::None);
    return held == part ? actionOf(held) : Action::None;
}

WindowFrame::Action WindowFrame::touchDown(browl::Seat& seat, browl::SurfaceId id, double x, double y,
                                           uint32_t serial, uint32_t timeMs) {
    if (id != bar_->id()) {
        const browl::ResizeEdge edge = resizeEdgeAt(look_.width, height_ + kTitleBarHeight, x, y);
        if (resizable_ && edge != browl::ResizeEdge::None) window_.start_resize(seat, serial, edge);
        display_.flush();
        return Action::None;
    }
    const TitlePart part = titlePartAt(look_, x, y);
    return part == TitlePart::Caption ? press(seat, serial, timeMs) : actionOf(part);
}

}  // namespace bro::platform::wl
