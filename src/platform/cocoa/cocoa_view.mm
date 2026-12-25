// The content view of a bro window: AppKit's pointer events, the input
// method's text (NSTextInputClient) and drops, into events (cocoa::post);
// and the window's pointer: buttons, wheel, relative mode and the cursor.
#include "platform/cocoa/cocoa_window.h"
#include "platform/desktop_platform.h"

#import <QuartzCore/CAMetalLayer.h>

#include <algorithm>
#include <cmath>

using bro::platform::CocoaWindow;
using bro::platform::CursorShape;
namespace cocoa = bro::platform::cocoa;
using Kind = cocoa::Event::Kind;

namespace {

// How many characters (code points) the first `units` UTF-16 units are.
int32_t characters(NSString* s, NSUInteger units) {
    int32_t n = 0;
    for (NSUInteger i = 0; i < MIN(units, s.length); ++i)
        if (!CFStringIsSurrogateLowCharacter([s characterAtIndex:i])) ++n;
    return n;
}

NSString* plain(id string) { return [string isKindOfClass:NSAttributedString.class] ? [string string] : string; }

int buttonOf(NSEvent* event) {
    switch (event.buttonNumber) {
        case 0: return 1;
        case 1: return 3;
        case 2: return 2;
        case 3: return 4;
        case 4: return 5;
        default: return 0;  // the web names no more
    }
}

// Which end of the pen is over the tablet. AppKit says so once, as it comes
// near, in an event of its own or in a mouse event's subtype.
bool g_eraser = false;

void penCame(NSEvent* event) {
    g_eraser = event.isEnteringProximity && event.pointingDeviceType == NSPointingDeviceTypeEraser;
}

}  // namespace

@implementation BroView {
    NSString* _marked;       // what is being composed; nil: nothing
    NSRange _markedSelected;
    BOOL _inKey;             // the input method has a key: its text waits in _made
    BOOL _command;           // ...and it gave the key back
    std::vector<cocoa::Event> _made;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
// The click that brings the window to the front is the page's too.
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }
- (BOOL)mouseDownCanMoveWindow { return NO; }

// --- The layer frames are presented to ---

- (CALayer*)makeBackingLayer { return self.metal ? [CAMetalLayer layer] : [super makeBackingLayer]; }
- (BOOL)wantsUpdateLayer { return YES; }
- (void)updateLayer {}

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    if (self.owner) self.owner->resized();
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    if (self.owner) self.owner->scaleChanged();
}

// --- The pointer ---

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (self.trackingAreas.count) return;  // one, which follows the view's size
    [self addTrackingArea:[[NSTrackingArea alloc]
                              initWithRect:NSZeroRect
                                   options:NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved |
                                           NSTrackingActiveAlways | NSTrackingInVisibleRect
                                     owner:self
                                  userInfo:nil]];
}

- (void)resetCursorRects {
    if (self.owner) [self addCursorRect:self.bounds cursor:self.owner->currentCursor()];
}

- (void)mouseEntered:(NSEvent*)event { if (self.owner) self.owner->mouseEntered(); }
- (void)mouseExited:(NSEvent*)event { if (self.owner) self.owner->mouseExited(); }
- (void)mouseMoved:(NSEvent*)event { if (self.owner) self.owner->mouseMoved(event); }
- (void)mouseDragged:(NSEvent*)event { [self mouseMoved:event]; }
- (void)rightMouseDragged:(NSEvent*)event { [self mouseMoved:event]; }
- (void)otherMouseDragged:(NSEvent*)event { [self mouseMoved:event]; }
- (void)mouseDown:(NSEvent*)event { if (self.owner) self.owner->mouseButton(1, true, event); }
- (void)mouseUp:(NSEvent*)event { if (self.owner) self.owner->mouseButton(1, false, event); }
- (void)rightMouseDown:(NSEvent*)event { if (self.owner) self.owner->mouseButton(3, true, event); }
- (void)rightMouseUp:(NSEvent*)event { if (self.owner) self.owner->mouseButton(3, false, event); }
- (void)otherMouseDown:(NSEvent*)event { if (self.owner) self.owner->mouseButton(buttonOf(event), true, event); }
- (void)otherMouseUp:(NSEvent*)event { if (self.owner) self.owner->mouseButton(buttonOf(event), false, event); }
- (void)scrollWheel:(NSEvent*)event { if (self.owner) self.owner->wheel(event); }
- (void)tabletProximity:(NSEvent*)event { penCame(event); }

