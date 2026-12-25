// Drag and drop on macOS. A drag the page started leaves its window as an
// NSDraggingSession, with an NSPasteboardItem for what the page set; what
// other applications drop on a window comes in as files or text.
//
// AppKit carries the session from inside the event pump. A window is a drop
// target itself, so inside this application the source offers no operation
// at all, and a release over a window of ours is the page's own drop.
#include "platform/clipboard_html.h"
#include "platform/cocoa/cocoa_window.h"
#include "util/log.h"

#include <cstdlib>
#include <utility>

namespace cocoa = bro::platform::cocoa;
using Kind = cocoa::Event::Kind;

@interface BroDragSource : NSObject <NSDraggingSource>
@property(nonatomic, weak) NSWindow* window;
@property(nonatomic) uint32_t windowId;
@property(nonatomic) NSDragOperation outsideMask;
@property(nonatomic) BOOL inside;
@property(nonatomic) NSPoint last;
@end

namespace {

BroDragSource* g_source = nil;  // the session's source, alive until it ends

void report(Kind kind, uint32_t window, NSPoint at = NSZeroPoint, const char* action = "") {
    cocoa::Event e{};
    e.kind = kind;
    e.window = window;
    e.x = static_cast<float>(at.x);
    e.y = static_cast<float>(at.y);
    e.text = action;
    cocoa::post(std::move(e));
}

const char* actionName(NSDragOperation operation) {
    if (operation & NSDragOperationMove) return "move";
    if (operation & (NSDragOperationCopy | NSDragOperationGeneric)) return "copy";
    if (operation & NSDragOperationLink) return "link";
    return "none";
}

}  // namespace

@implementation BroDragSource

- (NSDragOperation)draggingSession:(NSDraggingSession*)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
    return context == NSDraggingContextOutsideApplication ? self.outsideMask : NSDragOperationNone;
}

// Where in our window a point of the screen is; NO when it is elsewhere or
// another window is on top there.
- (BOOL)windowPointFrom:(NSPoint)screen out:(NSPoint*)out {
    NSWindow* w = self.window;
    if (!w.visible || [NSWindow windowNumberAtPoint:screen belowWindowWithWindowNumber:0] != w.windowNumber) return NO;
    *out = [w.contentView convertPoint:[w convertPointFromScreen:screen] fromView:nil];
    return NSPointInRect(*out, w.contentView.bounds);
}

- (void)draggingSession:(NSDraggingSession*)session movedToPoint:(NSPoint)screenPoint {
    NSPoint p;
    if ([self windowPointFrom:screenPoint out:&p]) {
        if (self.inside && NSEqualPoints(p, self.last)) return;
        self.inside = YES;
        self.last = p;
        report(Kind::OwnDragMotion, self.windowId, p);
    } else if (self.inside) {
        self.inside = NO;
        report(Kind::OwnDragLeave, self.windowId);
    }
}

- (void)draggingSession:(NSDraggingSession*)session
           endedAtPoint:(NSPoint)screenPoint
              operation:(NSDragOperation)operation {
    // Escape ends a drag with no operation too; that is no drop.
    NSEvent* current = NSApp.currentEvent;
    const BOOL escaped = current.type == NSEventTypeKeyDown && current.keyCode == 53;
    NSPoint p;
    if (operation == NSDragOperationNone && !escaped && [self windowPointFrom:screenPoint out:&p])
        report(Kind::OwnDragDrop, self.windowId, p);
    report(Kind::OwnDragEnd, self.windowId, NSZeroPoint, actionName(operation));
    g_source = nil;
}

@end

