// The attached displays on macOS. Positions and sizes are points of the
// desktop, y down from the primary display's top left.
#include "platform/cocoa/cocoa_backend.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <tuple>

namespace bro::platform::cocoa {

namespace {

// 0 where the display has no fixed rate to tell (a built-in panel's mode).
float refreshRate(CGDirectDisplayID id) {
    double hz = 0.0;
    if (CGDisplayModeRef mode = CGDisplayCopyDisplayMode(id)) {
        hz = CGDisplayModeGetRefreshRate(mode);
        CGDisplayModeRelease(mode);
    }
    return static_cast<float>(hz);
}

int rounded(CGFloat v) { return static_cast<int>(std::lround(v)); }

class CocoaDisplays final : public Displays {
public:
    std::vector<DisplayInfo> list(const Window* window) override {
        std::vector<DisplayInfo> result;
        @autoreleasepool {
            const uint32_t current = window ? window->currentDisplay() : 0;
            const uint32_t primary = CGMainDisplayID();
            for (NSScreen* screen in NSScreen.screens) {
                const NSRect full = flipDesktop(screen.frame), work = flipDesktop(screen.visibleFrame);
                DisplayInfo d;
                d.id = displayIdOf(screen);
                d.name = utf8(screen.localizedName);
                d.x = rounded(full.origin.x);
                d.y = rounded(full.origin.y);
                d.width = rounded(full.size.width);
                d.height = rounded(full.size.height);
                d.workX = rounded(work.origin.x);
                d.workY = rounded(work.origin.y);
                d.workWidth = rounded(work.size.width);
                d.workHeight = rounded(work.size.height);
                d.refreshRate = refreshRate(d.id);
                if (d.refreshRate <= 0.0f) d.refreshRate = static_cast<float>(screen.maximumFramesPerSecond);
                d.contentScale = static_cast<float>(screen.backingScaleFactor);
                d.isPrimary = d.id == primary;
                d.isCurrent = d.id == current;
                result.push_back(std::move(d));
            }
        }
        return result;
    }

    std::vector<DisplayModeInfo> fullscreenModes(uint32_t displayId) override {
        std::vector<DisplayModeInfo> result;
        @autoreleasepool {
            NSScreen* screen = screenOf(displayId);
            NSArray* modes = screen ? CFBridgingRelease(CGDisplayCopyAllDisplayModes(displayId, nullptr)) : nil;
            std::set<std::tuple<size_t, size_t, long>, std::greater<>> sizes;  // largest first; hundredths of a Hz
            for (id m in modes) {
                CGDisplayModeRef mode = (__bridge CGDisplayModeRef)m;
                if (!CGDisplayModeIsUsableForDesktopGUI(mode)) continue;
                double hz = CGDisplayModeGetRefreshRate(mode);
                if (hz <= 0.0) hz = static_cast<double>(screen.maximumFramesPerSecond);
                sizes.insert({CGDisplayModeGetWidth(mode), CGDisplayModeGetHeight(mode), std::lround(hz * 100.0)});
            }
            for (const auto& [w, h, hz] : sizes)
                result.push_back({static_cast<int>(w), static_cast<int>(h), static_cast<float>(hz) / 100.0f});
        }
        return result;
    }
};

}  // namespace

uint32_t displayIdOf(NSScreen* screen) {
    return screen ? [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue] : 0;
}

NSScreen* screenOf(uint32_t displayId) {
    for (NSScreen* screen in NSScreen.screens)
        if (displayId && displayIdOf(screen) == displayId) return screen;
    return nil;
}

NSRect flipDesktop(NSRect r) {
    r.origin.y = CGDisplayBounds(CGMainDisplayID()).size.height - NSMaxY(r);
    return r;
}

Displays& displays() {
    static CocoaDisplays d;
    return d;
}

}  // namespace bro::platform::cocoa