// --- Keys ---
//
// The event loop has queued them already (cocoa::keyEvent): answered here so
// that AppKit does not beep.

- (void)keyDown:(NSEvent*)event {}
- (void)keyUp:(NSEvent*)event {}
- (void)flagsChanged:(NSEvent*)event {}

// --- Text ---

// No input method at all outside text entry: a game's keys are never composed.
- (NSTextInputContext*)inputContext {
    return self.owner && self.owner->takesText() ? [super inputContext] : nil;
}

- (void)takeKey:(NSEvent*)event leftOver:(void (^)(void))leftOver {
    const BOOL was = _marked != nil;
    _inKey = YES;
    _command = NO;
    [self interpretKeyEvents:@[ event ]];
    _inKey = NO;
    const BOOL composing = was || _marked != nil;
    if (!composing) leftOver();
    std::vector<cocoa::Event> made = std::move(_made);
    _made.clear();
    for (cocoa::Event& e : made) cocoa::post(std::move(e));
    if (composing && _command) leftOver();
}

- (void)make:(Kind)kind text:(NSString*)text start:(int32_t)start length:(int32_t)length {
    if (!self.owner) return;
    cocoa::Event e{};
    e.kind = kind;
    e.window = self.owner->windowId();
    e.text = cocoa::utf8(text);
    e.a = start;
    e.b = length;
    if (_inKey) _made.push_back(std::move(e));
    else cocoa::post(std::move(e));  // the character viewer, dictation
}

- (void)insertText:(id)string replacementRange:(NSRange)range {
    NSString* text = plain(string);
    // A key the layout gives a control character is a key, not text.
    const unichar first = text.length == 1 ? [text characterAtIndex:0] : ' ';
    if (text.length && first >= 0x20 && first != 0x7F && !(first >= 0xF700 && first <= 0xF8FF))
        [self make:Kind::Text text:text start:0 length:0];
    [self dropComposition];
}

- (void)setMarkedText:(id)string selectedRange:(NSRange)selected replacementRange:(NSRange)range {
    NSString* text = plain(string);
    if (!text.length) {
        [self dropComposition];
        return;
    }
    _marked = [text copy];
    _markedSelected = selected;
    const int32_t start = characters(text, selected.location);
    [self make:Kind::Editing text:text start:start length:characters(text, NSMaxRange(selected)) - start];
}

- (void)dropComposition {
    if (!_marked) return;
    _marked = nil;
    [self make:Kind::Editing text:@"" start:0 length:0];
}

// What is being composed is text now, as it stands.
- (void)unmarkText {
    if (NSString* text = _marked) [self make:Kind::Text text:text start:0 length:0];
    [self dropComposition];
}

- (void)doCommandBySelector:(SEL)selector { _command = YES; }
- (BOOL)hasMarkedText { return _marked != nil; }
- (NSRange)markedRange { return _marked ? NSMakeRange(0, _marked.length) : NSMakeRange(NSNotFound, 0); }
- (NSRange)selectedRange { return _marked ? _markedSelected : NSMakeRange(0, 0); }
- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText { return @[]; }
- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)range actualRange:(NSRangePointer)actual { return nil; }
- (NSUInteger)characterIndexForPoint:(NSPoint)point { return NSNotFound; }

- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actual {
    if (actual) *actual = range;
    const NSRect caret = self.owner ? self.owner->caretRect() : NSZeroRect;
    return [self.window convertRectToScreen:[self convertRect:caret toView:nil]];
}

// --- Drops ---

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info { return cocoa::dropOperation(info); }
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info { return cocoa::dropOperation(info); }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    return self.owner && cocoa::takeDrop(*self.owner, info, [self convertPoint:info.draggingLocation fromView:nil]);
}

@end