namespace bro::platform::cocoa {

namespace {

NSImage* dragImage(const DragSource& drag) {
    if (drag.iconWidth <= 0 || drag.iconHeight <= 0 ||
        drag.iconBgra.size() < static_cast<size_t>(drag.iconWidth) * drag.iconHeight * 4)
        return nil;
    NSData* bytes = [NSData dataWithBytes:drag.iconBgra.data() length:static_cast<size_t>(drag.iconWidth) * drag.iconHeight * 4];
    CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)bytes);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    // Premultiplied BGRA in memory is 32-bit little-endian ARGB, alpha first.
    CGImageRef image = CGImageCreate(static_cast<size_t>(drag.iconWidth), static_cast<size_t>(drag.iconHeight), 8, 32,
                                     static_cast<size_t>(drag.iconWidth) * 4, space,
                                     CGBitmapInfo(kCGBitmapByteOrder32Little) | CGBitmapInfo(kCGImageAlphaPremultipliedFirst), provider, nullptr,
                                     false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    if (!image) return nil;
    NSImage* out = [[NSImage alloc] initWithCGImage:image size:NSMakeSize(drag.iconWidth, drag.iconHeight)];
    CGImageRelease(image);
    return out;
}

const std::string* dataOf(const DragSource& drag, const char* mime) {
    for (const auto& [type, bytes] : drag.data)
        if (type == mime) return &bytes;
    return nullptr;
}

// What the page set, as pasteboard items: one per file (Finder takes a file
// an item), the first carrying everything else as well.
NSArray<NSPasteboardItem*>* pasteboardItems(const DragSource& drag, bool& files) {
    NSPasteboardItem* first = [[NSPasteboardItem alloc] init];
    NSMutableArray<NSPasteboardItem*>* items = [NSMutableArray arrayWithObject:first];
    files = false;
    NSString* text = nil;
    if (const std::string* s = dataOf(drag, "text/plain")) text = nsString(*s);
    if (const std::string* list = dataOf(drag, "text/uri-list")) {
        NSString* firstUrl = nil;
        for (NSString* line in [nsString(*list) componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
            NSString* uri = [line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
            if (!uri.length || [uri hasPrefix:@"#"]) continue;
            NSURL* url = [NSURL URLWithString:uri];
            if (url.isFileURL) {
                NSPasteboardItem* item = files ? [[NSPasteboardItem alloc] init] : first;
                [item setString:url.absoluteString forType:NSPasteboardTypeFileURL];
                if (item != first) [items addObject:item];
                files = true;
            } else if (!firstUrl) {
                firstUrl = uri;
            }
        }
        if (firstUrl) {
            [first setString:firstUrl forType:NSPasteboardTypeURL];
            if (!text) text = firstUrl;
        }
    }
    if (text) [first setString:text forType:NSPasteboardTypeString];
    for (const auto& [mime, bytes] : drag.data) {
        // Taken above, and the X11 names the engine adds for text.
        if (mime == "text/plain" || mime == "text/uri-list" || mime == "UTF8_STRING" || mime == "TEXT" ||
            mime == "STRING" || mime == "text/plain;charset=utf-8")
            continue;
        NSPasteboardType type = typeForMime(mime);
        if (!type || [first.types containsObject:type]) continue;
        const std::string data = mime == "text/html" ? markupOffered(bytes) : bytes;
        [first setData:[NSData dataWithBytes:data.data() length:data.size()] forType:type];
    }
    return items;
}

// Test seam: BRO_DRAG_TEST_PASTEBOARD names a pasteboard. The drag is written
// there and ends as a copy, so what the source offers is checked without
// moving anyone's pointer.
bool dragToTestPasteboard(uint32_t window, NSArray<NSPasteboardItem*>* items) {
    const char* name = std::getenv("BRO_DRAG_TEST_PASTEBOARD");
    if (!name || !*name) return false;
    NSPasteboard* board = [NSPasteboard pasteboardWithName:nsString(name)];
    [board clearContents];
    [board writeObjects:items];
    report(Kind::OwnDragLeave, window);
    report(Kind::OwnDragEnd, window, NSZeroPoint, "copy");
    return true;
}

}  // namespace

bool ownDragActive() { return g_source != nil; }

bool startDrag(CocoaWindow& window, const DragSource& drag) {
    if (drag.data.empty() || g_source) return false;
    @autoreleasepool {
        bool files = false;
        NSArray<NSPasteboardItem*>* items = pasteboardItems(drag, files);
        if (dragToTestPasteboard(window.windowId(), items)) {
            dropQueuedPointerEvents();
            window.forgetButtons();
            return true;
        }

        // Where the picture goes: its hot pixel under the pointer.
        NSView* view = window.view();
        const NSPoint inWindow = window.nswindow().mouseLocationOutsideOfEventStream;
        const NSPoint at = [view convertPoint:inWindow fromView:nil];
        NSImage* image = dragImage(drag);
        const NSRect frame = image ? NSMakeRect(at.x - drag.hotX, at.y - drag.hotY, drag.iconWidth, drag.iconHeight)
                                   : NSMakeRect(at.x, at.y, 1, 1);
        NSMutableArray<NSDraggingItem*>* dragging = [NSMutableArray array];
        for (NSPasteboardItem* item in items) {
            NSDraggingItem* d = [[NSDraggingItem alloc] initWithPasteboardWriter:item];
            [d setDraggingFrame:frame contents:image];
            [dragging addObject:d];
        }

        // The event the session starts from: a drag at the pointer, now.
        NSEvent* event = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDragged
                                            location:inWindow
                                       modifierFlags:NSEvent.modifierFlags
                                           timestamp:NSProcessInfo.processInfo.systemUptime
                                        windowNumber:window.nswindow().windowNumber
                                             context:nil
                                         eventNumber:0
                                          clickCount:1
                                            pressure:1.0];
        BroDragSource* source = [[BroDragSource alloc] init];
        source.window = window.nswindow();
        source.windowId = window.windowId();
        source.inside = YES;
        source.last = NSMakePoint(-1, -1);
        // A file goes to Finder as a copy unless only a move is allowed.
        NSDragOperation mask = NSDragOperationNone;
        if (drag.allowCopy) mask |= NSDragOperationCopy;
        if (drag.allowMove && !(files && drag.allowCopy)) mask |= NSDragOperationMove;
        source.outsideMask = mask == NSDragOperationNone ? NSDragOperationCopy : mask;

        NSDraggingSession* session = event ? [view beginDraggingSessionWithItems:dragging event:event source:source] : nil;
        if (!session) return false;
        session.animatesToStartingPositionsOnCancelOrFail = YES;
        g_source = source;
        // The pointer events behind the one that began it are the drag's now.
        dropQueuedPointerEvents();
        window.forgetButtons();
        return true;
    }
}

// --- Drops from other applications ---

NSArray<NSPasteboardType>* droppableTypes() {
    return @[ NSPasteboardTypeFileURL, NSPasteboardTypeURL, NSPasteboardTypeString ];
}

NSDragOperation dropOperation(id<NSDraggingInfo> info) {
    // A drag of our own is the page's (BroDragSource).
    if (ownDragActive() || ![info.draggingPasteboard availableTypeFromArray:droppableTypes()]) return NSDragOperationNone;
    const NSDragOperation offered = info.draggingSourceOperationMask;
    // Never a move, which would have the source delete what the page only read.
    for (NSDragOperation op : {NSDragOperationCopy, NSDragOperationGeneric, NSDragOperationLink})
        if (offered & op) return op;
    return NSDragOperationNone;
}

bool takeDrop(CocoaWindow& window, id<NSDraggingInfo> info, NSPoint at) {
    NSPasteboard* board = info.draggingPasteboard;
    Event e{};
    e.window = window.windowId();
    e.x = static_cast<float>(at.x);
    e.y = static_cast<float>(at.y);
    NSArray<NSURL*>* files = [board readObjectsForClasses:@[ NSURL.class ]
                                                  options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    if (files.count) {
        e.kind = Kind::DropFiles;
        for (NSURL* url in files) e.paths.push_back(utf8(url.path));
    } else {
        NSString* text = [board stringForType:NSPasteboardTypeString];
        if (!text.length) text = [board stringForType:NSPasteboardTypeURL];
        if (!text.length) return false;
        e.kind = Kind::DropText;
        e.text = utf8(text);
    }
    post(std::move(e));
    return true;
}

}  // namespace bro::platform::cocoa
