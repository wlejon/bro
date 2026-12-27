/**
 * =============================================================================
 * bro.window & window.* - Runtime Window & Display Management
 * =============================================================================
 *
 * Runtime window state control (borderless, always-on-top, position, size limits,
 * display enumeration and placement).
 *
 * `bro.window` drives the calling realm's own window: in a secondary window's
 * realm (bro.window.open) every read and write targets that window, so a child
 * reads back the flags and limits its bro.json declared. (`window.close()`
 * closes a secondary window from inside; `bro.quit()` quits the whole app.)
 *
 * **Keeping the app open: `beforeunload`.** A close the person asks for - the
 * main window's close button, Cmd+Q, the OS quitting the app - first fires a
 * cancelable, trusted `beforeunload` at the main realm's `window`. A listener
 * that calls `preventDefault()` keeps the app running and nothing is shown:
 * the app asks its own question and calls `bro.quit()` once it is answered
 * (`bro.quit()` does not fire `beforeunload` again). This is Electron's rule,
 * not the browser's (which shows its own "leave site?" prompt). No listener,
 * or none that cancels, closes as before. SIGINT/SIGTERM and a second Ctrl+C
 * are not asked. Headless: `requestClose()` fires it and answers whether the
 * window would have closed (docs/headless.md).
 *
 * @example
 *   window.addEventListener('beforeunload', (e) => {
 *     if (!unsaved) return;
 *     e.preventDefault();
 *     askToSave().then((ok) => { if (ok) bro.quit(); });
 *   });
 *
 * @example
 *   bro.window.borderless = true;
 *   bro.window.alwaysOnTop = true;
 *   const pos = bro.window.getPosition();
 *   console.log('Window position:', pos.x, pos.y);
 *   const displays = bro.window.getDisplays();
 *   console.log('Displays attached:', displays.length);
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * Desktop coordinates and dimensions of a rectangle.
 * @typedef {Object} DisplayRect
 * @property {number} [x] -  X coordinate in desktop pixels.
 * @property {number} [y] -  Y coordinate in desktop pixels.
 * @property {number} [width] -  Width in desktop pixels.
 * @property {number} [height] -  Height in desktop pixels.
 */

/**
 * Display device descriptor.
 * @typedef {Object} DisplayInfo
 * @property {number} [id] -  Stable display identifier.
 * @property {string} [name] -  Display device name.
 * @property {number} [x] -  X coordinate in desktop pixels.
 * @property {number} [y] -  Y coordinate in desktop pixels.
 * @property {number} [width] -  Width in desktop pixels.
 * @property {number} [height] -  Height in desktop pixels.
 * @property {number} [workX] -  Usable work area X in desktop pixels.
 * @property {number} [workY] -  Usable work area Y in desktop pixels.
 * @property {number} [workWidth] -  Usable work area width in desktop pixels.
 * @property {number} [workHeight] -  Usable work area height in desktop pixels.
 * @property {number} [refreshRate] -  Refresh rate in Hz.
 * @property {number} [contentScale] -  OS content scale multiplier (1.0 = 100%).
 * @property {boolean} [isPrimary] -  Whether this is the system primary display.
 * @property {boolean} [isCurrent] -  Whether the active window currently sits on this display.
 * @property {DisplayRect} [bounds] -  The same rectangle as x/y/width/height, nested.
 * @property {DisplayRect} [workArea] -  The same rectangle as workX/workY/workWidth/workHeight, nested.
 */

/**
 * 2D desktop position.
 * @typedef {Object} WindowPosition
 * @property {number} [x] -  Desktop X coordinate.
 * @property {number} [y] -  Desktop Y coordinate.
 */

/**
 * 2D window dimensions.
 * @typedef {Object} WindowSize
 * @property {number} [width] -  Width in pixels.
 * @property {number} [height] -  Height in pixels.
 */

// ── Namespaces ───────────────────────────────────────────────────────────────

/**
 * Runtime window management namespace.
 */
/**
 * Current window display state ('normal', 'minimized', 'maximized', 'fullscreen').
 * @readonly
 * @type {string}
 */
bro.window.state;

/**
 * Whether the window has OS borders and title bar removed.
 * @type {boolean}
 */
bro.window.borderless;

/**
 * Whether the window stays pinned above standard windows. The main window's
 * is the viewer's to override (window.onTop, docs/settings.md "Window"): an
 * app's request is kept and applies while that setting is the app's.
 * @type {boolean}
 */
bro.window.alwaysOnTop;

