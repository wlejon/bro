// bro_window_fit_test: a window opening at a kept place shows whole on the
// work area its title bar is on (platform/window_fit.h).

#include "platform/window_fit.h"

#include <cstdio>

using namespace bro::platform;

static int gFailures = 0;

static void expect(const char* what, ClientRect got, ClientRect want)
{
    if (got.x != want.x || got.y != want.y || got.w != want.w || got.h != want.h) {
        std::fprintf(stderr, "FAIL %s: got %d,%d %dx%d, want %d,%d %dx%d\n", what, got.x, got.y, got.w, got.h,
                     want.x, want.y, want.w, want.h);
        ++gFailures;
    }
}

int main()
{
    const WorkArea primary{0, 0, 1920, 1040};       // 1080p less a 40 px taskbar
    const WorkArea right{1920, 0, 2560, 1400};      // a second display to the right
    const FrameBorders frame{31, 8, 8, 8};           // a Windows title bar and borders

    expect("fits already: unchanged", fitOnWorkArea(primary, frame, {100, 100, 1440, 900}), {100, 100, 1440, 900});
    // Kept 2400 wide on the big display, its title bar now on the 1080p one: the
    // close button was past the screen's right edge.
    expect("too wide and tall: shrinks to the area", fitOnWorkArea(primary, frame, {200, 50, 2400, 1300}),
           {8, 31, 1904, 1001});
    expect("hangs off the right: slides back", fitOnWorkArea(primary, frame, {1000, 100, 1440, 900}),
           {472, 100, 1440, 900});
    expect("above the top: title bar back on", fitOnWorkArea(primary, frame, {100, 5, 1440, 900}),
           {100, 31, 1440, 900});
    expect("off the bottom: slides up", fitOnWorkArea(primary, frame, {100, 600, 1440, 900}),
           {100, 132, 1440, 900});
    expect("second display: stays on it", fitOnWorkArea(right, frame, {3000, 200, 1440, 900}),
           {3000, 200, 1440, 900});
    expect("second display, off its right edge", fitOnWorkArea(right, frame, {4000, 200, 1440, 900}),
           {3032, 200, 1440, 900});
    expect("no frame (macOS-style insets of 0)", fitOnWorkArea(primary, {}, {1000, 500, 1440, 900}),
           {480, 140, 1440, 900});
    expect("degenerate area keeps a 1 px window", fitOnWorkArea({0, 0, 10, 10}, frame, {0, 0, 800, 600}),
           {8, 31, 1, 1});

    if (gFailures == 0) std::printf("bro_window_fit_test: all passed\n");
    return gFailures == 0 ? 0 : 1;
}
