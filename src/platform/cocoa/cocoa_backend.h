#pragma once
// The Cocoa window system's shared pieces. Internal to src/platform, and
// Objective-C++ (ARC) wherever it is included.
//
// AppKit's callbacks (the view's, the window delegate's, the application
// delegate's) turn what happens into Events on one queue (cocoa::post); the
// event loop hands them to the engine's handlers from pollEvents. The two are
// apart because AppKit calls back at times of its own (a setFrame, an open
// panel, a drag, the busy page's pump), when the engine is not at a point to
// take input. Everything here is main-thread only unless it says otherwise.

#import <AppKit/AppKit.h>

#include "platform/displays.h"
#include "platform/keyboard.h"
#include "platform/pointer_sample.h"
#include "platform/window.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#if !__has_feature(objc_arc)
#error "src/platform/cocoa is built with ARC (-fobjc-arc)"
#endif

namespace bro::platform {

class Clipboard;
class CocoaWindow;
class DialogBackend;
class EventLoop;
class Gamepads;
class SystemInfo;

namespace cocoa {

struct Event {
    enum class Kind : uint8_t {
        Quit, CloseRequested, Resize, MouseDown, MouseUp, MouseMove, PointerLeft, Wheel,
        KeyDown, KeyUp, Text, Editing, DropFiles, DropText,
        OwnDragMotion, OwnDragLeave, OwnDragDrop, OwnDragEnd,
        FocusGained, FocusLost, Minimized, Maximized, Restored, Occluded, Exposed, ScaleChanged, ThemeChanged,
        PointerSamples,
    } kind;
    uint32_t window = 0;
    float x = 0, y = 0;    // points in the window (Resize: the new size)
    float dx = 0, dy = 0;  // relative motion; wheel deltas (platform/wheel.h)
    int32_t a = 0, b = 0;  // key: keycode, scancode; Editing: start, length; mouse: button
    uint16_t mods = 0;
    bool repeat = false;
    std::string text;      // Text, Editing, DropText; OwnDragEnd: the action
    std::vector<std::string> paths;
    std::vector<PointerSample> samples;  // PointerSamples: the mouse's or pen's
};

/// Queue an event for the next pollEvents; ends a wait under way.
void post(Event e);
/// Drop the queued pointer events (they are a drag's now).
void dropQueuedPointerEvents();

/// Let AppKit act on the events waiting for this application.
void pumpMessages();
/// Block until AppKit has an event, a wake or `timeoutMs` (< 0: no limit).
void waitForMessage(double timeoutMs);
/// Any thread: end the wait under way, if there is one.
void wakeWait();
/// Run a frame now if AppKit is in a loop of its own inside pollEvents (an
/// edge being dragged): the window just took a new size.
void modalTick();

/// Make this process an application (NSApp, its menus, its delegate), once.
void setupApplication();

std::unique_ptr<EventLoop> createEventLoop();

/// The key at one of the system's virtual key codes (cocoa_keys.mm).
Scancode scancodeOfVirtualKey(int code);

// --- Windows (cocoa_window.mm) ---

/// A picture from rows of RGBA, its alpha not multiplied in; nil when it cannot be made.
NSImage* imageFromRgba(int width, int height, const uint8_t* rgba);

const std::vector<CocoaWindow*>& allWindows();
CocoaWindow* windowOf(NSWindow* window);  // null when it is not one of ours
CocoaWindow* windowById(uint32_t id);

// --- Displays (cocoa_displays.mm) ---
//
// Desktop coordinates are CoreGraphics': points, the origin at the primary
// display's top left, y down. AppKit's have y up from its bottom left.

NSScreen* screenOf(uint32_t displayId);  // nil for an unknown id
uint32_t displayIdOf(NSScreen* screen);
NSRect flipDesktop(NSRect r);  // AppKit's to ours, and back
Displays& displays();

// --- Keys (cocoa_keys.mm) ---

/// A key event bound for `window`: queues its key and text events. Called
/// ahead of AppKit's own dispatch, which keeps some from a window (the
/// release of a key while Command is down).
void keyEvent(CocoaWindow& window, NSEvent* event);
/// Whether AppKit still gets it (the menus' shortcuts), which a window with
/// the keyboard grabbed keeps from it.
bool menusTakeKey(CocoaWindow& window, NSEvent* event);
/// Releases for every key held, as the focus goes.
void releaseKeys(uint32_t windowId);
Keyboard& keyboard();
/// The window whose shortcuts reach it as keys (null: none).
void setGrabWindow(CocoaWindow* window);
CocoaWindow* grabWindow();
/// The grab holds while its window has the keyboard.
void applyGrab();

// --- Drag and drop (cocoa_drag.mm) ---

bool startDrag(CocoaWindow& window, const DragSource& drag);
bool ownDragActive();
NSArray<NSPasteboardType>* droppableTypes();
NSDragOperation dropOperation(id<NSDraggingInfo> info);
/// Queue what was dropped on `window` at a point of it.
bool takeDrop(CocoaWindow& window, id<NSDraggingInfo> info, NSPoint at);

// --- Cursors (cocoa_cursor.mm) ---

NSCursor* cursorFor(CursorShape shape);

// --- Services ---

Clipboard& clipboard();
/// The pasteboard type (a UTI) for a MIME type; for one the system does not
/// know, a dyn.* type that the same MIME type gives again.
NSPasteboardType typeForMime(const std::string& mime);
DialogBackend& dialogs();
SystemInfo& systemInfo();
Gamepads& gamepads();
/// Compare the controllers with what was last reported and call `loop`'s
/// gamepad handlers.
void pollGamepads(EventLoop& loop);

NSString* nsString(const std::string& s);
std::string utf8(NSString* s);

}  // namespace cocoa
}  // namespace bro::platform
