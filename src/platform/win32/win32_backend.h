#pragma once
// The Win32 window system's shared pieces. Internal to src/platform/win32.
//
// The window procedure turns messages into Events on one queue (win32::post);
// the event loop hands them to the engine's handlers from pollEvents. The two
// are apart because Windows runs the window procedure at times of its own (a
// SetWindowPos, a message box, a drag, the busy page's pump), when the engine
// is not at a point to take input. Everything here is main-thread only
// unless it says otherwise.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "platform/displays.h"
#include "platform/keyboard.h"
#include "platform/pointer_sample.h"
#include "platform/window.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace bro::platform {

class Clipboard;
class DialogBackend;
class EventLoop;
class Gamepads;
class SystemInfo;
class Win32Window;

namespace win32 {

struct Event {
    enum class Kind : uint8_t {
        Quit, CloseRequested, Resize, MouseDown, MouseUp, MouseMove, PointerLeft, Wheel,
        KeyDown, KeyUp, Text, Editing, DropFiles, DropText,
        OwnDragMotion, OwnDragLeave, OwnDragDrop, OwnDragEnd,
        FocusGained, FocusLost, Minimized, Maximized, Restored, Exposed, ScaleChanged, ThemeChanged,
        FingerDown, FingerMove, FingerUp, FingerCancel, PointerSamples,
    } kind;
    uint32_t window = 0;
    float x = 0, y = 0;    // CSS px in the window (Resize: the new size)
    float dx = 0, dy = 0;  // relative motion; wheel detents
    int32_t a = 0, b = 0;  // key: keycode, scancode; Editing: start, length; mouse: button
    uint16_t mods = 0;
    bool flag = false;     // key: repeat; MouseMove: raw relative motion
    float pressure = 0;
    uint64_t finger = 0;
    std::string text;      // Text, Editing, DropText; OwnDragEnd: the action
    std::vector<std::string> paths;
    std::vector<PointerSample> samples;  // PointerSamples; its finger 0 is the mouse or pen
};

/// Queue an event for the next pollEvents.
void post(Event e);
std::deque<Event>& eventQueue();
/// Hand an event to the engine now: a drag's, whose modal loop pollEvents is in.
void dispatchNow(const Event& e);
/// Drop the queued pointer events (they are a drag's now).
void dropQueuedPointerEvents();

/// Let Windows deliver the messages waiting for this thread.
void pumpMessages();
/// The engine's frame hook for a modal loop (EventLoop::setModalWindowEventHook).
void modalTick();

/// Process-wide setup, once: per-monitor DPI awareness and a 1 ms timer.
void setupProcess();
/// setupProcess, plus what windows need: OLE on this thread (drag and drop)
/// and the window class. False when windows cannot be made.
bool setupWindows();
/// Every window from here on is a real one that is never shown
/// (BRO_WINDOW_SYSTEM=offscreen): frames go through a real swapchain, on
/// drivers with no VK_EXT_headless_surface.
void setKeepHidden(bool on);
bool keepHidden();
const wchar_t* windowClassName();

// --- Windows (win32_window.cpp) ---

Win32Window* windowOf(HWND hwnd);
uint32_t windowIdOf(HWND hwnd);  // 0 when it is not one of ours
const std::vector<Win32Window*>& allWindows();
LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

// --- Displays (win32_displays.cpp) ---

uint32_t displayIdOf(HMONITOR monitor);
HMONITOR monitorOf(uint32_t displayId);  // null for an unknown id
float monitorScale(HMONITOR monitor);
Displays& displays();

// --- Keys (win32_keys.cpp) ---

/// Posted by the grab hook: a key the system would have acted on, as
/// WM_KEYDOWN / WM_KEYUP's parameters.
constexpr UINT kMsgGrabbedKey = WM_APP + 200;

/// WM_(SYS)KEYDOWN / UP: queues the key's events.
void keyMessage(uint32_t windowId, WPARAM wp, LPARAM lp);
/// Releases for every key held, as the focus goes.
void releaseKeys(uint32_t windowId);
/// Releases Windows never reports (one Shift of two, Win after a shortcut).
void releaseStaleKeys();
Keyboard& keyboard();
/// The window whose system shortcuts reach it as keys (null: none).
void setGrabWindow(HWND hwnd);
HWND grabWindow();

// --- Drag and drop (win32_drag.cpp, win32_drop.cpp) ---

bool queueDrag(Win32Window* window, const DragSource& drag);
/// Run the queued drag, if there is one: the whole of it (DoDragDrop is modal).
void runPendingDrag();
void cancelPendingDrag(Win32Window* window);
bool ownDragActive();
void registerDropTarget(HWND hwnd);

// --- Services ---

Clipboard& clipboard();
DialogBackend& dialogs();
SystemInfo& systemInfo();
bool systemDark();
Gamepads& gamepads();
/// Read the controllers and call `loop`'s gamepad handlers.
void pollGamepads(EventLoop& loop);
/// A controller is connected and being read: a wait must look at it, since
/// XInput has nothing to wait on. gamepadMoved answers whether one changed.
bool gamepadsNeedPolling();
bool gamepadMoved();
/// Devices came or went: look at the empty slots again.
void gamepadDevicesChanged();

std::unique_ptr<EventLoop> createEventLoop();

/// `rgba` (straight alpha) averaged down, or stepped up, to size x size: an
/// icon scaled by the shell from 256 px to 16 is a smear. Null on failure;
/// the caller destroys it.
HICON makeIcon(int w, int h, const uint8_t* rgba, int size);

}  // namespace win32
}  // namespace bro::platform