/**
 * Whether the window composites with per-pixel alpha over the desktop: where
 * the page paints nothing (a transparent `html` and `body` background) what is
 * behind the window shows through, and translucent CSS (rgba, `opacity`,
 * shadows) blends with it, premultiplied end to end. Declared in bro.json
 * (`"transparent": true`, docs/apps.md) and fixed when the window is created;
 * this reads whether it took. False for a secondary window (bro.window.open).
 *
 * - Windows: the Vulkan swapchain presents with premultiplied composite alpha
 *   to a window DWM blends by its alpha (blur-behind with an empty blur
 *   region). NVIDIA's driver offers it (measured: no change in present time
 *   against an opaque window); a driver that offers only opaque composite
 *   alpha leaves the window opaque, and this reads false.
 * - Linux, Wayland (bro's own client): an ARGB buffer (premultiplied
 *   composite alpha) and no opaque region.
 * - macOS: a non-opaque NSWindow over a non-opaque CAMetalLayer.
 * - Headless: captures (`screenshot()`, `frameImage()`, `getPixel()`) carry
 *   the real alpha, unpremultiplied as PNG and ImageData are; an ordinary
 *   window's captures are opaque.
 * @readonly
 * @type {boolean}
 */
bro.window.transparent;

/**
 * Click-through: pointer input over a point where the page would hit nothing
 * goes to whatever lies beneath the window, other applications' windows
 * included; over an element the window takes it as usual. "Nothing" is the
 * page's own hit test landing on `<html>` or `<body>` - no element there, or
 * `pointer-events: none` all the way down - so CSS alone decides what is
 * clickable. The menu bar, an open dropdown and a system panel take input.
 * It follows the page as it changes (hover, animations, elements appearing):
 * after each frame that laid out or painted, never while the page is still.
 * Declared in bro.json (`"clickThrough": true`) or set here at run time;
 * setting it where the window system cannot pass input through a window
 * leaves it false. Main window only. Meant for a `transparent` window, though
 * on Windows it works on an opaque one too.
 *
 * - Windows: a top-level window passes input to other processes only as
 *   WS_EX_LAYERED | WS_EX_TRANSPARENT, and then all of it, so the window
 *   follows the pointer: a low-level mouse hook (its own thread) notes where
 *   the pointer is over the window, and the main thread asks the page's hit
 *   test about that one point and flips WS_EX_TRANSPARENT when the answer
 *   changes. Measured: ~17 µs of main-thread work per pointer move over the
 *   window, ~0.6 ms for a flip (only when the pointer crosses an element's
 *   edge), nothing while the pointer and the page are still. A press the
 *   window took keeps it taking input until the release (drags).
 * - Wayland: `wl_surface.set_input_region` from the rectangles where the hit
 *   test takes input. macOS: `ignoresMouseEvents` from the same
 *   rectangles (needs `transparent`). Those rectangles cost a hit test per
 *   cell of the page's box grid: well under a millisecond for an overlay;
 *   a page whose region costs more than 2 ms has it redone at most every
 *   eighth of the time while it keeps changing, and caught up once it stops.
 * - Headless: `takesPointerAt(x, y)` and `inputRegion()` answer the same
 *   questions (docs/headless.md).
 * @type {boolean}
 *
 * @example
 *   // bro.json: { "transparent": true, "clickThrough": true,
 *   //             "borderless": true, "alwaysOnTop": true }
 *   document.documentElement.style.background = 'transparent';
 *   document.body.style.background = 'transparent';
 *   const note = document.createElement('div');   // drawn, never in the way
 *   note.style.cssText = 'position:absolute;left:20px;top:20px;width:200px;height:80px;' +
 *       'background:rgba(255,220,0,.35);border-radius:10px;pointer-events:none';
 *   const close = document.createElement('button'); // takes clicks
 *   close.textContent = 'Close';
 *   close.style.cssText = 'position:absolute;right:12px;bottom:12px';
 *   close.onclick = () => bro.quit();
 *   document.body.append(note, close);
 *   // While the user edits the note, the whole window takes input:
 *   function editing(on) { bro.window.clickThrough = !on; }
 */
bro.window.clickThrough;

/**
 * Window title text.
 * @type {string}
 */
bro.window.title;

/**
 * @returns {string}
 */
bro.window.getTitle = function() {};

/**
 * @param {string} title
 */
bro.window.setTitle = function(title) {};

/**
 * Window opacity from 0.0 (fully transparent) to 1.0 (fully opaque).
 * @type {number}
 */
bro.window.opacity;

/**
 * @returns {number}
 */
bro.window.getOpacity = function() {};

/**
 * @param {number} opacity
 */
bro.window.setOpacity = function(opacity) {};

/**
 * Whether the window is in fullscreen mode. Settable: `bro.window.fullscreen = true`.
 * @type {boolean}
 */
