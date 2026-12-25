// The badge on macOS: the Dock tile's own label.
#include "platform/cocoa/cocoa_backend.h"
#include "platform/desktop_badge.h"

namespace bro::platform::desktop {

void showDockBadge(const Badge& badge) {
    @autoreleasepool {
        cocoa::setupApplication();
        NSString* label = nil;
        if (badge.shown) label = badge.count ? [NSString stringWithFormat:@"%llu", (unsigned long long)*badge.count] : @"\u2022";
        NSApp.dockTile.badgeLabel = label;
    }
}

}  // namespace bro::platform::desktop
