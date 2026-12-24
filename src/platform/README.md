# src/platform

Everything bro needs from the OS window system goes through the
backend-neutral interfaces in this directory (`window_system.h`, `window.h`,
`event_loop.h`, `keys.h`, `keyboard.h`, `clipboard.h`, `displays.h`,
`dialogs.h`, `system_info.h`, `gamepads.h`, `desktop_*.h`). The rest of bro
names only those. 

## Keys

One key model for every backend (`keys.h`): `Scancode` is a USB HID usage,
`Keycode` a code point or `kScancodeMask | scancode`. Key tables
(`engine/key_mapping.cpp`, the terminal encoder, hotkeys) exist once. A backend
with a keyboard layout to ask gives `keycodeOfTyped()` what a key types, bare
and with Shift, and gets the Keycode: letter keys of a non-Latin layout keep
their Latin letter, AZERTY's number row its digits. `findKeyInLayout()` is the
way back.

## Backends

- **Win32** (`win32/`, Windows). The window procedure turns messages into
  `Event`s on one queue, which `pollEvents` hands to the engine, so nothing of
  the engine runs inside a message. Three loops are Windows' own and do not
  return until they end (an edge or title bar dragged, a menu, a drag out of
  the window): a timer, and each `WM_SIZE`, run the engine's frames from inside
  them. `waitEvents` blocks on messages, a wake event and a high-resolution
  timer. Per-monitor DPI aware (v2). Touch is `WM_POINTER`, pointer lock raw
  input, gamepads XInput, dialogs the shell's `IFileDialog` on a thread of its
  own, drags OLE in both directions, IME the IMM32 composition drawn by the page.
  The display is kept awake only while a window is fullscreen.
- **Cocoa** (`cocoa/`, macOS). AppKit's events, and what it calls on the window
  and its view, become `Event`s on one queue, which `pollEvents` hands to the
  engine. AppKit runs loops of its own while an edge is dragged, a menu is open or
  a drag is carried: a timer in every run-loop mode runs the engine's frames from
  inside them. `waitEvents` blocks in AppKit; `wake` posts it an event. Window
  coordinates are points, which are CSS px, and the layer's drawable has the
  display's scale. Text goes through `NSTextInputClient` only while the page takes
  text. Fullscreen is a Space of its own, and the display is kept awake only
  while a window is in it. Pointer lock parks the hidden cursor and reads the
  events' deltas, gamepads are GameController's standard pads, dialogs `NSAlert`
  and `NSOpenPanel`/`NSSavePanel` sheets, drags `NSDraggingSession` in both
  directions. `BRO_DRAG_TEST_PASTEBOARD=<name>` puts what a drag offers on that
  pasteboard and ends it as a copy, with no drag on the desktop.
- **Offscreen** (`offscreen/`): windows that exist in this process alone, one
  virtual 1920x1080 display, a US keyboard. Every headless run's
  (`--no-gpu` has no window at all).
- **DRM** (`drm_*`): bro is the display server: KMS presentation, libinput
  input, no windows and no `EventLoop` (so no gamepads yet). US keyboard layout,
  process-local clipboard, no native dialogs.
- **Wayland** (`wayland/`, Linux): bro's own client, protocol code in
  [browl](https://github.com/wlejon/browl). Connects when a window
  is first wanted; with no compositor a windowed bro ends with an error that says
  so. Fractional scale (renders at 1.5x on a 150% output), wp_presentation vblank stamps,
  xdg-activation (`$XDG_ACTIVATION_TOKEN`, forwarded on a single-instance
  hand-off), text-input-v3 IME, cursor-shape, pointer lock and touch. A hidden
  window (minimized, another workspace) reads as minimized and stops presenting.
  Not emulated: `setPosition` is a no-op and positions read 0,0, opacity and
  always-on-top only read back, and the work area is the whole output.
  A compositor that leaves frames to the client (GNOME) gets bro's own title bar
  (`title_bar.*` paints and hit-tests, `window_frame.*` puts it on screen): a
  subsurface above the page, and an invisible one reaching a few px past every
  edge for resizing, so the page's surface and coordinates are as without it.
  The display is kept awake only while a window is fullscreen.
- **Linux services** (`linux/`): power from sysfs and URLs through xdg-open for
  Wayland and DRM alike; for Wayland, evdev gamepads, file dialogs through
  xdg-desktop-portal and message boxes through zenity or kdialog (the portal has
  none).

`BRO_WINDOW_SYSTEM=offscreen` runs the windowed `bro` (frame loop, raster
thread, swapchain, presents) with nothing shown: on a Vulkan headless surface, or on Windows, whose drivers lack
`VK_EXT_headless_surface`, on real windows that are never shown.

Transparent, click-through windows (`transparent` / `clickThrough` in
bro.json, `bro.window.clickThrough`): the swapchain picks premultiplied
composite alpha when the window is transparent, and the engine decides which
points take input by its own hit test (`engine/click_through.cpp`). How a
backend lets the rest through: Windows toggles `WS_EX_TRANSPARENT` to follow
the pointer, which a low-level mouse hook reports, asking the engine per move
(`win32/win32_click_through.cpp`); Wayland sets the surface's input region,
and macOS toggles `ignoresMouseEvents` to follow the pointer, which an event
monitor reports, both from the rects `engine/hit_region.cpp` computes whenever
layout changes (`wantsInputRegion()`).