bro.window.fullscreen;

/**
 * Same as reading `bro.window.fullscreen`.
 * @returns {boolean}
 */
bro.window.getFullscreen = function() {};

/**
 * Same as setting `bro.window.fullscreen`.
 * @param {boolean} on
 */
bro.window.setFullscreen = function(on) {};

/**
 * Toggles fullscreen display mode.
 * @returns {boolean} whether the window is fullscreen afterwards
 */
bro.window.toggleFullscreen = function() {};

/**
 * Whether the window currently has keyboard/input focus.
 * @readonly
 * @type {boolean}
 */
bro.window.focused;

/**
 * Called when the window gains / loses the keyboard focus (one handler each;
 * null removes it). `addEventListener('focus' | 'blur', fn)` adds listeners
 * beside it.
 * @type {?function(): void}
 */
bro.window.onfocus;
/** @type {?function(): void} */
bro.window.onblur;

/**
 * Listen for the window gaining or losing the keyboard focus.
 * @param {'focus'|'blur'} type
 * @param {function(): void} listener
 */
bro.window.addEventListener = function(type, listener) {};
/**
 * @param {'focus'|'blur'} type
 * @param {function(): void} listener
 */
bro.window.removeEventListener = function(type, listener) {};

/**
 * Flashes the taskbar/dock button to request user attention until focused.
 * Returns false without flashing when the viewer refuses it
 * (`attention.flash` never, or quiet; docs/settings.md "Attention").
 * @param {boolean} [on=true]
 * @returns {boolean}
 */
bro.window.flash = function(on) {};

/**
 * Alias for bro.window.flash(on).
 * @param {boolean} [on=true]
 * @returns {boolean}
 */
bro.window.requestAttention = function(on) {};

/**
 * Plays the system's default alert or bell sound. Returns false without a
 * sound when the viewer has notifications silent or off, or is quiet.
 * @returns {boolean}
 */
bro.window.beep = function() {};

/**
 * Sets the progress shown on the app's taskbar button (Windows) or, as a bar, on its Dock icon
 * (macOS): 'none', 'normal', 'error', 'indeterminate' or 'paused', and how far it is (0 to 100).
 * Another state throws a TypeError.
 * @param {string|number} state
 * @param {number} [value=0]
 * @returns {boolean} False where there is nothing to show it on (Linux).
 */
bro.window.setProgress = function(state, value) {};

/**
 * Displays a desktop notification. The viewer decides (`attention.*`,
 * docs/settings.md "Attention"): with notifications off or quiet none shows
 * and it returns 0; with them silent it shows without sound.
 *
 * An `icon` path is a file the platform reads, so it is read as `fs` would
 * read it (docs/apps.md, Permissions): one in the user's home outside the
 * app's own folders needs `files`, and a refusal throws an Error with
 * `code: 'EACCES'` and the absolute `path`. A bare icon-theme name is not a
 * file and is not asked about. The same holds for setTray's `icon`.
 *
 * On macOS only a program in an app bundle (an installed app) gets the whole:
 * a bare `bro` shows title and text, without icon, actions, timeout or
 * clicks, and a warning says so. The viewer is asked at the app's first
 * notification, and sees none before they allow them: the log says so, and a
 * `Notification` then hears `error` in place of `show`.
 * @param {string} title
 * @param {string} [body=""]
 * @param {Object} [options]
 * @param {string} [options.icon]
 * @param {number} [options.timeout]  Milliseconds until it goes away by itself.
 * @param {boolean} [options.silent]
 * @param {number} [options.replacesId]
 * @param {Array<{action: string, title?: string}>} [options.actions]
 * @param {string} [options.payload]
 * @returns {number} Its id; 0 when it was not shown.
 */
bro.window.notify = function(title, body, options) {};

/**
 * Takes a notification off the screen and out of the desktop's list, as
 * `new Notification(...).close()` does.
 * @param {number} id  What `notify` returned.
 * @returns {boolean} False where it cannot be done: only an installed app on macOS can.
 */
bro.window.closeNotification = function(id) {};

/**
 * The web's Notification, over `bro.window.notify`. Events: `show` once the
 * desktop took it, `error` when nothing could show it, `click` (with `action`,
 * the button's, or '' for the notification itself) and `close`. A click brings
 * the app's window forward. One that no listener of the notification hears, as
 * of a notification an earlier run posted, is `notificationclick` at window,
 * with `notification` and `action`; a dismissal is `notificationclose`.
 */
class Notification extends EventTarget {

