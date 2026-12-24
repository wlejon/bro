// bro_title_bar_test: the title bar bro draws itself (platform/wayland/
// title_bar.h): what is under a point of it, which edge a press beside the
// window takes hold of, and that what it paints is where the hits are.
#include "platform/wayland/title_bar.h"

#include <cstdio>
#include <vector>

using namespace bro::platform;
using namespace bro::platform::wl;
using browl::ResizeEdge;

static int gFailures = 0;

static void expect(const char* what, bool ok)
{
    if (ok) return;
    std::fprintf(stderr, "FAIL %s\n", what);
    ++gFailures;
}

static uint32_t at(const std::vector<uint32_t>& p, int w, double x, double y, float scale)
{
    return p[static_cast<size_t>(y * scale) * static_cast<size_t>(w) + static_cast<size_t>(x * scale)];
}

int main()
{
    TitleBarLook look;
    look.width = 400;
    const double mid = kTitleBarHeight / 2.0;
    expect("the corner closes", titlePartAt(look, 399.9, 0) == TitlePart::Close);
    expect("then maximize", titlePartAt(look, 400 - 22 - 36, mid) == TitlePart::Maximize);
    expect("then minimize", titlePartAt(look, 400 - 22 - 72, mid) == TitlePart::Minimize);
    expect("the rest is the bar", titlePartAt(look, 10, mid) == TitlePart::Caption);
    expect("below it is nothing", titlePartAt(look, 10, kTitleBarHeight) == TitlePart::None);
    look.canMaximize = false;
    expect("no maximize: minimize moves up", titlePartAt(look, 400 - 22 - 36, mid) == TitlePart::Minimize);
    look.canMinimize = false;
    expect("close alone", titlePartAt(look, 400 - 22 - 36, mid) == TitlePart::Caption);
    look.canMaximize = look.canMinimize = true;
    look.width = kTitleBarMinWidth;
    expect("the narrowest bar still has something to hold", titlePartAt(look, 2, mid) == TitlePart::Caption);
    expect("and no room for a negative title", titleTextRoom(look) == 0);

    // A 300 x 200 window: its margin's surface is 316 x 216.
    const double m = kResizeMargin;
    expect("left", resizeEdgeAt(300, 200, 3, 100) == ResizeEdge::Left);
    expect("right", resizeEdgeAt(300, 200, m + 300 + 1, 100) == ResizeEdge::Right);
    expect("top", resizeEdgeAt(300, 200, 150, 1) == ResizeEdge::Top);
    expect("bottom", resizeEdgeAt(300, 200, 150, m + 200 + 1) == ResizeEdge::Bottom);
    expect("top left", resizeEdgeAt(300, 200, 2, 12) == ResizeEdge::TopLeft);
    expect("top right", resizeEdgeAt(300, 200, m + 299, 2) == ResizeEdge::TopRight);
    expect("bottom left", resizeEdgeAt(300, 200, 2, m + 199) == ResizeEdge::BottomLeft);
    expect("bottom right", resizeEdgeAt(300, 200, m + 301, m + 201) == ResizeEdge::BottomRight);
    expect("the window itself", resizeEdgeAt(300, 200, m, m) == ResizeEdge::None);
    expect("outside", resizeEdgeAt(300, 200, 316, 100) == ResizeEdge::None);

    for (const float scale : {1.0f, 1.5f, 2.0f}) {
        look = {};
        look.width = 400;
        look.scale = scale;
        const int w = static_cast<int>(400 * scale), h = static_cast<int>(kTitleBarHeight * scale);
        std::vector<uint32_t> plain(static_cast<size_t>(w) * h), hover = plain, square = plain;
        paintTitleBar(look, {}, plain.data(), w, h);
        const uint32_t back = at(plain, w, 200, mid, scale);
        expect("the bar is opaque", back >> 24 == 0xff);
        expect("its corners are clear", plain[0] == 0 && plain[static_cast<size_t>(w) - 1] == 0);
        expect("the close button's cross", at(plain, w, 400 - 22, mid, scale) != back);
        expect("premultiplied", [&] {
            for (const uint32_t p : plain)
                for (int s : {0, 8, 16})
                    if (((p >> s) & 0xff) > p >> 24) return false;
            return true;
        }());
        look.hover = TitlePart::Minimize;
        paintTitleBar(look, {}, hover.data(), w, h);
        expect("the pointer lights its button", at(hover, w, 400 - 22 - 72, mid - 8, scale) != back);
        expect("and no other", at(hover, w, 400 - 22 - 36, mid - 8, scale) == back);
        look.square = true;
        paintTitleBar(look, {}, square.data(), w, h);
        expect("square when it fills the screen", square[0] >> 24 == 0xff);
    }

    if (gFailures) return 1;
    std::printf("bro_title_bar_test: all passed\n");
    return 0;
}