namespace bro::platform {

// --- The pointer ---

void CocoaWindow::mouseEntered() { m_pointerIn = true; }

void CocoaWindow::mouseExited() {
    // Held by a button, the pointer is still the window's.
    if (!m_pointerIn || m_buttons) return;
    m_pointerIn = false;
    cocoa::post(event(Kind::PointerLeft));
}

void CocoaWindow::mouseMoved(NSEvent* ns) {
    if (cocoa::ownDragActive()) return;
    m_pointerIn = true;
    // A release that went elsewhere (a menu, a sheet that opened).
    if (m_buttons && ns.type == NSEventTypeMouseMoved) {
        for (int b = 1; b <= 5; ++b)
            if (m_buttons & (1u << b)) mouseButton(b, false, ns);
    }
    cocoa::Event e = event(Kind::MouseMove);
    if (m_relativeApplied) {
        if (std::exchange(m_warped, false)) return;
        e.x = static_cast<float>(m_pointer.x);
        e.y = static_cast<float>(m_pointer.y);
        e.dx = static_cast<float>(ns.deltaX);
        e.dy = static_cast<float>(ns.deltaY);
        if (e.dx == 0.0f && e.dy == 0.0f) return;
    } else {
        const NSPoint p = [m_view convertPoint:ns.locationInWindow fromView:nil];
        e.x = static_cast<float>(p.x);
        e.y = static_cast<float>(p.y);
        if (m_pointer.x != -1 || m_pointer.y != -1) {
            e.dx = static_cast<float>(p.x - m_pointer.x);
            e.dy = static_cast<float>(p.y - m_pointer.y);
        }
        m_pointer = p;
        penReport(ns, p);
    }
    cocoa::post(std::move(e));
    if (m_clickThrough) followPointer();
}

// Where the mouse was and when, told ahead of the event itself. A tablet's pen
// moves the mouse; its events carry what the pen measured.
void CocoaWindow::penReport(NSEvent* ns, NSPoint at) {
    // Only mouse events have a subtype; another type raises.
    const bool mouse = ns.type == NSEventTypeMouseMoved || (NSEventMaskFromType(ns.type) &
        (NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskLeftMouseDragged |
         NSEventMaskRightMouseDown | NSEventMaskRightMouseUp | NSEventMaskRightMouseDragged |
         NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp | NSEventMaskOtherMouseDragged));
    if (!mouse) return;
    if (ns.subtype == NSEventSubtypeTabletProximity) penCame(ns);
    const bool pen = ns.subtype == NSEventSubtypeTabletPoint;
    PointerSample s;
    s.time = ns.timestamp * 1000.0;
    s.x = static_cast<float>(at.x);
    s.y = static_cast<float>(at.y);
    if (pen) {
        s.device = PointerSample::Device::Pen;
        s.eraser = g_eraser;
        s.pressure = ns.pressure;
        // -1..1 of a right angle, y up.
        s.tiltX = static_cast<float>(ns.tilt.x * 90.0);
        s.tiltY = static_cast<float>(-ns.tilt.y * 90.0);
        const double turn = std::fmod(ns.rotation, 360.0);
        s.twist = static_cast<float>(turn < 0 ? turn + 360.0 : turn);
        s.tangentialPressure = ns.tangentialPressure;
    }
    cocoa::Event e = event(Kind::PointerSamples);
    e.samples.push_back(s);
    cocoa::post(std::move(e));
}

// AppKit sends a drag's events to the view it began in, so one is followed
// out of the window without asking.
void CocoaWindow::mouseButton(int button, bool down, NSEvent* ns) {
    if (!button || cocoa::ownDragActive()) return;
    // Control-click is the right button of a one-button mouse.
    if (button == 1 && down) m_controlClick = (ns.modifierFlags & NSEventModifierFlagControl) != 0;
    if (button == 1 && m_controlClick) button = 3;
    const unsigned bit = 1u << button;
    if (!down && !(m_buttons & bit)) return;  // pressed elsewhere, or a drag's
    m_buttons = down ? m_buttons | bit : m_buttons & ~bit;
    if (!m_relativeApplied) m_pointer = [m_view convertPoint:ns.locationInWindow fromView:nil];
    penReport(ns, m_pointer);
    cocoa::Event e = event(down ? Kind::MouseDown : Kind::MouseUp);
    e.a = button;
    e.x = static_cast<float>(m_pointer.x);
    e.y = static_cast<float>(m_pointer.y);
    cocoa::post(std::move(e));
    if (!m_buttons && !m_relativeApplied && !NSPointInRect(m_pointer, m_view.bounds)) mouseExited();
}

void CocoaWindow::wheel(NSEvent* ns) {
    double dx = ns.scrollingDeltaX, dy = ns.scrollingDeltaY;
    if (ns.hasPreciseScrollingDeltas) {
        dx *= 0.1;
        dy *= 0.1;
    } else {
        // A wheel's own steps, whole ones however slowly it turns.
        auto step = [](double v) { return v > 0 ? std::ceil(v) : std::floor(v); };
        dx = step(dx);
        dy = step(dy);
    }
    if (dx == 0.0 && dy == 0.0) return;
    const NSPoint p = m_relativeApplied ? m_pointer : [m_view convertPoint:ns.locationInWindow fromView:nil];
    cocoa::Event e = event(Kind::Wheel);
    e.x = static_cast<float>(p.x);
    e.y = static_cast<float>(p.y);
    e.dx = static_cast<float>(-dx);
    e.dy = static_cast<float>(dy);
    cocoa::post(std::move(e));
}

// --- The cursor ---

NSCursor* CocoaWindow::currentCursor() const { return cocoa::cursorFor(m_cursorShape); }

void CocoaWindow::setShape(CursorShape shape) {
    if (shape == m_cursorShape) return;
    m_cursorShape = shape;
    [m_window invalidateCursorRectsForView:m_view];
    if (m_pointerIn && m_window.keyWindow) [currentCursor() set];
}

void CocoaWindow::setRelativeMode(bool enabled) {
    m_relative = enabled;
    applyRelative();
}

// Relative mode, while the window has the keyboard: the cursor is hidden and
// stands still, in the window so that clicks are its own, and motion comes as
// the events' deltas.
void CocoaWindow::applyRelative() {
    const bool on = m_relative && m_focused && !m_hidden;
    if (on == m_relativeApplied) return;
    m_relativeApplied = on;
    if (on) {
        NSPoint p = [m_view convertPoint:m_window.mouseLocationOutsideOfEventStream fromView:nil];
        const NSRect bounds = m_view.bounds;
        if (!NSPointInRect(p, NSInsetRect(bounds, 8, 8))) {
            p = NSMakePoint(NSMidX(bounds), NSMidY(bounds));
            warpDesktop(p);
            m_warped = true;
        }
        m_pointer = p;
        CGAssociateMouseAndMouseCursorPosition(false);
        [NSCursor hide];
    } else {
        m_warped = false;
        CGAssociateMouseAndMouseCursorPosition(true);
        [NSCursor unhide];
    }
}

void CocoaWindow::warpDesktop(NSPoint p) {
    const NSRect at = [m_window convertRectToScreen:[m_view convertRect:NSMakeRect(p.x, p.y, 0, 0) toView:nil]];
    CGWarpMouseCursorPosition(cocoa::flipDesktop(at).origin);
    // Without this the pointer stands still for a quarter of a second.
    CGAssociateMouseAndMouseCursorPosition(true);
}

void CocoaWindow::warp(float x, float y) {
    if (m_hidden || m_relativeApplied) return;
    warpDesktop(NSMakePoint(x, y));
}

// --- Text entry ---

void CocoaWindow::start() {
    if (m_textOn) return;
    m_textOn = true;
    [m_view.inputContext activate];
}

void CocoaWindow::stop() {
    if (!m_textOn) return;
    NSTextInputContext* context = m_view.inputContext;
    if (m_view.hasMarkedText) {
        [context discardMarkedText];
        [m_view dropComposition];
    }
    [context deactivate];
    m_textOn = false;
}

void CocoaWindow::setArea(int x, int y, int w, int h, int cursor) {
    const NSRect caret = NSMakeRect(x + std::clamp(cursor, 0, std::max(0, w)), y, 1, h);
    if (NSEqualRects(caret, m_caret)) return;
    m_caret = caret;
    [m_view.inputContext invalidateCharacterCoordinates];
}

}  // namespace bro::platform