  /**
   * @param {string} title
   * @param {Object} [options]
   * @param {string} [options.body]
   * @param {string} [options.icon]  The app's own when left out.
   * @param {string} [options.tag]  Replaces the one posted with the same tag.
   * @param {*} [options.data]  Kept as JSON for a click in a later run.
   * @param {boolean} [options.silent]
   * @param {boolean} [options.requireInteraction]  It stays until dismissed.
   * @param {Array<{action: string, title: string}>} [options.actions]  Buttons.
   */
  constructor(title, options) {}

  /**
   * 'granted'.
   * @readonly
   * @type {string}
   */
  static permission;

  /**
   * How many `actions` are shown.
   * @readonly
   * @type {number}
   */
  static maxActions;

  /**
   * @returns {Promise<string>} 'granted'
   */
  static requestPermission() {}

  close() {}

  /** @type {EventHandler} */
  onclick;
  /** @type {EventHandler} */
  onshow;
  /** @type {EventHandler} */
  onerror;
  /** @type {EventHandler} */
  onclose;

}

/**
 * One line of the tray icon's menu, or the string `'separator'` for a rule
 * between lines.
 * @typedef {Object} TrayMenuItem
 * @property {string} label
 * @property {string} [id]  What `click`'s event says was chosen; by default the item's place, "2" or "2.0".
 * @property {function({id: string}): void} [click]
 * @property {boolean} [checked]  Shown with a check mark (default false).
 * @property {boolean} [enabled]  False: grey, and cannot be chosen (default true).
 * @property {Array<TrayMenuItem|string>} [items]  Opens a menu of these instead of being chosen.
 */

/**
 * Puts the app's icon in the system tray, or replaces what is there. The menu
 * opens on a right click (on macOS on any click, if no `click` is given), and
 * the app goes on running while it is open. On Linux the desktop draws the
 * menu, and an icon outlives a restart of its panel. To
 * change a check mark, call setTray again with the whole menu.
 *
 * @example
 *   bro.window.setTray({
 *     icon: 'icon.png', tooltip: 'Recorder',
 *     click: () => bro.window.restore(),
 *     menu: [
 *       { label: 'Record', checked: recording, click: toggle },
 *       'separator',
 *       { label: 'Quit', click: () => window.close() },
 *     ],
 *   });
 * @param {Object} options
 * @param {string} [options.icon]  An image file; by default the app's own icon. On macOS one that is all
 *   black on clear is drawn light or dark as the menu bar needs.
 * @param {string} [options.tooltip]
 * @param {function({id: string}): void} [options.click]  A click on the icon itself (its event's id is "").
 * @param {Array<TrayMenuItem|string>} [options.menu]
 * @returns {boolean} False where there is no tray (see isTrayAvailable).
 */
bro.window.setTray = function(options) {};

/**
 * Removes the system tray icon.
 * @returns {boolean}
 */
bro.window.removeTray = function() {};

/**
 * Whether a tray icon is currently active.
 * @returns {boolean}
 */
bro.window.hasTray = function() {};

/**
 * Whether there is a tray to put an icon in: always on Windows; on Linux while
 * something draws one (a StatusNotifierWatcher on the session bus, as helm, KDE
 * and most panels are; GNOME needs an extension); not on macOS.
 * @returns {boolean}
 */
bro.window.isTrayAvailable = function() {};

/**
 * How bro is presenting: 'windowed' (an OS window), 'headless', 'server' (bro-server) or
 * 'drm' (bro --drm: bro is the display server and the app is the desktop shell; see
 * docs/compositor-api.js for how input is routed between the shell and client windows).
 * @type {string}
 * @readonly
 */
bro.window.displayMode;

/**
 * How registered global hotkeys reach the app (registerGlobalHotkey below): 'keyboard' when
 * the host sees every key first and taps, grabs and every chord work (DRM; the Windows desktop
 * shell's keyboard hook), 'system' when chords are only reserved with the OS (an ordinary
 * app on Windows or macOS), 'none' otherwise (headless: simulate them). A shell registers its whole table
 * under 'keyboard', and only chords the desktop around it will not take otherwise.
 * @type {'keyboard'|'system'|'none'}
 * @readonly
 */
bro.window.hotkeyRouting;

/**
 * Captures what is on screen to a PNG (docs/screen-capture.md). Under DRM it is the frame bro
 * last handed to KMS scanout, read back from the scanout buffer: client windows, the shell and
 * its overlays exactly as the display shows them. Elsewhere it is the app's own composite.
 * Synchronous; under DRM it costs a read of the scanout buffer and a PNG encode. A `path` the
 * app names is written as `fs` would write it (docs/apps.md, Permissions): outside the app's own
 * folders and temp it needs `files`, and a refusal throws an Error with `code: 'EACCES'` and the
 * absolute `path`; the default path is bro's own.
 *
 * @param {string} [path] where to write the PNG; default `$XDG_RUNTIME_DIR/bro-screen.png`
 * @returns {string|null} the path written, or null (the reason is logged)
 */
