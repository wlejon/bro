#pragma once
// The title bar bro draws where the compositor draws none (GNOME): what is
// where, and what it looks like. No Wayland in it; window_frame.h puts it on
// screen.

#include "platform/title_text.h"

#include <browl/types.h>

#include <cstdint>
#include <string>

namespace bro::platform::wl {

inline constexpr int kTitleBarHeight = 34;  // logical px
/// How far outside the window a press still takes hold of its edge.
inline constexpr int kResizeMargin = 8;
/// The narrowest window whose buttons all fit.
inline constexpr int kTitleBarMinWidth = 132;

enum class TitlePart { None, Caption, Minimize, Maximize, Close };

struct TitleBarLook {
    int width = 0;  // logical px
    float scale = 1.0f;
    std::string title;
    bool focused = true;
    bool dark = false;
    bool maximized = false;  // the button restores
    bool square = false;     // the top corners: maximized or tiled
    bool canMinimize = true, canMaximize = true;
    TitlePart hover = TitlePart::None, pressed = TitlePart::None;

    bool operator==(const TitleBarLook&) const = default;
};

/// What is at (x, y) on the bar, in logical px.
TitlePart titlePartAt(const TitleBarLook& look, double x, double y);

/// The edge or corner that (x, y) takes hold of, on the surface that lies
/// around a window of `width` x `height` (bar included) and is kResizeMargin
/// larger on every side. None over the window itself.
browl::ResizeEdge resizeEdgeAt(int width, int height, double x, double y);

/// Paint the bar into `pixels`, w x h of premultiplied ARGB8888: the look's
/// logical size at its scale, rounded.
void paintTitleBar(const TitleBarLook& look, const TitleText& title, uint32_t* pixels, int w, int h);
/// The font size and the widest line paintTitleBar has room for, in pixels.
float titleFontPx(const TitleBarLook& look);
int titleTextRoom(const TitleBarLook& look);

}  // namespace bro::platform::wl
