// Progress on macOS: a bar across the foot of the app's icon in the Dock.
#include "platform/cocoa/cocoa_backend.h"
#include "platform/desktop_progress.h"

@interface BroDockProgress : NSView
@property(nonatomic) bro::platform::desktop::ProgressState state;
@property(nonatomic) int value;
@end

@implementation BroDockProgress
- (void)drawRect:(NSRect)dirty {
    using bro::platform::desktop::ProgressState;
    [NSApp.applicationIconImage drawInRect:self.bounds];
    const CGFloat w = self.bounds.size.width, h = self.bounds.size.height;
    const NSRect track = NSMakeRect(w * 0.08, h * 0.10, w * 0.84, h * 0.11);
    const auto pill = [](NSRect r) {
        const CGFloat radius = r.size.height / 2;
        return [NSBezierPath bezierPathWithRoundedRect:r xRadius:radius yRadius:radius];
    };
    [[NSColor colorWithWhite:0 alpha:0.65] setFill];
    [pill(track) fill];
    NSRect in = NSInsetRect(track, h * 0.018, h * 0.018);
    NSColor* color = self.state == ProgressState::Error    ? NSColor.systemRedColor
                     : self.state == ProgressState::Paused ? NSColor.systemYellowColor
                                                           : NSColor.whiteColor;
    [NSGraphicsContext saveGraphicsState];
    [pill(in) addClip];
    [color setFill];
    if (self.state == ProgressState::Indeterminate) {
        // How far is not known: stripes, the whole way.
        const CGFloat step = in.size.height * 1.6;
        for (CGFloat x = in.origin.x - step; x < NSMaxX(in); x += step) {
            NSBezierPath* stripe = [NSBezierPath bezierPath];
            [stripe moveToPoint:NSMakePoint(x, in.origin.y)];
            [stripe lineToPoint:NSMakePoint(x + step / 2, in.origin.y)];
            [stripe lineToPoint:NSMakePoint(x + step / 2 + in.size.height, NSMaxY(in))];
            [stripe lineToPoint:NSMakePoint(x + in.size.height, NSMaxY(in))];
            [stripe fill];
        }
    } else if (self.value > 0) {
        in.size.width = std::max(in.size.height, in.size.width * self.value / 100.0);
        [pill(in) fill];
    }
    [NSGraphicsContext restoreGraphicsState];
}
@end

namespace bro::platform::desktop {

bool showDockProgress(ProgressState state, int value) {
    @autoreleasepool {
        cocoa::setupApplication();
        NSDockTile* tile = NSApp.dockTile;
        if (state == ProgressState::None) {
            tile.contentView = nil;
        } else {
            BroDockProgress* view = (BroDockProgress*)tile.contentView;
            if (![view isKindOfClass:BroDockProgress.class]) {
                view = [[BroDockProgress alloc] initWithFrame:NSMakeRect(0, 0, tile.size.width, tile.size.height)];
                tile.contentView = view;
            }
            view.state = state;
            view.value = value;
        }
        [tile display];
        return true;
    }
}

}  // namespace bro::platform::desktop