bro.window.captureScreen('/tmp/desktop.png');

/**
 * @typedef {Object} CaptureDisplay
 * @property {number} index - what `captureScreen({display})` names; primary first
 * @property {string} name - the OS's name for it ('\\\\.\\DISPLAY1', 'Built-in Retina Display', 'DP-1')
 * @property {number} x - left edge on the virtual desktop, pixels
 * @property {number} y - top edge on the virtual desktop, pixels
 * @property {number} width - pixels
 * @property {number} height - pixels
 * @property {number} scale - the OS's content scale for it (1.5 = 150%)
 * @property {boolean} primary
 */

/**
 * The displays a desktop capture can read, in the pixels it reads them in: Windows' virtual
 * desktop (physical pixels), macOS's global display space times the largest display scale (a
 * Retina display at full resolution), a Wayland compositor's outputs, or the one scanout display
 * under DRM. Not gated (it is the monitor layout, not their contents); empty where nothing can
 * be captured.
 * @returns {CaptureDisplay[]}
 */
bro.window.captureDisplays();

/**
 * @typedef {Object} CaptureWindow
 * @property {number} id - what `captureScreen({window})` names; good while the window lives
 * @property {string} title
 * @property {string} app - its executable's name ('firefox.exe')
 * @property {number} pid
 * @property {number} x - its visible frame's left edge on the virtual desktop, pixels
 * @property {number} y
 * @property {number} width
 * @property {number} height
 * @property {boolean} minimized - a minimized window has no picture to capture
 */

/**
 * Other apps' top-level windows that have a title and are shown, front to back (Windows;
 * empty on macOS and Wayland, which have no window capture yet). Gated by `screen` like their
 * pixels, since titles say what someone is doing: refused, it throws with `code: 'EACCES'`.
 * @returns {CaptureWindow[]}
 */
bro.window.captureWindows();

/**
 * @typedef {Object} DesktopCapture
 * @property {number} x - the captured rectangle's left edge on the virtual desktop
 * @property {number} y
 * @property {number} width
 * @property {number} height
 * @property {number} display - the display's index, or -1 for the whole desktop or a window
 * @property {number} [window] - the window's id, for a window capture
 * @property {string} backend - 'dxgi' | 'gdi' | 'dxgi+gdi' | 'screencapturekit' | 'wlr-screencopy' | 'kms' | 'printwindow'
 * @property {Uint8Array} [pixels] - RGBA8, top-down, opaque, width * height * 4 (unless `pixels: false`)
 * @property {string} [path] - the PNG written, when `path` was given
 */

/**
 * Captures the desktop itself: every app's windows, as the OS composited them (the pointer only
 * when asked).
 * The same call on every platform: DXGI Desktop Duplication on Windows (GDI where an output cannot
 * be duplicated), ScreenCaptureKit on macOS 14+, wlr-screencopy on a Wayland compositor that has
 * it (helm, sway, Hyprland; not GNOME or KDE, which only offer the desktop portal's interactive
 * screenshot), bro's own scanout under DRM. Headless reads the real desktop too.
 *
 * Gated by the `screen` capability (docs/apps.md, Permissions): undeclared or refused, the promise
 * rejects with `code: 'EACCES'`; a `path` outside what the app may write rejects the same way,
 * with `path`. Other rejections carry a code too: 'EPERM' when the OS refuses (macOS without the
 * Screen Recording permission, which macOS asks the user for on the first refusal; Windows while
 * the screen is locked), 'ENOTSUP' when there is no desktop to read (no display, a Wayland
 * compositor without screencopy, a build without a backend), 'EINVAL' for bad options, 'EIO'
 * otherwise. The message says what happened.
 *
 * The string / no-argument form above is unchanged: synchronous, and outside DRM the app's own
 * composite. A screenshot app hides its own window first (`bro.window.setOpacity(0)` and a frame
 * or two), since the capture shows whatever is on screen.
 *
 * A `window` (an id from captureWindows()) captures that window alone, its own picture whatever
 * covers it (Windows: PrintWindow with full content, so DirectX and browser windows draw too;
 * 'ENOTSUP' elsewhere). The result is its visible frame; `display`, `rect`, `path` and `cursor`
 * do not apply. A gone or minimized window rejects with 'EIO'.
 *
 * @param {Object} options
 * @param {number} [options.window] a window's id from captureWindows(): that window alone
 * @param {number|'primary'|'all'} [options.display='all'] an index from captureDisplays()
 * @param {{x:number, y:number, width:number, height:number}} [options.rect] a part of it, in
 *        pixels from the display's top-left corner (the desktop's, for 'all'); clipped to it
 * @param {string} [options.path] also write the capture there as a PNG
 * @param {boolean} [options.pixels=true] false: leave `pixels` out (only the file is wanted)
 * @param {boolean} [options.cursor=false] draw the pointer in (Windows, macOS, Wayland; not under DRM)
 * @returns {Promise<DesktopCapture>}
 *
 * @example
 * const shot = await bro.window.captureScreen({ display: 'primary' });
 * ctx.putImageData(new ImageData(new Uint8ClampedArray(shot.pixels.buffer), shot.width, shot.height), 0, 0);
 * await bro.window.captureScreen({ display: 0, rect: { x: 100, y: 100, width: 640, height: 480 },
 *                                  path: bro.app.dataDir + '/region.png', pixels: false });
 */
