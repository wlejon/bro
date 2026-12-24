// The cursor shapes on macOS. AppKit has no public cursor for some of the
// CSS ones; those come from the system's own set, which the browsers use too,
// with the nearest public one behind them.
#include "platform/cocoa/cocoa_backend.h"

#include <array>

namespace bro::platform::cocoa {

namespace {

NSCursor* systemCursor(NSString* name, NSCursor* otherwise) {
    NSString* dir = [@"/System/Library/Frameworks/ApplicationServices.framework/Versions/A/Frameworks/"
                     @"HIServices.framework/Versions/A/Resources/cursors" stringByAppendingPathComponent:name];
    NSDictionary* info = [NSDictionary dictionaryWithContentsOfFile:[dir stringByAppendingPathComponent:@"info.plist"]];
    NSImage* image = [[NSImage alloc] initWithContentsOfFile:[dir stringByAppendingPathComponent:@"cursor.pdf"]];
    if (!info || !image.valid) return otherwise;
    // The frames of an animated one are stacked: its first stands for it.
    const NSInteger frames = [info[@"frames"] integerValue];
    if (frames > 1) {
        NSImage* strip = image;
        const NSSize one = NSMakeSize(strip.size.width, floor(strip.size.height / frames));
        image = [NSImage imageWithSize:one
                               flipped:NO
                        drawingHandler:^BOOL(NSRect to) {
                            [strip drawInRect:to
                                     fromRect:NSMakeRect(0, strip.size.height - one.height, one.width, one.height)
                                    operation:NSCompositingOperationCopy
                                     fraction:1];
                            return YES;
                        }];
    }
    return [[NSCursor alloc] initWithImage:image hotSpot:NSMakePoint([info[@"hotx"] doubleValue], [info[@"hoty"] doubleValue])];
}

NSCursor* invisible() {
    NSImage* image = [NSImage imageWithSize:NSMakeSize(16, 16) flipped:NO drawingHandler:^BOOL(NSRect) { return YES; }];
    return [[NSCursor alloc] initWithImage:image hotSpot:NSZeroPoint];
}

NSCursor* make(CursorShape shape) {
    switch (shape) {
        case CursorShape::Pointer:    return NSCursor.pointingHandCursor;
        case CursorShape::Text:       return NSCursor.IBeamCursor;
        case CursorShape::Move:       return systemCursor(@"move", NSCursor.closedHandCursor);
        case CursorShape::Crosshair:  return NSCursor.crosshairCursor;
        case CursorShape::Wait:
        case CursorShape::Progress:   return systemCursor(@"busybutclickable", NSCursor.arrowCursor);
        case CursorShape::NotAllowed: return NSCursor.operationNotAllowedCursor;
        case CursorShape::ResizeEW:   return systemCursor(@"resizeeastwest", NSCursor.resizeLeftRightCursor);
        case CursorShape::ResizeNS:   return systemCursor(@"resizenorthsouth", NSCursor.resizeUpDownCursor);
        case CursorShape::ResizeNESW: return systemCursor(@"resizenortheastsouthwest", NSCursor.crosshairCursor);
        case CursorShape::ResizeNWSE: return systemCursor(@"resizenorthwestsoutheast", NSCursor.crosshairCursor);
        case CursorShape::None:       return invisible();
        default:                      return NSCursor.arrowCursor;
    }
}

}  // namespace

NSCursor* cursorFor(CursorShape shape) {
    static std::array<NSCursor*, static_cast<size_t>(CursorShape::Count_)> made{};
    NSCursor* __strong& cursor = made[static_cast<size_t>(shape)];
    if (!cursor) cursor = make(shape);
    return cursor;
}

}  // namespace bro::platform::cocoa