bro.window.captureScreen({ display: 'all' });

/**
 * Registers a global hotkey: a chord that reaches the app whichever window has the keyboard.
 *
 * Accelerators: modifiers (Ctrl/Control, Alt/Option, Shift, Super/Meta/Cmd/Win,
 * CommandOrControl) joined by '+' with one key: A-Z, 0-9, F1-F24, Space, Tab, Enter, Escape,
 * Backspace, Delete, Insert, Home, End, PageUp, PageDown, Up/Down/Left/Right, punctuation (','),
 * VolumeUp, VolumeDown, VolumeMute, MediaPlayPause, MediaNextTrack, MediaPreviousTrack,
 * MediaStop, PrintScreen. Modifiers alone ("Super") are a tap: pressed and released with no
 * other key or pointer button in between; it fires on the release.
 *
 * Delivery: under DRM (bro.window.displayMode === 'drm') every key is matched before it is
 * routed: a matched chord's key reaches neither the focused client nor the app's DOM (its
 * repeats and release included), and the callback runs before the next key is routed.
 * Modifier keys themselves are never swallowed. The Windows desktop shell (helm as the
 * Winlogon shell; EngineConfig::desktopShell) is routed the same way, by a low-level keyboard
 * hook that runs only while a hotkey is registered: a lone Super tap fires its binding, a
 * registered chord's key reaches neither the system nor the focused application (Win+V and
 * the other chords Windows keeps for itself included), unregistered Win combinations pass
 * untouched, and a Win or Alt release after a swallowed key is not taken for a tap (no Start
 * menu, no menu bar). Win+L cannot be had: the secure desktop takes it before any hook.
 * `bro.window.hotkeyRouting` says which delivery a host gives: 'keyboard' for both of these.
 * An ordinary app on Windows or macOS reserves its chords with the system ('system'): the
 * callback runs whichever application is in front, and the key reaches no window. The system
 * has no modifiers alone there, and on macOS no volume or media keys; those return 0, as does
 * a chord the app has registered already on macOS. A Wayland client gets no hotkeys (0,
 * 'none'); keep a keydown handler there. Headless accepts them, and fires them only through
 * the test hook __host.window.simulateGlobalHotkey ('none').
 *
 * @param {string} accelerator e.g. "Super+L", "CommandOrControl+Shift+T", "Alt+Tab", "Super"
 * @param {function({id:number, accelerator:string})} callback runs only for this registration
 * @param {Object} [options]
 * @param {boolean} [options.grab=false] When the chord fires, the app keeps the keyboard until
 *   every modifier of the chord has been released, the release included, so its DOM sees the
 *   keys that follow (arrows, Escape, the Alt keyup). For an Alt+Tab switcher: register
 *   'Alt+Tab' and 'Alt+Shift+Tab' with grab (each further Tab fires the callback again) and
 *   commit on the Alt keyup. DRM and the Windows desktop shell (there, while another
 *   application has the foreground, the held keys are swallowed and delivered to the
 *   document instead).
 * @returns {number} hotkey ID (> 0) on success, 0 when it can never fire: another program
 *   holds the chord, or the system has no such hotkey
 */
bro.window.registerGlobalHotkey = function(accelerator, callback, options) {};

/**
 * Unregisters a previously registered global hotkey.
 * @param {number} id
 * @returns {boolean}
 */
bro.window.unregisterGlobalHotkey = function(id) {};

/**
 * Unregisters all global hotkeys.
 */
bro.window.unregisterAllGlobalHotkeys = function() {};

/**
 * Enforces single-instance application execution and forwards arguments from
 * subsequent launches.
 * @param {Object} options
 * @param {string} options.name Unique application identifier
 * @param {function(Array<string>)} [options.onInstance] Callback receiving forwarded argv
 * @returns {boolean} True if this is the primary instance, false if forwarded to existing instance
 */
bro.window.requestSingleInstance = function(options) {};

/**
 * Shuts down single-instance IPC listener and frees application lock.
 */
bro.window.shutdownSingleInstance = function() {};

/**
 * Minimizes the window.
 */
bro.window.minimize = function() {};

/**
 * Maximizes the window.
 */
bro.window.maximize = function() {};

/**
 * Restores the window from minimized or maximized state.
 */
bro.window.restore = function() {};

/**
 * Takes the window off the screen and the taskbar; the page goes on, at 60
 * frames a second at most, with `document.hidden` true. For an app that stays
 * in the tray (setTray) when its window is closed:
 *
 * @example
 *   window.addEventListener('beforeunload', (e) => { e.preventDefault(); bro.window.hide(); });
 *   bro.window.setTray({ click: () => bro.window.show(), menu: [{ label: 'Quit', click: () => bro.quit() }] });
 */
bro.window.hide = function() {};

/**
 * Shows a hidden or minimized window again, in front.
 * @param {Object} [options]
 * @param {boolean} [options.minimized=false]  A hidden window only gets its taskbar button (its Dock
 *   tile) back, and the keyboard stays where it is: with navigator.setAppBadge, a quiet word that
 *   something waits in an app that lives in the tray. On Wayland the window may show for a moment.
 */
bro.window.show = function(options) {};

/**
 * Retrieves current desktop coordinate position of the window.
 * @returns {WindowPosition}
 */
bro.window.getPosition = function() {};

/**
 * @param {number} x
 * @param {number} y
 */
bro.window.setPosition = function(x, y) {};

/**
 * @returns {WindowSize}
 */
bro.window.getMinSize = function() {};

/**
 * @param {number} width
 * @param {number} height
 */
bro.window.setMinSize = function(width, height) {};

/**
 * @returns {WindowSize}
 */
bro.window.getMaxSize = function() {};

/**
 * @param {number} width
 * @param {number} height
 */
bro.window.setMaxSize = function(width, height) {};

/**
 * @returns {Array<DisplayInfo>}
 */
bro.window.getDisplays = function() {};

/**
 * @param {number} id
 * @returns {boolean}
 */
bro.window.moveToDisplay = function(id) {};

/**
 * Current client-area size of the main window. Windowed, this is the live OS
 * window size (so it reads the new size straight after `setSize`); headless,
 * it is the virtual viewport. Sizes are CSS px: on Windows a window on a 150%
 * display is 1.5 physical pixels per CSS px and renders at that scale
 * (`devicePixelRatio` 1.5), as a Retina window does with points; the
 * environment variable `BRO_WINDOWS_DPI_SCALE=0` keeps Windows at 1.
 * @returns {WindowSize}
 */
bro.window.getSize = function() {};

/**
 * Resizes the main window's client area. Windowed, the OS window is resized
 * and the document relays out / fires `resize` when the OS confirms it;
 * headless, the virtual viewport is resized immediately (relayout and the
 * `resize` event happen inside the call, as with the headless `resize()`
 * helper). Throws `RangeError` for a size below 1x1.
 * @param {number} width
 * @param {number} height
 *
 * @example
 *   bro.window.setSize(1280, 720);
 */
bro.window.setSize = function(width, height) {};

/**
 * Web-compatible spelling of `bro.window.setSize(width, height)` for the main window.
 * @param {number} width
 * @param {number} height
 */
window.resizeTo = function(width, height) {};

/**
 * Grows (or shrinks, with negative deltas) the main window by `dx`, `dy`
 * relative to `bro.window.getSize()`.
 * @param {number} dx
 * @param {number} dy
 */
window.resizeBy = function(dx, dy) {};

// ── Secondary windows: bro.window.open / window.open ────────────────────────
//
// A secondary window hosts another app directory (its own index.html, its own
// realm and DOM) in a second OS window. open() is queued: the OS window and
// its document materialize at the engine's next idle drain (flush() in
// headless), which is when 'load' fires. Headless windows are always hidden;
// everything else - the document, capture(), messaging, input routed by
// window id - works the same. Only the main app realm may open one.

/**
 * Open a secondary window on the app directory `src` (relative to the app).
 * The child's bro.json fills in any option left unset.
 * @param {string} src
 * @param {Object} [opts]  width, height, title, x, y, display (index into
 *   getDisplays()), resizable, borderless, alwaysOnTop, minWidth, minHeight,
 *   maxWidth, maxHeight
 * @returns {BroWindowHandle}  throws TypeError on a missing/empty src, from a
 *   child realm, or when there is no primary window (Server mode).
 */
bro.window.open = function(src, opts) {};

/**
 * The handle open() returns.
 * @typedef {Object} BroWindowHandle
 * @property {number} id        routes headless input: click(x, y, 0, win.id)
 * @property {boolean} closed   true once closed, by close(), the OS, or a src
 *                              that failed to load (it closes at the drain)
 * @property {boolean} focused  whether this secondary window currently has focus
 * getSize() / setSize(w, h) / getPosition() / setPosition(x, y) (a no-op on a
 * hidden window) / getTitle() / setTitle(s) / getOpacity() / setOpacity(v) /
 * flash(on) / requestAttention(on) / focus() / close()
 * capture() -> ImageData of the window's rendered document, or null
 * postMessage(data, targetOrigin | options | transfer) -> a MessageEvent at
 *   the child's window (events-api.js)
 * addEventListener / removeEventListener for 'load', 'close', 'resize',
 *   'message' (messages the child posts with window.opener.postMessage or
 *   bro.window.parent.postMessage)
 */

/**
 * The web spelling. `url` with a scheme of its own (https:, mailto:, file:,
 * ...) is handed to the OS handler (browser, mail client) and
 * returns null; headless never shells out. An app-relative `url` opens a bro
 * window exactly as bro.window.open does and returns its handle - in headless
 * too. `target` names the window (its title), except the `_blank`/`_self`
 * keywords; `features` is either "width=400,height=300,left=..,top=.." or an
 * { width, height } object. With `noopener`/`noreferrer` in `features` the
 * window still opens and the call returns null. Empty / about:blank / a call
 * from a child realm returns null.
 * @param {string} [url]
 * @param {string} [target]
 * @param {string|Object} [features]
 * @returns {BroWindowHandle|null}
 *
 * @example
 *   const palette = window.open('palette', 'Palette', 'width=300,height=200');
 *   window.open('https://example.com');   // default browser; returns null
 */
window.open = function(url, target, features) {};

/**
 * Quits the app: the run loop stops at the top of the next frame, as when the
 * main window is closed. A no-op in `bro-headless` (the script's end is the
 * exit there), so an app's Quit button cannot end a test.
 */
bro.quit = function() {};


// ── The window's globals: what a page's write does ───────────────────────────

/**
 * Every member of the window answers writes as WebIDL's attribute kinds have
 * it in a browser (src/bronze_host/host_global_kinds.h):
 *
 * - readonly - `window`, `document`, `top`, `navigator`, `history`,
 *   `customElements`, `localStorage`, `sessionStorage`, `crypto`,
 *   `indexedDB`, `frameElement`, `closed`, `isSecureContext`: a sloppy write
 *   is ignored, a strict one is a TypeError.
 * - [Replaceable] - `self`, `frames`, `parent`, `length`, `screen`,
 *   `performance`, `event`, `origin`, `external`, `clientInformation`, the
 *   bars (`locationbar`, `menubar`, `personalbar`, `scrollbars`, `statusbar`,
 *   `toolbar`, each `{ visible: true }`), `innerWidth` / `innerHeight`,
 *   `outerWidth` / `outerHeight`, `scrollX` / `scrollY`, `pageXOffset` /
 *   `pageYOffset`, `screenX` / `screenY` / `screenLeft` / `screenTop`,
 *   `devicePixelRatio`, `opener`, and every operation and interface object:
 *   the write makes the name the page's own data property.
 * - read-write - `name`, `status`, and every `on*` handler (`onload`,
 *   `onclick`, ..., and `onerror`, `onmessage`, `onmessageerror`,
 *   `onunhandledrejection`, `onrejectionhandled`, which start null and keep
 *   any object they are set to).
 * - `location` - an accessor whose write navigates, as `location.href = v`
 *   does (PutForwards=href).
 *
 * `window.event` is the event whose listener is running (undefined outside
 * one, and for a listener in a shadow tree). In a worker `self` is readonly
 * and `onmessage` / `onerror` start null.
 *
 * Not yet as in a browser: these properties are not enumerable on the window,
 * the readonly ones are non-writable data properties rather than getters, and
 * `window`, `document`, `top` and `location` are configurable.
 *
 * @example
 *   status = 'busy';             // window.status === 'busy'
 *   innerWidth = 5;              // the page's own innerWidth from now on
 *   navigator = null;            // ignored ('use strict': TypeError)
 *   location = '#section-2';     // navigates to the fragment
 */
