# bro-headless

Headless mode for bro runs the full engine pipeline (GPU rendering, real fonts, WebGL) without a visible window. Driven entirely by JavaScript: write test scripts, automate screenshots, and manipulate the DOM using the same language your apps are written in.

## Usage

```
bro-headless [--width N] [--height N] <app-directory> [script.js | -e "expr" ...] [-- args...]
```

- With `.js` file = **script mode** (runs file, then exits).
- Everything after `--` reaches the script as the global `scriptArgs`, an array of strings (`bro-headless app probe.js -- 20000 300` → `scriptArgs[0] === "20000"`).
- With `-e` flags = **inline mode** (evaluates expressions, prints the last one's value on stdout, then exits). Several `-e` run as one program joined by `;`. The value prints as `bro-ctl eval` replies: a string as itself, anything else as JSON (elements as `<tag#id.class>`), nothing for `undefined`; a promise is awaited on virtual time (16 s at most). A throw or rejection prints its stack on stderr and exits 1.
- No script and no `-e` = the app boots, runs its own scripts, and exits

Scripts and `-e` expressions are compiled in-process by bronze and run against the live engine; there is no interpreter and no interactive REPL.

### Flags

| Flag | Description |
|------|-------------|
| `--audio`, `--real-audio` | Open the real audio device and mic (PipeWire, WASAPI or CoreAudio; `BROAUDIO_BACKEND=null` runs without one). Off by default: headless runs the DSP graph with no device attached, so a test never claims the machine's sound hardware. |
| `--width N` | Viewport width in pixels (default: 1920) |
| `--height N` | Viewport height in pixels (default: 1080) |
| `--device-scale-factor S` | Render as a HiDPI display with `S` device px per CSS px (default 1): `devicePixelRatio`, `@media (resolution)` and every captured frame follow, layout and input stay in CSS px. Same as calling `setDeviceScaleFactor(S)` first. |
| `--splash` | Show the startup splash. Off by default in headless: its canvas animation leaks into early screenshots; opt in only to exercise the splash lifecycle. It also turns on the corner work-status panel (docs/system-panels.md "Background work"), off otherwise in headless. |
| `--no-splash` | Explicitly disable the splash (the default). |
| `--notification <args>` | Start as a click on one of the app's notifications would: the page hears `notificationclick` after load (see [sys-api.js](sys-api.js)). |
| `--grant <cap>[,<cap>...]` | Grant the app these capabilities for the run, as a host does, logged loudly (docs/apps.md, Permissions); `declared` is everything its bro.json declares. Without it an app has only what the grant store gives it, and a prompt for a declared capability is answered by `setDialogAnswer` (refused when none was chosen). `tests/run_tests.sh` grants every ask capability, and the desktop groups the shell ones too. |
| `--remote-debugging-port=N` | Serve the Chrome DevTools Protocol on 127.0.0.1:N (0: any free port) for Puppeteer, Playwright and DevTools ([devtools-protocol.md](devtools-protocol.md)). Without a script, `-e` or `--pdf` the page runs in real time until it is closed. |
| `--single-instance` | Honour the app's `"singleInstance"`: claim its channel, or hand `-- args` to the instance holding it and exit 0 (headless runs otherwise never claim it). |
| `--aot-build <dir>` | Set up the app's realm as a launch would, compile each of the page's script units that has a profile (`<dir>/<unit>.tfb`, its first run's harvest) ahead of time into a loadable module in `<dir>` instead of running it (keeping modules still current; a unit without one waits), write `<dir>/aot.txt`, and exit (1 when a unit failed to compile). An app executable's AOT directory; `bro --build-exe` runs this ([apps.md](apps.md), "Ahead-of-time scripts"). |
| `--aot <dir>` | Run the page's script units from the modules an `--aot-build` wrote to `<dir>`, as an installed app's executable runs them (`bro.app.startup.page.codeCache` is `'aot'`, the log says `aot: ... runs its ahead-of-time module`). For testing the code installed apps run: a page unit with no module yet compiles in process to be harvested, writing its profile into `<dir>` at the run's end, as an app's first run does; a page unit whose module is out of date logs an error and fails the run (it still compiles, harvested again, so the test's output is there) instead of falling back to the JIT, and a directory with no `aot.txt` is refused before the engine starts. Scripts that are not the page's (the test script, `-e`) compile as usual. |
| `--no-gpu` | Skip Vulkan and hidden window creation (`bro.kernel.gpu === false`) for fast, low-memory runs. Pages, canvases and `screenshot()` are drawn by the CPU, the same picture; there is no 3D or WebGL. |
| `--pdf <out>` | Print the page to a PDF at `<out>` once `-e` and the script are done, as `bro.pdf.print(document)` does ([pdf-api.js](pdf-api.js)). |
| `--profile <out>` | Say on stderr where the run's time went, JavaScript, engine and GPU, and write it to `<out>` ([below](#where-the-time-goes---profile)). |
| `--script-log <path>` | Tee script `console.*` output and uncaught script errors to `<path>` cleanly, without engine loader or renderer chatter. |

By default headless renders offscreen on a Vulkan device through the same pipeline as windowed mode; no display is needed (pass `--no-gpu` to draw with the CPU).

### Which call does that

`bro-headless --find <words>` searches all of `docs/` and prints what answers best: the call, what it does in a line, and where it is documented. Words match by their stems and by the parts of a camelCase name, and common ones by those that mean the same (sound, audio).

```
$ bro-headless --find where does a stereo sound come from
bro.ear.spatial(clip, opts?)
    where a stereo clip places its sound: time and level between the ears, how alike they are, the angle, over time
    docs/ear-api.js:51
```

### Where a slow run's time goes

A run of ten seconds or more says on stderr which lines of the page and script its time went to: ten seconds in, at 30, 60, 120 and so on, and at the end. A run that is stopped from outside has told by then. Nothing has to be asked for or edited:

```
[slow] 21 s in all. The page's thread was at:
[slow]  16.4 s  89%  report.js:10  g.getImageData(0, 0, 1, 1);
[slow]                 from report.js:15  build(1);
[slow]   0.7 s   4%  report.js:16  wallSleep(100);
```

A line is the call in progress, so work that is put off shows where it is waited for (here a canvas's drawing, at the read). The page's thread is sampled fifty times a second from the third second on; `BRO_SLOW_RUN=0` turns it off, and a profile (`--profile`, below, or `bro.profiler`) takes the sampler over while it runs.

### Where the time goes: `--profile`

`--profile <out>` samples the whole run, start-up included, and says on stderr where its time went, whatever ran: JavaScript by function, file and line, the engine's C++ by symbol, and the GPU's passes and kernels.

```bash
bro-headless --profile before.json <app-directory> script.js
# change something, build
bro-headless --profile after.json --profile-against before.json <app-directory> script.js
bro-headless --profile-compare before.json after.json    # the comparison alone, on stdout
```

The report has the hottest functions by own and by total time, the hottest JavaScript lines with their text, the heaviest call paths, each part of the frame in milliseconds a frame with the functions that ran in it, what the main thread was blocked in, the GPU, and the other threads. A comparison lists only what changed by more than the chance in the samples, so a short run can hide a small change: give both runs a few seconds of the work in question.

`<out>` ending in `.trace.json` is a Chrome trace (every thread's calls over time, for ui.perfetto.dev), `.txt` the text, anything else the report as JSON ([profiler-api.js](profiler-api.js), "THE REPORT"); `--profile` may be given more than once. `--profile-hz` sets the samples a second (1000), `--profile-threads all|js|main|workers` the threads. For a part of a run, call `bro.profiler.hotspots(fn)` in the script. A script cannot start a profile of its own while `--profile` runs.

### Why a thing is not seen

`bro.eye.why(scene, node)` and `bro.eye.why(element)` answer it: hidden, by
which parent; behind the camera or off-screen, by how far; covered, by what;
too small, facing away, or there and the color of what is behind it. They look
at the state and then at pixels, drawn with it and without it
([eye-api.js](eye-api.js)).

### Which value went wrong first

`bro.eye.watch({ speed: () => ship.speed, x: [ship, 'x'] })` reads each value
every frame. Its `report()` lists what went wrong, the earliest first: a value
that stopped being finite, jumped, wrapped, chattered, ran away, stopped or
changed type, with the frame, and for an `[object, 'property']` the line that
wrote it ([eye-api.js](eye-api.js)).

### Where a style comes from

`bro.eye.style(element, 'color')` gives the CSS declaration that won, with its
file and line, and each it beat with the reason: specificity, order, layer,
`!important`, or a value the property cannot take. For an inherited value it
goes up to the element that has it ([eye-api.js](eye-api.js)).

### An option nothing reads

When a script passes a function an option it never looks at, bro says so, with
the line and the name it may have meant:

```
[WARN] createBody() was passed 'gravty' and did not read it; is it 'gravity'? (it read: ...)
    at app.js:12:8
```

This covers every native function, for the objects it is passed and the
objects and arrays in those (`parts[].colour`), in `bro` and `bro-server`
as much as headless. Only what the script itself wrote is reported: an object
with a name in it that appears nowhere in the script (one function's result,
handed to another) is left alone. A function's first 64 calls with options are
looked at. A function that reads a name only in some cases does not read it in
the others, so a warning can be of an option that has no effect in this call.

The same goes for a property set on an element, a scene node or another of
bro's objects when the object has none of that name, which does nothing:

```
[WARN] HTMLDivElement has no 'innerHtml': setting it does nothing; is it 'innerHTML'?
[WARN] SceneNode has no 'twoSided': setting it does nothing; it is an option of what makes the node, and is read only then
```

A script keeps things of its own on such objects too (`el.total = 0`), so only
a name that all but matches one of the object's, or is one of a mesh's surface
options, is spoken of; one that begins with `_` never is.

And of CSS: a property there is none of, or a value the property cannot take,
in a sheet or an element's own style:

```
[WARN] 'display' cannot be 'flexx', in .bar: it does nothing; is it 'flex'?
    at app.css:12
[WARN] bro has no CSS property 'text-algin', in the style of <p#intro>: it does nothing; is it 'text-align'?
    at app.js:7:9
```

Custom properties (`--gap`) and prefixed names and values (`-webkit-...`) are
left alone, as is a value with a good one of the same property beside it in
the rule, which is there as a fallback. Values are checked where a property's
are few and known: keywords, colours and lengths.

`BRO_UNREAD_OPTIONS=0` turns all of these off.

### What a change changed

`--against <build>` runs a script in another build of bro and in this one, and says what differs. Keep the build before the change, change the engine, build, compare:

```
bro-headless --keep /tmp/before
bro-headless --against /tmp/before <app-directory> script.js [-- args...]
```

```
pictures: 3, 1 differ
  002-panel.png: 1.4% of its pixels, by up to 61 of 255, in 2 places, most at 320,96 64x32
      /tmp/bro-against-.../002-panel.png.compare.png
  (in each: before | after | how far apart, a row for each place, most changed first)
printed: 5 lines, 1 differ, 1 change from run to run of one build
    frames in a second: 98
        121 -> 97.5 (-19.4%)
time: 3.31 s, was 3.20 s (the quicker of 2)
```

The pictures are those the script takes (`screenshot`, `screenshotCanvas`), in the order it takes them; the lines are what it prints with `console`. Each build runs the script `--rounds` times (2), in turn, and what changes between two runs of one build is counted apart, so a clock or a random number in the script is not taken for a change. A printed number counts as different when the builds are further apart than their own runs are; more rounds tell smaller differences. Every other option goes to both builds. The pictures, both builds' output and the comparison sheets are left in a new temporary directory, or in `--compare-out <dir>`. The exit code is 0 when nothing differs, 3 when something does.

`<build>` is a directory with a `bro-headless` in it (one kept, another checkout's build, an unpacked release) or the executable itself. `--keep` copies the executable, the libraries beside it and `system/`.

## Headless globals

These functions are available in addition to all standard DOM APIs.

These are the test harness, the developer driving the app, not the app's own act. So under bro-headless the ones that write a file the script names (`writeFile`, `screenshot`, `screenshotCanvas`, `controlCommand('screenshot' | 'shot' | 'record', ...)`), `perf.loadShaderSet` reading its tree and `controlCommand('launch', id)` ask nothing of the app's grants (docs/apps.md, Permissions): a test writes its captures to `tests/out/` whatever the app declares. Everything the app's own code reaches (`fs`, `VideoEncoder`, `bro.window.captureScreen`, ...) stays gated in headless exactly as in a window, so a test script that writes with `require('fs')` runs with `--grant files`. A windowed bro installs the same globals for its self-tests, and there they ask the access gate as `fs` does: a refusal throws an Error with `code: 'EACCES'` and the absolute `path`, with nothing written.

### Core

| Function | Description |
|----------|-------------|
| `advanceTime(ms)` | Advance virtual time by N milliseconds (fires timers, rAF callbacks, and pending JS jobs) |
| `sleep(ms)` | Alias for `advanceTime` |
| `advanceRealtime(steps [, { targetHz, maxDtMs, minWallMs }])` | Pace N real-time-synced steps (default `steps = 1`, `targetHz = 60`, `maxDtMs = 50`, `minWallMs = 1000 / targetHz`), sleeping remaining frame time and pumping network + `BRO_CONTROL` requests; returns `{ steps, wallMs, simMs }`. |
| `runFrames(n, { stepMs, refreshHz, times }?)` | Run `n` frames of the windowed frame loop itself (layout and raster threads, offscreen present, idle holds), in real time (paced like a `refreshHz` swapchain, default 60; 0 unpaced) or, with `stepMs`, on a stepped clock. Returns `{ frames, presented, held, wallMs, frameMs }` (`frameMs`: each frame's wall time start to start, `{ mean, median, p90, p99, max, missed }`), and `times` (each frame's) with `times: true`. See "The windowed pipeline" below. |
| `wallSleep(ms)` | Block for N milliseconds of *real* wall-clock time without advancing virtual time. Gives real threads (network, child process, mic) time to produce work; pair it with `advanceTime()` to deliver that work into JS (see "Waiting in scripts" below). |
| `waitUntil(pred [, timeoutMs \| { timeoutMs, stepMs, wallMs, step }])` | Runs frames until `pred()` is truthy and returns that value, or returns `false` after `timeoutMs` of wall time (default 30000). Each frame is `step()` if given, else `advanceTime(stepMs)`, followed by `wallMs` of real time (see "Waiting in scripts" below). |
| `flush()` | Force layout recalculation (called automatically after `advanceTime`). Image decodes run off the page thread ([image-api.js](image-api.js)) as in a window: a flush settles the loads whose decodes have finished (natural size, `complete`, the `load` event queued as a task) and a frame paints the gap for the rest, so after `img.src = p` wait for `load`, `waitForImages()` or `perf.settle()` (its `images` kind) before using the image. A capture (`screenshot`, `getPixel`, `frameImage`) waits for the pictures it paints. `advanceTime`'s own per-step flushes leave the 3D scenes' render pending: it is drawn when the clock moves on (the next step), by a capture, or before a read of what a render drew (`perf.gpuFrameMs()`, `plantStats()`, `grassStats()`), so `advanceTime(50); frameImage()` draws the scene once, for the frame captured, not four times. A `flush()` you call draws them at once: after `advanceTime` it is a second render of the same frame, so leave it out of a loop that captures. |
| `waitForImages(timeoutMs?)` | Wait (at most `timeoutMs`, default 10 s) for the image decodes in flight and settle them as the frame after they finish does: natural size, `complete`, the `load` / `error` event queued as a task, `decode()` and `createImageBitmap` promises; then lay out. Returns true when none is left decoding. The clock does not move. |
| `assert(condition, message?)` | If the condition is falsy, logs `ASSERTION FAILED: message` and makes the run exit nonzero. It does not throw: it returns whether the condition held, and the script goes on, so a line printed at the end is no proof of a pass. Go by the exit code. |
| `skipTest(reason)` | This environment cannot test the script's subject (weights absent, platform-specific subsystem unavailable): the run exits 77, which `tests/run_tests.sh` reports as SKIP, never as a pass. Something that also failed still fails the run. The script keeps running, so do nothing further after it. |
| `missingGpuContext(kind)` | Call when `getContext('webgl2')` / `getContext('scene')` / `getContext('kernel')` returned null (or `bro.kernel.gpu` is false): records a test failure and logs the missing context. |
| `writeFile(path, data)` | Write `data` to `path` and return the byte count. A string is written as UTF-8; an `ArrayBuffer` or TypedArray is written verbatim (a view writes only its own range, not the whole buffer). Missing parent directories are created, like `screenshot()`. Throws on anything else object-shaped, and on an open/write failure, naming the path. Headless-only, so a bake/export tool can drop an asset next to its test; a shipped app gets no filesystem write from this. |

### Screenshots

| Function | Description |
|----------|-------------|
| `screenshot(path)` | Render the current frame to a PNG file. Composites scene layers (WebGL, Canvas 2D) with the HTML/CSS UI overlay. Missing parent directories are created, so a test can dump into `tests/out/` without anything having made it first. Throws on failure, naming the path. Warns, once a run, when a 3D scene in it still has work pending (a new scene's shadows are not there yet): `perf.settle()` first draws it finished. |
| `screenshot(path, selector)` | Render the current frame and crop to the element's bounding box before saving. Bounding box uses viewport-relative coords (matches `getBoundingClientRect`); at a device scale above 1 the crop, like the whole frame, is in device px. Transparent canvas pixels flatten to opaque black; for alpha-preserving canvas exports use `screenshotCanvas`. |
| `screenshot(path, x, y, w, h)` | Render the current frame and crop to the rect at (`x`, `y`), `w` x `h`, in document CSS px (the space `getPixels` reads); at a device scale above 1 the saved image is in device px. Parts of the rect outside the frame are cut off; throws if nothing is left. |
| `screenshotCanvas(path, selector)` | Snapshot a `<canvas>` element's surface to PNG, preserving alpha. Selector must point to a 2D canvas (not WebGL or scene). |
| `getPixel(x, y)` | Return `{r, g, b, a}` for the pixel at **document** coordinates, the same space `getBoundingClientRect()` reports in, so a probe can be compared against a measured rect with no inset arithmetic. Renders the full composited frame (HTML, Canvas, WebGL, scene) and reads back the pixel. Engine chrome (menu bar, docked inspector) insets the document within the frame; `getPixel` folds that in for you. Out-of-document coordinates return all zeroes. |
| `frameImage()` | The whole composited frame in device px, as ImageData (`{width, height, data}`): what `screenshot()` writes, for comparing frames in script. |
| `presentedImage()` | The frame the windowed frame loop (`runFrames`) last presented, in device px, as ImageData (null before any): what a window would show, compositor-only frames (a scroll layer moved with no record) included, where `frameImage()` records and rasters a frame of its own. |
| `setScrollLayerVerify(on)` | After each partial raster, raster the same recording whole beside it and compare pixel for pixel (a partial raster must equal a whole one): the page's own in the frame loop (`runFrames`, read back), counted in `perf.stats().paint.pagePartialMismatch` beside `pagePartialRasters`; why a pass of a changed page was whole instead is counted always, in `pageWholeHistory` (its pool copy's recording out of the damage history's reach) and `pageWholeArea` (it reached most of the surface). Returns the previous setting. |
| `setPaintCache(on)` | Turn the paint span cache on or off for every pass from here on (it is on by default); returns the previous setting. Off records everything and leaves the cache as it was: `frameImage()` with it on and off is an A/B of the cache against a full re-record. |
| `getPixels(x, y, w, h)` | A `w`×`h` block of `getPixel` probes from **one** composite, as `{width, height, data}` with `data` a `Uint8ClampedArray` of RGBA (ImageData-shaped). Same document coordinates and sampling as `getPixel`; texels outside the document are zeroes. Use it for any scan: each `getPixel` call composites and reads back the whole window, so a loop of a few thousand probes costs a few thousand frames (seconds on a GPU, minutes on a software device such as Lavapipe). |
| `getFramePixel(x, y)` | Same readback in **frame** coordinates: the whole composited window including engine chrome. Only needed when asserting something about the chrome itself (e.g. that the menu bar occupies the top strip); app content is easier to probe with `getPixel`. |

### Input simulation

All input functions go through the full engine pipeline (hit testing, focus management, event dispatch, bubbling). After each call, `flush()` is called automatically to process pending JS jobs.

Mouse coordinates are **viewport-relative**, matching `getBoundingClientRect()` / `clientX` / `clientY`. When the menu bar is shown (`bro.menu.show()`, hidden by default), the engine reserves a 28 px top inset and these helpers add it internally so `click(rect.x, rect.y)` works without offset math.

**Targeting a secondary window.** Every input helper below takes an optional
trailing `windowId`. Omitted (or `0`) means the main window, so existing
scripts are unaffected. Pass a `bro.window.open()` handle's `.id` to route the
event into THAT window's document instead:

```js
const win = bro.window.open('palette', { width: 300, height: 200 });
flush();
click(50, 30, 0, win.id);       // clicks inside the palette window
textInput('hi', win.id);        // types into its focused control
wheel(250, 40, 120, 0, win.id); // scrolls its overflow box
currentCursor(win.id);          // that window's resolved cursor
```

A secondary window has no menu-bar inset and no engine viewport scroll, so its
coordinates are plain window coordinates (which are also its document
coordinates), the top-inset adjustment is skipped for them. Realms are
isolated, so the child's side of an interaction is observed through
`win.capture()`. An unknown or already-closed id is a silent no-op; it never
falls back to the main window. Pointer lock and the gamepad/`"action"` stream
are the main window's (see [window-api.js](window-api.js)).

| Function | Description |
|----------|-------------|
| `click(x, y [, button, windowId])` | Simulate a mouse click at viewport coordinates (mousedown + mouseup) |
| `mouseDown(x, y [, button, windowId])` | Simulate a mouse button press |
| `mouseUp(x, y [, button, windowId])` | Simulate a mouse button release |
| `mouseMove(x, y [, windowId])` | Simulate mouse movement (triggers hover, mousemove events) |
| `pointerReports(type, reports [, { device, button }, windowId])` | One event of a pen (`device: 'mouse'`: of the mouse) with the reports behind it, as the window system gives them: `type` is `'move'`, `'down'` or `'up'`, and `reports` one or an array, oldest first, of `{ x, y, time, pressure, tiltX, tiltY, twist, tangentialPressure, eraser }`. `time` is in ms on a clock of the caller's own (default: 8 ms after the last report). Reaches the pointer event's fields, `getCoalescedEvents()` and `getPredictedEvents()`; see [pointer-api.js](pointer-api.js). `button: 2` while the pen is down is its barrel button |
| `currentCursor([windowId])` | Resolved OS cursor shape name for that window's current hover target (`"default"`, `"pointer"`, `"text"`, `"move"`, `"crosshair"`, `"wait"`, `"progress"`, `"not-allowed"`, `"ew-resize"`, `"ns-resize"`, `"nesw-resize"`, `"nwse-resize"`, `"none"`). Updated by every `mouseMove()` from the hovered element's computed CSS `cursor`; in windowed mode the same shape drives that window's real OS cursor. Each window resolves independently, a `cursor: pointer` element in a secondary window never changes what `currentCursor()` reports for the main one. |
| `takesPointerAt(x, y)` | Whether a click-through window (`bro.window.clickThrough`, docs/window-api.js) takes a pointer event at window point (x, y): the hit test lands on an element other than `<html>` / `<body>` (or the menu bar, an open dropdown, a system panel). Elsewhere input passes beneath the window. |
| `inputRegion()` | The same as rectangles, `[{x, y, width, height}, ...]` in window coordinates, computed from the current layout: what a Wayland / macOS click-through window hands its window system. A bro.json `"transparent": true` app's captures also carry real alpha (straight, as PNG and ImageData are). |
| `shellClaimsPointerAt(x, y)` | Whether bro's DRM shell host would give a pointer event at (x, y) to this document rather than the client window under it: the hit element or an ancestor has a computed `z-index` >= 1000 |
| `shellClaimsKeyboard()` | Whether the DRM shell host would give keys to this document rather than the focused client window: a rendered element carries `data-shell-keyboard` (not `="false"`), or a rendered text field / contenteditable has focus |
| `hostCompositorSocket()` | With `BRO_HEADLESS_COMPOSITOR=1` (an app granted `shell` only: `--grant shell`), the headless engine runs the DRM shell host's Wayland compositor, window manager and window frames, with no seat or KMS: the socket it serves (also exported as `WAYLAND_DISPLAY` to children), or `""` without one. Client windows are composited into `screenshot()`, with the pointer pictures a DRM session draws over them: a drag's icon (a client's, or the label of a drag from the page out to the clients) and the cursor picture of the client under the pointer (`wl_pointer.set_cursor`, hotspot on the pointer) |
| `hostPointer(type, x, y [, button \| wheelDy])` | A pointer event through the DRM shell host's input router, as libinput delivers it (`type`: `'move'`, `'down'`, `'up'`, `'wheel'`): to client windows, the shell's window frames or the document by the same rules as a DRM session. Returns whether the document received it. Without a compositor it goes to the document |
| `wheel(x, y, deltaY [, deltaX, windowId])` | Simulate a mouse wheel event (deltas in scroll lines, in the DOM's sense: +deltaY scrolls down, +deltaX right). A horizontal delta scrolls the nearest horizontal scroller that can still move that way; with Shift held (`keyDown` of a Shift key) a vertical delta scrolls horizontally, as in Chromium on Windows/Linux |
| `touchDown(id, x, y [, pressure, windowId])` | Simulate a finger landing. `id` is a caller-chosen contact id (reuse it for the move/up/cancel of the same finger; distinct concurrent ids are distinct fingers). Dispatches pointerdown (pointerType `"touch"`, unique pointerId ≥ 2) then touchstart. See [pointer-api.js](pointer-api.js). |
| `touchMove(id, x, y [, pressure, windowId])` | Move a live contact. Dispatches pointermove then touchmove. Travelling past the ~10px tap slop makes the contact a drag (no compat click on lift). |
| `touchUp(id, x, y [, windowId])` | Lift a contact. Dispatches pointerup then touchend; a clean primary-finger tap then synthesizes the compat mousedown → mouseup → click. |
| `touchCancel(id, x, y [, windowId])` | Abort a contact (the OS-cancelled-gesture path). Dispatches pointercancel then touchcancel, releases any pointer capture, never synthesizes compat mouse events. |
| `keyDown(keycode [, scancode, mod, repeat, windowId])`, `keyDown(keycode, { ctrlKey, shiftKey, altKey, metaKey, repeat })` | Simulate a key press. `keycode` is a keycode (platform/keys.h: a code point, or `0x40000000` + the scancode) or a name: a `KeyboardEvent.code` (`'KeyA'`, `'ArrowLeft'`, `'MediaPlayPause'`), a `KeyboardEvent.key` (`'Enter'`, `'MediaTrackNext'`, `'MediaTrackPrevious'`, `'MediaStop'`, `'AudioVolumeUp'` / `'AudioVolumeDown'` / `'AudioVolumeMute'`) or one character (`'b'`); a name sets the scancode too. An unknown name throws |
| `keyboardLayout(keys)` | The keyboard layout of the run, US-QWERTY until this is called: `{ KeyQ: ['a', 'A'], Digit2: ['é', '2', '~'], BracketLeft: ['dead:^', 'dead:¨'] }`, by `KeyboardEvent.code`, each key's characters plain, with Shift, with AltGr and with both; `dead:` marks a dead key. Keys left out are US-QWERTY's, and `keyboardLayout()` puts all of them back. `keyDown` by name, `KeyboardEvent.key` and `navigator.keyboard.getLayoutMap()` follow it; hold AltGr or Caps Lock with `keyDown(name, { altGraph: true, capsLock: true })` |
| `keyUp(keycode [, scancode, mod, windowId])` | Simulate a key release (`keycode`, and the modifiers by name, as for `keyDown`) |
| `textInput(text [, windowId])` | Simulate text input (for typing into focused input/textarea) |
| `imeCompose(text [, cursorPos, windowId])` | Simulate an IME composition (preedit) update on the focused input/textarea, or on a contenteditable host when the DOM Selection caret sits inside one, the same engine path as `TextEditing`. The preedit shows inline in `.value` as underlined provisional text; `cursorPos` is the composition cursor in characters within `text` (default: end). Fires `compositionstart` (first call) / `compositionupdate` and `input` with `inputType: "insertCompositionText"`. |
| `imeCommit(text [, windowId])` | Commit the composition with `text` (the same path as a real IME's `TextInput`): replaces the preedit, fires the final `compositionupdate` → `input` → `compositionend`, and records ONE undo entry for the whole composition. Without an active composition it behaves like `textInput(text)`. |
| `imeCancel([windowId])` | Cancel the composition (an empty editing event): removes the preedit, restores the pre-composition value/selection, fires `compositionupdate("")` → `input` → `compositionend("")`, leaves no undo entry. |
| `paste(text)` | Simulate paste on focused element with the given text (dispatches paste event, inserts into input/textarea) |
| `copy()` | Simulate copy on focused element (dispatches copy event, returns the selected text, a collapsed caret copies nothing) |
| `cut()` | Simulate cut on focused element (dispatches cut event, removes the selected range, returns the cut text) |
| `dropFiles(x, y, paths [, windowId])` | Simulate file drop at coordinates. `paths` is an array of file path strings (a bare string is accepted for one file). Dispatches dragenter → dragover → drop **once** for the whole gesture, with a real `File` for every path in `dataTransfer.files` (see docs/file-api.js), matching a real multi-file drop, which arrives as one `DROP_BEGIN`…`DROP_COMPLETE` group. |
| `dropText(x, y, text [, windowId])` | Simulate text drop at coordinates. Dispatches dragenter → dragover → drop with text data. |
| `setPickedFiles(paths)` | What the next `<input type=file>` click picks (a path string or an array of them). There is no native picker with no user present, so queue the choice and click the input as a user would; the click consumes it, and a click with nothing queued is a cancelled pick. See docs/file-api.js. The native file dialogs (docs/dialogs-api.js) take from the same queue; with nothing queued an open or folder dialog is a cancelled pick, while a save dialog accepts its default name unless `setDialogAnswer(false)` was called. |
| `lastFileDialogFilter()` | The filter string the last open/save file dialog was asked for, shown or not: `"Accepted files\|wav;mp3;..."` for an `<input accept>` click, `""` for none. How a test checks what a picker would offer. |
| `openedApps([{ clear }])` | What `bro.app.open` was asked to start: `[{ id, dir, from, command, args, cwd, spawned }]`, oldest first. Headless resolves the id and builds the command line but starts nothing (`spawned: false`). `{ clear: true }` also forgets them. See docs/app-api.js. |
| `notifications([{ clear }])` | The desktop notifications the page posted (`new Notification`, `bro.window.notify`), recorded and not shown: `[{ id, title, body, icon, silent, timeout, replacesId, appId, appName, via, actions, payload }]` (`via` is `"headless"`; `actions` is `[{ action, title }]`). `{ clear: true }` also forgets them. See docs/sys-api.js. |
| `clickNotification(id, action?)` | The user clicking notification `id` (from `notifications()`), or its `action` button: delivered at the next frame as a desktop click is (the window raised, `click` on the Notification or `notificationclick` on window). False for an id never posted. A launch from a click is `bro-headless <app> --notification <args>` (the args the desktop would pass). |
| `dismissNotification(id)` | The user dismissing it: `close`, else window's `notificationclose`. |
| `nowPlaying()` | What the desktop's media controls were last told: `{ playing, title, artist, album, artwork, duration, position, rate, actions }`, or `null` for nothing (`artwork` is a file; `position` is as of when it was told, and runs on). See docs/media-session-api.js. |
| `mediaCommand(action, seconds?)` | A media key or a button of those controls, at the next frame: `"play"`, `"pause"`, `"playpause"`, `"stop"`, `"previoustrack"`, `"nexttrack"`, `"seekbackward"`, `"seekforward"` (`seconds`: how far) or `"seekto"` (`seconds`: where to). |
| `audioDevices(list)` | The microphones and outputs of docs/media-devices-api.js from now on, all silent: `[{ kind: "audioinput" \| "audiooutput", id, name, isDefault?, tone?, gain?, noise?, hears?, hearsGain?, hearsDelay?, chirpEvery? }]`, `null` for none. An input hums at `tone` Hz (`gain` 0.25), hisses (`noise`), and hears the output whose id is `hears`, `hearsGain` as loud and `hearsDelay` seconds late (0.02). With `chirpEvery` it gives a 40 ms chirp, 300 to 3000 Hz, whenever `audioDeviceClock()` is a multiple of that. They run in real time: wait with `waitUntil(pred, { wallMs: 10 })`. |
| `audioDevicePeak(id)` | The largest sample such an output was given since it was last asked. |
| `audioDeviceClock()` | The seconds these devices run by: the machine's steady clock, the same in every process, so that a chirp given in one can be timed in another. |
| `audioDeviceSound(id, from, seconds)` | A `Float32Array` of what such an output played from `from` on by that clock, one channel at 48 kHz; at most the last second or so. |
| `notificationResponse(appDir, args, action?, close?)` | A click (with `close`, a dismissal) the desktop delivered to this process for a notification the app at `appDir` posted, `args` its activation text, as the macOS delegate hands it over (every bro app is one bundle there): `"queued"` when it is this app's (or names none), `"launched"` when another app was started for it (`openedApps()`, `from: "notification"`, `bro --notification <args> <dir>`), `"dropped"` otherwise. |
| `notificationActivations([{ clear }])` | What reached the page: `[{ type, id, action, payload, earlierRun, raised }]` (`type` is `"click"` or `"close"`; `raised` when a click raised the window). |
| `lastDownload()` | Absolute path of the file the most recent `<a download>` click saved, or `null` if none has. Lets a test assert on an app's export without knowing the user's Downloads folder. See docs/file-api.js. |
| `__host.setPower({state, percent})` / `__host.setPower(null)` | A battery for the engine instead of the machine's (`state`: `battery`, `charging`, `charged` or `mains`), so the battery saver (docs/settings.md, Power) turns on and off as it would; null gives the machine's back |
| `__host.setAppViewSliceMs(ms)` / `__host.setAppViewSliceMs()` | The time slice, on the real clock, of each `<appview>` that starts after the call, instead of 8 ms; without a number, 8 ms again. An app stopped from inside its own call to the host goes on only until its slice is spent, so a test of the code after that call gives it a long one |
| `__host.audioMasterGain()` | The audio output's master gain as the engine set it (volume, mute, the background volume) |
| `revealedPaths([{ clear }])` | The paths `bro.app.revealPath` was asked to show, oldest first; headless opens no file browser. `{ clear: true }` also forgets them. |
| `requestClose()` | What a click on the window's close button asks: fires the cancelable `beforeunload` at the window and returns whether the page let it close (false when a listener called `preventDefault()`). Headless never closes on it. See docs/window-api.js. |
| `setDialogAnswer(accept)` | What `alert`/`confirm`/`prompt` do with no user to ask. Headless never blocks on them: the message is logged and the call returns at once, accepting by default (`confirm` → `true`, `prompt` → its default value). Pass `false` to take the cancel branch instead (`confirm` → `false`, `prompt` → `null`) until set back. See docs/dialogs-api.js. Once called, it also answers bro's permission prompts (Allow / Deny); until it is, a permission prompt is refused and nothing is kept (docs/apps.md, Permissions). A shell serving the run's profile (another bro-headless under the same `BRO_APP_HOME`, `--grant permissions`, subscribed to `bro.permissions.on('request')`) is asked first and answers instead, waiting as a dialog would (tests/permissions/test_permissions_prompts.js). Only under a scratch profile: a headless run on the user's own profile never asks the desktop's shell. |
| `resize(w, h)` | Resize the virtual viewport. Each side is clamped to [1, 16384], the largest image a Vulkan device must support. |
| `setDeviceScaleFactor(s)` | Simulate a display with `s` device px per CSS px (a Retina Mac is 2), the way a windowed engine follows its window's backing scale. `devicePixelRatio` and `@media (resolution)` change, `resize` and matchMedia `change` fire, and the layer surfaces, the 3D scene and every captured frame render at `s`× (a `screenshot()` is `s`× the viewport). Layout, `getBoundingClientRect`, `click()` and `getPixel()` stay in CSS px. |
| `gamepadConnect([id])` | Connect a virtual gamepad; returns its slot index. Fires `gamepadconnected` on window, appears in `navigator.getGamepads()`. |
| `gamepadDisconnect(index)` | Disconnect a virtual gamepad. Fires `gamepaddisconnected`. |
| `gamepadButton(index, button, pressed [, value])` | Set a virtual pad's button. `button` is a W3C index (0-16) or name (`"south"`, `"start"`, `"lefttrigger"`, ...). `value` gives triggers an analog level (defaults to pressed ? 1 : 0). Press/release edges dispatch bound `"action"` events. |
| `gamepadAxis(index, axis, value)` | Set a virtual pad's stick axis. `axis` is 0-3 or `"leftx"`/`"lefty"`/`"rightx"`/`"righty"`; value -1..1. |

Note: `el.click()` (DOM method) dispatches a click event directly on the element without hit testing. `click(x, y)` (headless global) goes through the full engine input pipeline with hit testing, focus, and bubbling. Use this when testing user interactions.

### Text editing undo/redo

Every `<input>` (text-like types) and `<textarea>` keeps its own undo/redo
history for user edits, matching standard editor behavior:

- **Keys**: Ctrl+Z undoes; Ctrl+Y and Ctrl+Shift+Z both redo (Cmd variants on
  macOS). The keys act on the focused editing element only. Undo on an empty
  stack, or redo after a fresh edit (which clears the redo tail), is a no-op.
- **Granularity**: a run of consecutive typed characters at the caret is one
  undo step, as is a run of backspaces or forward-deletes. A run is broken by
  any caret/selection move (arrows, mouse, `setSelectionRange`), focus loss,
  or a >1 s typing pause. Paste, cut, typing over a selection, Enter in a
  textarea, and number-spinner steps are each their own step.
- **Selection**: undo restores the text *and* the caret/selection exactly as
  they were before the edit; redo restores the post-edit selection.
- **Events**: undo/redo fire the normal `input` event with
  `inputType: "historyUndo"` / `"historyRedo"`. A paste inserted through the
  engine reports `inputType: "insertFromPaste"`.
- **Programmatic writes clear history**: setting `.value =` from JS drops that
  element's undo and redo stacks (browser behavior). Ctrl+Z cannot cross a
  script's rewrite of the field.
- **Caps**: ~200 entries or ~1 MB of edit text per element; oldest entries
  drop first.

In headless scripts, drive it with `textInput(...)`, `keyDown/keyUp` (e.g.
`keyDown(122 /* z */, 0, 0x0040 /* LCTRL */)`), `paste(...)`, and `cut()`.

### IME composition

CJK (and dead-key) input composes through `imeCompose`/`imeCommit`/`imeCancel`
(table above). Semantics match browsers: the preedit is visible in `.value`
during composition (rendered with an underline and the composition-cursor
caret), a commit is one discrete undo entry from the pre-composition state, a
cancel restores it and leaves no entry, and anything that moves the caret or
focus mid-composition (mouse press, arrow/command keys, Tab, `.blur()`)
**commits** the current preedit rather than stranding it. The controls store
byte offsets internally, but `selectionStart`/`selectionEnd` at the JS
boundary are UTF-16 code units per spec.

**Contenteditable** composes too: with the DOM Selection caret inside a
`contenteditable` host (click into it first), the preedit is spliced
provisionally into the text node at the caret, `textContent` shows it,
`compositionstart`/`compositionupdate`/`compositionend` and
`input(insertCompositionText)` target the host element in the same order as
the controls, the preedit renders with the same thin underline plus the
composition-cursor caret, and the never-strand commits apply identically. If
the caret sits between elements (or in an empty host) the text node is
created by the same insertion rule regular contenteditable typing uses.
Undo matches the controls: a committed composition records one discrete
entry, so a single Ctrl+Z removes the whole committed run, and `imeCancel()`
records none, it removes the preedit and, when the composition had replaced
a non-collapsed selection at `compositionstart`, resurrects that selection
and its DOM. Engine-wide deviations shared with the controls: events dispatch after the
mutation, `beforeinput` is not fired for composition, and
`compositionstart`'s `preventDefault` is not honored.

### Editing commands (`document.execCommand`)

`document.execCommand(name [, showUI, value])` runs an editing command against
the current Selection, and `queryCommandSupported(name)` /
`queryCommandEnabled(name)` report whether a command exists in this build and
whether it would do anything right now. Names match case-insensitively.

Every supported command runs the *same* engine primitive as the key press it
names, one implementation, not two. So a scripted edit and a typed one
produce identical DOM, identical `beforeinput`/`input` events (a canceled
`beforeinput` blocks the command) and identical undo entries in one shared
history. `execCommand("undo")` and Ctrl+Z step the same stack.

| Command | Equivalent | Notes |
|---------|-----------|-------|
| `insertText` | typing | `value` is the text. Empty `value` is a no-op that still returns true and fires no events. Replaces a non-collapsed selection. |
| `insertParagraph` | Enter | Splits the paragraph, heading or list item the caret is in. At the end of a heading the new line is a plain one, and an empty list item leaves its list. |
| `insertLineBreak` | Shift+Enter | Inserts a `<br>`. |
| `delete` | Backspace | Deletes the selected range, else one character backward. At the start of a line, joins it to the one before. |
| `forwardDelete` | Delete | One character forward, or the next line joined to this one. |
| `bold`, `italic`, `underline` | Ctrl+B / I / U | With a caret, what is typed next. Also `strikeThrough`, `subscript`, `superscript`, `removeFormat`. |
| `foreColor`, `backColor`, `hiliteColor`, `fontName`, `fontSize`, `createLink`, `unlink` | | `value` is the colour, family, size or address. |
| `formatBlock` | | `value` is a tag: `h1`…`h6`, `p`, `div`, `blockquote`, `pre`. |
| `insertUnorderedList`, `insertOrderedList`, `indent`, `outdent`, `justifyLeft`, `justifyCenter`, `justifyRight`, `justifyFull` | | On every line the selection touches. |
| `insertHTML`, `insertImage`, `insertHorizontalRule` | | `value` is the markup, or the image's address. |
| `defaultParagraphSeparator` | | `div` (the default) or `p`: what Enter makes where no paragraph is. |
| `undo`, `redo` | Ctrl+Z / Ctrl+Y | False when the host's history has nothing in that direction. |
| `selectAll` | Ctrl+A | Selects the containing host's children, or the body's: the one command that works outside an editable. |
| `copy`, `cut`, `paste` | Ctrl+C/X/V | The page's clipboard (in headless, an in-process one; see below), not the `copy()`/`paste()` headless hooks. |

Returns false for an unsupported command, and for a supported one with
nothing to act on (no editable selection, empty history, collapsed selection
for copy/cut). `queryCommandState` and `queryCommandValue` say what the
selection has. In a `contenteditable="plaintext-only"` host, and in one that
is laid out inline, Enter is a line break and the formats are not enabled.

The arrows move by character, word, line and to the ends with the keys of the
platform, across elements and into empty lines, and so does
`getSelection().modify(alter, direction, granularity)`.

Unlike browsers, `paste`, `cut` and `copy` work from script without a user gesture.

### Clipboard

Headless has an in-process clipboard: `navigator.clipboard` (readText,
writeText, read, write with `ClipboardItem`), `execCommand('copy')`, Ctrl+C/V
and `<terminal>` copies all share it, and nothing reaches or reads the
machine's clipboard, so a test's round trip is exact. Images go through it
too (`image/png`; a bitmap put there reads back as PNG). Set
`BRO_HEADLESS_SYSTEM_CLIPBOARD=1` to use the real OS clipboard instead, for
checking what other apps paste. See [clipboard-api.js](clipboard-api.js).

### Settings

The `bro.settings` API is available in headless mode for reading and writing persistent engine settings (graphics, audio, input, action bindings). See [settings.md](settings.md) for the full API reference. A run keeps settings of its own, deleted at exit, so a test never touches the user's. With `BRO_SETTINGS_FILE=<path>` the app's settings are kept in that file instead and stay after exit, for a test of what one run leaves the next (tests/settings/test_window_prefs.js).

### Window management, screen, and battery

`bro.window`, `window.screen`, `window.open`, and `navigator.getBattery` all install in headless mode, pinned for determinism ([window-api.js](window-api.js)): flag/limit setters (borderless, alwaysOnTop, min/max size) round-trip against a window that exists in the process alone (src/platform/offscreen); state-affecting ops (minimize/maximize/restore, setPosition, moveToDisplay) no-op; `getDisplays()` answers one virtual 1920x1080 display at 60 Hz on every machine; `screen.*` pins to the window's size; `window.open` never shells out for an external URL (it returns null) but opens an app-relative src as a hidden bro window and returns its handle, as `bro.window.open` does; `getBattery()` always resolves the no-battery shape `{charging: true, chargingTime: 0, dischargingTime: Infinity, level: 1}`.

### CSS/Layout inspection

| Function | Description |
|----------|-------------|
| `inspect(selector [, verbose])` | Return formatted box model, position, computed styles, and DOM info. Pass `true` for verbose (all styles). See [inspect.md](inspect.md). |
| `inspectTree(selector [, depth])` | Return a tree view of element layout (sizes + positions). Default depth 3. Traverses shadow DOM. |
| `computedStyle(selector [, property])` | Return a specific computed style value (string), or all styles as a JS object. |
| `elements(selector)` | Return a summary of all matching elements with sizes and positions. |
| `inspectOverlay(panel, selector [, verbose])` | Same output as `inspect()`, but resolves `selector` inside a **system panel's** document (`"perf"`, `"menu"`, `"nav"`, `"settings/video"`, ...) instead of the app's. Throws if nothing matches. |
| `inspectOverlayTree(panel, selector [, depth])` | Same output as `inspectTree()`, rooted at a system panel's element. Default depth 3. |
| `overlayPanels()` | Array of the loaded system panels' names: the values `inspectOverlay`/`inspectOverlayTree` accept. |

### Text shaping (`bro.text`)

A diagnostic view of the shaper's cluster map and the bidi resolver, not an
app-facing text API, but installed unconditionally in **both** headless and
windowed mode, which makes it the way to assert shaping and bidi behavior from
a script. All offsets are **byte** offsets into the UTF-8 string (the engine
works in bytes here; `selectionStart`/`selectionEnd` on the DOM controls are
UTF-16 per spec). Everything that needs a renderer returns `null` when there
isn't one.

The options bag is shared by the first four functions:
`{ family: 'Arial', size: 16, weight: 400, italic: false, letterSpacing: 0, wordSpacing: 0 }`:
every key optional, defaults as shown.

| Function | Description |
|----------|-------------|
| `bro.text.shape(text, opts)` | Shape `text` → `{text, glyphCount, width, clusters}`. Each cluster is `{start, end, x, advance, glyphs, rtl}`, its byte span, x offset and advance within the run, how many glyphs it produced, and whether it resolved RTL. |
| `bro.text.byteOffsetToX(text, opts, byteOffset)` | Caret position for a byte offset → `{x, isLeadingEdge}`, plus a `secondary` caret of the same shape at a directional boundary. |
| `bro.text.xToByteOffset(text, opts, x)` | The inverse: nearest byte offset for an x position within the run. |
| `bro.text.clusterRange(text, opts, byteOffset)` | `{start, end}`: the byte span of the cluster containing that offset (grapheme-safe caret movement). |
| `bro.text.cacheStats()` | `{hits, misses}` for the shaping cache. Useful for asserting that a re-render reused shaped runs instead of re-shaping. |
| `bro.text.bidi(text [, base, override])` | Run UAX #9 over `text` → `{paragraphLevel, uniform, levels, runs}`. `base` is `"auto"` (default, P2/P3), `"ltr"` or `"rtl"`; a truthy `override` applies a directional override. `levels` has one entry **per codepoint**; `runs` is `[{start, end, level}]` in byte offsets. |
| `bro.text.bidiReorder(levels)` | Rule L2 applied to an array of levels → the logical index for each visual slot. |

### Performance

`perf` measures what a change costs the style and layout passes, the two that a
DOM update actually pays for, and the two a screenshot can't show you.

| Function | Description |
|----------|-------------|
| `perf.now()` | Real wall-clock milliseconds. **Use this, not `performance.now()`**: in headless that one rides virtual time (see below), so it is frozen between `advanceTime()` calls and reports 0ms for work that took a second. (Windowed and server runs interpolate it from wall time instead, so an app profiling its own render frame there gets a real number; headless stays frozen on purpose, so a test measuring across N virtual milliseconds gets exactly N back.) |
| `perf.threadCpuMs()` | The main thread's own CPU time in milliseconds (fine-grained: `CLOCK_THREAD_CPUTIME_ID`, or the thread's cycle count over the TSC rate on Windows). Use it to bound the engine's own work in a test that must hold on a loaded machine: wall time also counts the time other processes had the core, CPU time does not. It does not count waiting (on a lock, the GPU, a sleep). |
| `perf.reset()` | Zero the counters. |
| `perf.stats()` | The counters since the last reset (CPU style/layout only). |
| `perf.gpuFrameMs()` | **Real GPU milliseconds** for the last `flush()`'s 3D scene render, from Vulkan timestamp queries written at the start and end of each scene's render (summed over the page's scenes). Blocking: it waits for that render's submission, so each call returns an isolated per-frame GPU cost. `perf.gpuFrameMs({ wait: false })` waits for nothing: it returns the oldest render that has finished and was not read yet (the previous answer when none has), so a loop reading it every frame reads each render once, a frame or so behind, and its frames overlap the GPU's as a window's do. This is the number to trust for 3D/render perf; wall-clock around `flush()` returns *before* the GPU runs the draws and so measures nothing. Returns `-1` for a 2D-only page or before the first scene flush. A GPU kept busy frame after frame can slow down after a minute or so (a laptop or APU's sustained power limit: on halo the same frames ran 2 to 4 times as long), so a long trace should let the GPU rest between frames (`wallSleep`, about twice the frame's time). |
| `perf.presentMs()` | The newest finished present's GPU milliseconds, `{ total, picture }`: `total` putting the frame's layers on the target, through the viewer's picture pass when there is one, and `picture` that pass's own part (0 with a neutral picture). Never waits; `-1` each before a present has finished or where the GPU has no timestamps. After a capture (`getPixel`, `frameImage`) the present it made is finished. `__bro.perf.present` and `.picture` read the same. |
| `perf.cpuPasses()` | Where the CPU time of the window's frames (`runFrames`) since the last call went, each a mean in milliseconds: `{ frame: { whole, script, tick, composite, present, ... }, scene: { gates, lights, "shadow plan", "draw lists", <pass>: ms, ... } }`. `frame` has the phases of a frame on the main thread (`script` is part of `tick`, and a scene's render is in neither: it is what `whole` has besides), `scene` the steps of a scene render, the time on that thread alone. Free: no sampling, and nothing to turn on. |
| `perf.gpuPasses()` | The last timed 3D scene render's GPU milliseconds pass by pass, `{ name: ms, ..., compute: {...} }` (below). The first call turns the per-pass timestamps on and returns `{}`. |
| `perf.drawCounts()` | What the camera was sent in the last 3D scene render, draw by draw, the most triangles first: `[{ name, level, instances, each, triangles, translucent }]`, `instances` those left after the GPU's own frustum and occlusion culling, `each` one's triangles, `level` the node's level of detail (the finest 0). The first call turns the counting on and returns `[]`; waits for the render it reads. Shadow pages, volumes and voxel worlds are not in it, and a big static mesh counts whole though only its chunks in view are drawn. Triangles far past the pixels they cover are where a pass whose time hardly falls with the resolution goes. |
| `perf.pendingWork()` | The 3D scenes' settle state: what they still build or converge for the current view, one string a kind of work (`["pipelines: 3 building", "exposure: 0.42 EV from its meter"]`), `[]` once settled. See "Settling a scene" below. |
| `perf.kernelTimes()` | The GPU milliseconds of every `bro.kernel` dispatch the GPU has finished since the last call, summed by kernel: `{ k_detail: { ms, dispatches }, ... }`; a kernel run in the background stream between the frames (a tile cache's production, tiles-api.js) is listed apart as `"k_detail (background)": { ms, dispatches, background: true }`. The first call turns the timestamps on (two queries a dispatch; nothing is written before it) and returns `{}`. The timestamps serialize the stream: untimed, dispatches that touch no common bytes overlap on the GPU (`render::VulkanCompute` barriers only where one reads or writes what another wrote, or writes what it read), and timed each runs alone, so a batch of small dispatches measures slower than it runs, and one dispatch's ms can include the tail of the one before it. Waits for nothing, so read it after a blocking read or a few flushed frames. |
| `perf.settle({ maxFrames: 4000, held: true, exposure: true, kinds, stallFrames: 600 })` | Frames (1000/30 ms each) until `pendingWork()` is empty, on a held clock: `{ settled, stalled, frames, pending, waited: { kind: frames }, coveredBy }`. Below. |
| `perf.measure({ frames: 120, warm: 0, step, budget: 1000/360, stepMs: budget, held: false, kernels: true })` | A run of frames in motion measured: `step(i)` (the camera moved, the sun turned) before each, then one tick of the clock of `stepMs` (at most 16: one page frame, its rAF, and the render it asks for), the scene render's GPU ms (`perf.gpuFrameMs`) and the `bro.kernel` dispatches' (`perf.kernelTimes`) waited on, then the frame's refinement (the background work held for the gap after it: tile production, `bro.kernel.background`) run to its end before the next frame begins, as a vblank's wait would leave it the time to. `{ frames, budget, gpu, kernels, total, wall, passes, kernelsBy, background, backgroundBy, refine, over, spill, spikes }`: `gpu`/`kernels`/`total` (their sum)/`wall` each `{ mean, median, p90, p99, max }` ms, `passes` and `kernelsBy` the mean ms a frame by name, `over` the frames whose total passed `budget`, and `spikes` those frames, each `{ frame, total, gpu, kernels, passes, kernelsBy, background, backgroundBy }` with the passes and kernels of a tenth of the budget or more. `kernels` are those on the graphics queue, in the frame's length; `background`/`backgroundBy` the kernels of the refinement, not in `total`; `refine` (`{ mean, ... }`) its whole GPU ms a frame, each submission from the start of its work to its end; `spill` the frames whose `total` plus `refine` passed `budget`: where a window's refinement would run into the next frame. A throw from `step` ends the run with it. `kernels: false` measures with the per-dispatch timestamps off (the prior setting restored after): the dispatches overlap as they do untimed (see `perf.kernelTimes`), so `refine` and `converge` are the real ones, while `kernels`, `kernelsBy`, `background` and `backgroundBy` read 0. `converge: N` (or `{ maxFrames: 600, kinds }`) then runs frames with no step, paced and measured alike, until nothing (of `kinds`, as `perf.settle` takes them) is pending or N frames: `converge: { settled, frames, pending, total, refine, over, spill }`, how long the view takes to finish refining after the motion at the budget's frame rate (`perf.settle`'s frames are 30 fps ones). tests/scene/test_perf_measure.js. |
| `perf.shaderWork()` | The process's first-use shader work so far: `{ pipelines, pipelineMs, stages, stageMs }`, the graphics and compute pipelines created and the driver's time creating them (on any thread), and the brokernel stages compiled for the scene's draws (mesh, shadow, volume) and the time they took, on-disk kernel-cache hits included. Run with `BRO_KERNEL_CACHE_DIR` / `BRO_PIPELINE_CACHE_DIR` pointed at empty directories for a cold load's cost. |
| `perf.asyncShaders([on])` | Whether the scene's frames skip what is still compiling or building (a window's policy and headless's default; a capture draws what its frame skipped) or wait for it (docs/code-cache.md "Pipelines built off the frame thread"). `on` sets it for the process from now on; returns the policy in force. tests/scene/test_async_settle.js settles one scene each way and compares them. |
| `perf.loadShaderSet(dir)` | Load shader set B, the scene's shaders compiled from another shader tree. `{ dir, shaders, differing, pipelines, twinned, failed }`. See "Shader A/B" below. |
| `perf.useShaderSet('a' \| 'b')` | The set the scenes draw with from now on. |
| `perf.compareShaders({ b: dir, frames: 60, warm: 4, held: true })` | Sets A and B measured on the same view, frame by frame in pairs: each set's frame and pass GPU ms, and B's difference from A with its spread. Below. |

Measuring GPU frame cost: drive the camera directly (suppress the app's rAF so it can't clobber it), `flush()`, and read `perf.gpuFrameMs()` each frame; each read serializes on that frame's query, so summing gives a clean average:

```js
window.requestAnimationFrame = () => 0;        // stop the app driving the camera
const cam = { mode:'perspective', fov:58, aspect, near:1, far:120000,
              position:[px,py,pz], target:[tx,ty,tz], up:[0,1,0] };
for (let i = 0; i < 40; i++) { scene.setCamera(cam); flush(); }  // warm/stream
perf.gpuFrameMs();                              // drain the pending query
let sum = 0;
for (let i = 0; i < 200; i++) { scene.setCamera(cam); flush(); sum += perf.gpuFrameMs(); }
console.log(`${(sum/200).toFixed(2)} ms/frame (${(200000/sum).toFixed(0)} fps)`);
```

Toggle a subsystem's scene nodes `.visible` on/off across two such runs and subtract to attribute GPU cost to it. The absolute numbers track real windowed framerate.

Where a frame's GPU time went: `perf.gpuPasses()` returns the last timed scene render pass by pass, and draw by draw inside the opaque pass, as `{ name: ms, ... }` (`{ setup: 0.02, shadow: 0.81, 'opaque:static': 0.27, ..., rest: 0.11 }`: each the time since the mark before it, a name marked twice summed, `rest` the last mark to the render's end), the async compute stream's stages under `compute` when the frame had one, led by `start`, when the stream began after the graphics did (negative: before), so a graphics pass that waits on the compute can be told from one that is slow. The first call turns the marks on (each pass end then writes one timestamp; before it nothing is written), so it returns `{}`: flush a frame and call it again. The shadow pass's casters are named by where they go and their mesh kind, the overlays drawn each frame as `shadow:moving:<kind>` and the cached pages redrawn as `shadow:pages:<kind>` (`shadow:moving:skinned`, `shadow:pages:static`, ...), a run of casters under one name timed as one, each part's end as `shadow:moving` / `shadow:pages`. A GPU number read while the CPU is slow is inflated by the GPU clocking down between frames, so compare passes within one render, not across runs with different CPU loads.

#### Settling a scene

A still or a cost wants the scene finished for its view: its pipelines built, its shadow pages and atmosphere made, the exposure at its meter. The renderer reports what is pending (`SceneRenderer::pendingWork`), so no app polls it. `perf.pendingWork()` reads it as of the newest render; `perf.settle()` runs frames until it is empty:

```js
setShot('low');                         // the view
const s = perf.settle({ maxFrames: 8000 });
// { settled: true, stalled: false, frames: 41, pending: [],
//   waited: { 'world service': 12, exposure: 41 }, coveredBy: null }
screenshot('low.png');
```

The kinds now reported: `pipelines` (pipelines still building off the frame thread, or draws the newest frame skipped for one), `view` (a new scene drawn whole fewer than four times: what its first frames ask for, the shadow pages above all, is not yet read back from the GPU), `world service` (jobs left queued whose error is over a pixel: shadow pages, atmosphere tables), `exposure` (auto exposure more than a tenth of a stop from its meter), `tiles` (a `bro.tiles` cache's wanted tiles not yet produced, or its height ranges not yet read back: docs/tiles-api.js), `images` (image decodes queued or running, or finished and not yet settled into their elements). Siblings add their own kinds through `Engine::addPendingWorkSource`, and a page what it streams for a scene through `scene.setPendingWork(kind, count)` (docs/scene-api.js). `perf.settle` runs one frame before it reads anything: the newest render, and what the page streams in its own frames (a tile cache selects in its update), may predate what the script just changed, so the page's frame loop runs as usual while it waits (a script that stubs out `requestAnimationFrame` stops the page's streaming with it). It ends once nothing has been pending for four frames running, as what a frame asks for (the shadow pages its depths name) is read back from the GPU frames later: a settled scene takes four.

- **Held clock.** `held` (default) holds the scene's clock (`bro.time.scale` 0) while it waits: the world service's work goes on frame by frame, the wind, sway and drift do not, so the picture after is the same moment however long the wait took. The exposure is let adapt over each held frame (`exposure: false` holds it too).
- **Budgets.** While it waits, every world service spends at least its settle budget a frame (`WorldServiceConfig::settleMs`), as after a view cut: the frames run for their results, not to a frame time.
- **`kinds`**: wait for those kinds only (`['world service']`).
- **Stalls.** Work whose reasons do not change for `stallFrames` frames is not coming in: the wait ends there, `stalled: true` and the reasons in `pending`. Frames while pipelines build (wall-clock work, under `perf.asyncShaders(true)` the frames skip it) do not count: each waits a moment for them instead, whatever `kinds` hides.
- **What covers it.** `coveredBy` is the selector of an opaque box over the scene (a loading screen the page has not taken down, a menu), `null` where the scene is seen; a warning says so too. The wait does not go on for it: `waitUntil(() => !document.querySelector('#loading'))` does.

#### Shader A/B

Two builds measured one after the other drift apart with the GPU's clocks (5-15% between runs, an unchanged control included). `perf.compareShaders` measures two sets of the scene's shaders in one process, on the same held view, a frame of each in turn, so drift hits both alike:

```js
const r = perf.compareShaders({ b: 'D:/scratch/shaders', frames: 60 });
// r.a.frame, r.b.frame:        { mean, median, min }   GPU ms
// r.a.passes['shadow'], ...:   { mean, median, min }   (compute stages as 'compute:<name>')
// r.diff.frame, r.diff.passes['shadow']: { ms, median, se, pct }   B - A
// r.set: { dir, sources, shaders, differing, pipelines, twinned, failed }

// An app's hook against an edited copy of it, by name (a hook's `file`, or a
// module given to a hook in `modules`):
const text = fs.readFileSync(bro.resolvePath('/app/ground_mesh.bk'), 'utf-8');
perf.compareShaders({ b: { sources: { 'ground_mesh.bk': text.replace(OLD, NEW) } }, frames: 60 });
```

- **The sets.** Set A is what the scene runs (the embedded brokernel sources, or `BRO_SCENE_SHADER_SOURCE`'s, and the app's hooks as given). Set B is the same shaders compiled from `dir`, a shader tree in the layout `BRO_SCENE_SHADER_SOURCE` takes (a copy of `src/scene/vulkan/shaders`, edited), and/or with `sources` by name (`{ dir, sources }`): a hook whose `file` is a name takes its source, a module given to a hook of a name (in `modules`, as `scene.reloadShaders` matches them) takes it, and an engine shader file (`'common/lighting.bk'`) is read from it. The built-in shaders and the hooks alike: every scene pipeline whose SPIR-V differs under B gets a twin built from B's, the pipelines made before the load included; both stay compiled, and the scene binds the twin while B is active, so a switch costs nothing (where swapping a hook's source between frames, `reloadShaders`, rebuilds its pipelines and stalls the frames about the switch, and the GPU clocks down in the stall). A shader that does not compile from B keeps A's (named in `failed`, the error logged). `perf.loadShaderSet(dir | { dir, sources })` loads (or replaces) set B on its own; `compareShaders({ b })` loads it when it is not the one loaded (given sources, always).
- **The frames.** `warm` frames of each set, then `frames` pairs, one frame of A and one of B in an order drawn at random a pair (a fixed seed): work the scene spreads over frames in a cycle (the shadow pages' redraws) falls on both alike, where a fixed A B B A order gives each set the same phases of it every time. Each frame's GPU ms is waited on (`perf.gpuFrameMs()`), its passes read (`perf.gpuPasses()`). The difference is taken pair by pair: `ms` its mean, `se` the mean's standard error, `pct` the mean over A's mean. On an identical copy every pass over 0.1 ms comes within a percent or two, inside its `se`.
- **Stills.** `perf.useShaderSet('b')` draws with B from now on, so `perf.settle()` then `screenshot()` is B's picture at the same held moment as A's. What the scene keeps across frames (the shadow pages) is whichever set last made it.
What a shader costs the GPU's register file: run with `BRO_VK_PIPELINE_STATS=1` (and `BRO_PIPELINE_CACHE=0`, so every pipeline is built) and each scene pipeline logs the driver's statistics per stage as it is created (`pipeline stats [mesh kind 8 cluster raster 2] FS: Register Count=80 ...`; VK_KHR_pipeline_executable_properties, where the device has it). Registers set occupancy: a variant past 64 a thread runs fewer warps to hide its texture fetches.

When the device is lost, the log says what the driver knows of why (VK_EXT_device_fault): its own words and the addresses that faulted. Run with `BRO_VK_ADDRESSES=1` and it says what each of them was too: the buffer or image it was bound to, or the last one that had it and how long ago that was given up (VK_EXT_device_address_binding_report; a callback an object, so only for finding a fault). On macOS the address is only in the system's own report (`bif0_fault` in `/Library/Logs/DiagnosticReports/gpuEvent-*.ips`): there the log names a file with every buffer, its address if shaders reach it by one (else 0), when it was given and taken back, and when memory was freed, to look it up in. Scene passes and kernels are labelled by name as they are recorded (VK_EXT_debug_utils), for a driver or a capture that tells of work by its labels. What a frame wrote for the GPU is overwritten with `0xDB` once the frame is done, so an address made of those bytes was read from where nothing had been written.

`perf.stats()` returns, accumulated over every style/layout pass since the reset:

| Field | Meaning |
|-------|---------|
| `styleMs` | `resolveStyles()`: selector matching + the computed-style diff |
| `cascadeMs` | of `styleMs`: time inside htmlayout's `Cascade::resolve()`, per element |
| `styleDiffMs` | of `styleMs`: diffing each element's old and new computed style |
| `styleManagersMs` | of `styleMs`: the transition/animation hooks and their overrides |
| `genContentMs` | of `styleMs`: `::before`/`::after` resolution for the restyled elements |
| `pseudoResolves` | `Cascade::resolvePseudo()` calls (two per restyled element when the sheet has any `::before`/`::after` rule) |
| `buildMs` | rebuilding the whole layout tree from the DOM |
| `invalidateMs` | carrying element dirt into the layout tree, including per-element subtree rebuilds |
| `layoutMs` | `layoutTree()` itself: the sum of the three sub-passes below |
| `layoutTreeMs` | in-flow layout, the only sub-pass that is incremental |
| `layoutAbsMs` | positioning absolute/fixed boxes |
| `layoutHitMs` | caching per-node subtree hit bounds |
| `syncMs` | writing the resulting boxes back onto elements |
| `totalMs` | the sum of the above |
| `passes` | how many layout passes ran |
| `elementsStyled` | elements whose computed style was re-resolved |
| `stylesKept` | of `elementsStyled`: every input to the style (matched rules, inline style, what the parent hands down, the sheets, media, root font size) equal to last time, so the style it had stands and nothing downstream runs (`src/dom/style_share.h`). A detached element put back unchanged lands here. |
| `stylesShared` | of `elementsStyled`: copied from an element earlier in the same restyle with equal inputs (siblings built alike) |
| `stylesResolved` | of `elementsStyled`: resolved in full by the cascade. |
| `nodesLaidOut` | layout nodes that ran a formatting context |
| `nodeVisits` | every `layoutNodeInner()` call, including re-entrant ones: a flex or grid container lays an item out to measure it, then again to push the resolved size through. `nodeVisits` far above `nodesLaidOut` means the pass is dominated by re-measurement, not by what changed. |
| `nodeRevisitsSkipped` | same-pass re-visits answered from the box: a flex or grid container asked for an item's layout again with every input equal to the last time (available size, override, and the preset size it wrote in), so nothing was re-run. Nested flex re-visits each level from every visit of its parent; this is what keeps that from doubling per level. |
| `nodesReused` | layout nodes handed back from cache untouched |
| `flowSteps` | children of long lists of blocks (32 or more) the block flow was run over: the changed ones, and those after them until the flow stands where it did. A row that changes height or is hidden moves every row after it. |
| `flowBounds` | children of such lists whose hit bounds were looked at |
| `boxesSynced` | boxes looked at to write the layout back to the elements |
| `measureCalls` | text measurements (shaping) requested |
| `styleLookups` | string-keyed style map lookups inside `layoutTree()` |
| `reuseFailDirty` | nodes re-laid because they (or a descendant) really changed |
| `reuseFailAvailW` | nodes re-laid because their available width differed from cache |
| `reuseFailAvailH` | nodes re-laid because their available height differed from cache |
| `reuseFailOverride` | nodes re-laid because their flex width override differed |
| `treeRebuilds` | layout subtrees rebuilt from the DOM |
| `layoutSubtreesKept` | element layout subtrees those rebuilds kept: a child still there keeps its layout nodes and cached geometry, and one taken out parks them on its element, so putting it back (a view switch, a list re-filled) lays out only what changed. A subtree parked under another parent, or before the viewport or root font size moved, keeps its nodes but is laid out again. |
| `scene` | 3D frustum-culling counters from the most recent frame, summed across all scene graphs: `{mesh,instanced,splat,particles,billboards,shadow}{Drawn,Culled}` (shadow counts are per caster × shadow view), plus `shadowPagesNeeded` / `shadowPagesDrawn` / `shadowPagesResident`, the cached shadow pages the newest marking named, drawn into the cache this frame (0 in a still scene), and sampled this frame (`scene.cullStats()` also has `shadowPagesDynamic` / `shadowPagesWanted` / `shadowPagesEvicted` / `shadowPagesBuilding` / `shadowViews`); the world service (`worldBudgetMs` / `worldSpentMs` / `worldJobs` / `worldQueued` / `worldWorstError`; see `SceneCullStats` in `docs/scene-api.js`). Per-graph numbers: `scene.cullStats()`; escape hatch: `scene.setFrustumCulling(false)`. See `docs/scene-api.js`. |
| `dom` | The detached-tree sweep (`src/bronze_host/host_node_sweep.h`), current rather than since the reset: `nodes` the live documents own, `entries` / `live` / `wrapped` in the host's node registry (all entries, those with a node, those with a JS wrapper), the sweep's running totals `passes` (frames it had work on), `collections` (the ones it asked for itself), `treesFreed`, `groupsDied`, `groupsSurvived` (lived through a full collection), `groupsPromoted` (brought back by a touch), its per-frame slice `lastPassMs` and `maxPassMs` (the longest since the last `perf.stats()` read, which resets it), `lastCollectMs`, and what is outstanding: `demotedTrees` in `groups`, and `queued` candidates. A UI that rebuilds from templates should hold `nodes` and `entries` flat. `__host.domSweep()` does all the outstanding work now, collections included. |
| `paint` | The paint span cache (`src/layout/paint_cache.h`), since startup: `enabled`, `reused` / `recorded` spans (`reusedScrolled`: reused under a translate after a scroll of the document or an element moved them), the windowed frame loop's base `records` and their main-thread `recordMs` (record and damage diff) and its `rasterPasses` and `rasterMs` (raster thread), and `misses`, why each recorded span was not reused: `new`, `changed` (something under it was stamped), `moved`, `clip`, `context` (cache emptied: viewport, fonts, top layer), and the volatile kinds never reused (`layerBreak`, `control` (a focused one), `video`, `terminal`, `animatedImage`, `pendingImage`); `scrollLayers`: `layers`, scrollers composited as a layer of their own (`src/layout/scroll_layer.h`), and `vetoes`, why the others were painted in place (`nested`, `roundedClip`, `effects`, `positioned`, `sticky`, `layerContent`, `control`, `video`), counted pass by pass; `placedLayers`, promoted elements the compositor placed, summed over raster passes (an element animating a scale, a move and its opacity, under no clip of an ancestor's but rects (which the compositor cuts it to), is painted at rest into a surface the size of what it paints and scaled, moved and faded as it is composited; promoted paint painted in goes into pieces of its own between them, in the page's order: `DrawTraversal::setPromotedPlaced`; an element the page paints over, a later box overlapping it that is not promoted too, is painted in with the page, not promoted), and `placedRasters`, how many of those drew one (once per pool copy while what it paints at rest holds). |
| `bronze` | Bronze heap & compartment telemetry: `heapUsedBytes`, `heapCommittedBytes`, `gcCollections`, `gcPauseNs`, `gcFullCollections`, frame-span GC cycles (`gcCycles`, `gcCycleFrames`, `gcCycleOpen`), `shapeTransitions`, and total child-compartment slice `compartmentOverruns`. |
| `compartments` | Array of live child compartments (`<appview>` / `<iframe>`), each `{ id, kind, name, responding, overruns, longestOverrunMs, longestOverrunSite }`. |
| `processBytes` | The process's private committed bytes (Windows; resident bytes on Linux; the physical footprint on macOS). |

**The counts matter more than the milliseconds.** Layout and style are both
incremental: a change is supposed to cost time proportional to what it changed,
not to the size of the document. `nodesLaidOut` is what tells you whether that
actually happened. A change to one element that comes back having laid out
thousands of nodes has an *invalidation* bug, something marked more dirty than
it had to, and no amount of making layout faster will fix it. Likewise a large
`measureCalls` says the cost is text shaping, not boxes, and `styleLookups`
far out of proportion to `nodeVisits` says some pass is re-deriving style
across whole subtrees instead of touching only what changed. When
`nodesLaidOut` is high, the `reuseFail*` counters say why: `reuseFailDirty`
is real invalidation (look upstream at what got marked), while the other
three mean clean subtrees are being offered different layout inputs than
they were cached under, a cache-defeat inside layout itself.

```js
// What does one slider drag event cost?
const slider = document.querySelector('#gain');
perf.reset();
const t0 = perf.now();
for (let i = 0; i < 20; i++) {
  slider.value = String(i / 20);
  slider.dispatchEvent(new Event('input'));
  flush();                       // run the style + layout passes
}
const wall = (perf.now() - t0) / 20;
const p = perf.stats();
console.log(`${wall.toFixed(1)}ms/event, ${p.nodesLaidOut / 20} nodes laid out, ` +
            `${p.nodesReused / 20} reused`);
// 0.9ms/event, 54 nodes laid out, 1 reused   <- good: it only touched what changed
// 138ms/event, 3440 nodes laid out, 0 reused <- bad: it relaid out the document
```

Note `flush()` is what runs the passes, so a benchmark must call it inside the
loop; mutating the DOM ten times and flushing once measures one pass, not ten.

#### Startup and frames

Headless times an app the way a window would, so check startup and
responsiveness here rather than in a windowed run:

- **Startup.** The runner draws the page's first frame before the script or
  `-e` expression runs, and `bro.app.startup` gives `{ loadedMs,
  firstFrameMs }` (ms since the process started; `docs/app-api.js`). The log
  line `app <id>: first frame N ms after start` says the same.
- **A frame's cost.** Time `advanceTime(16)` with `perf.now()`: it is one
  frame (timers, rAF, style, layout, paint).
- **Where a frame went.** The flight recorder fills the same phases as in a
  window (`js`, `style`, `layout`, `record`, and the forced layouts a script's
  geometry reads caused). Ask for it through the agent-control `trace`
  command (`docs/agent-control.md`). The trace looks back (`trace 20` is the
  frames of the last 20 *seconds*), so bracket the work: `now` before it,
  `trace --since=` after it.

  ```js
  const ask = (...argv) => {                 // a control command answers on a later frame
    const id = controlCommand(...argv);
    let r = null;
    while (r == null) { advanceTime(16); r = controlResult(id); }
    return r.payload;
  };
  const t0 = ask('now');                     // the trace's clock (real ms), before the work
  doTheWork();
  console.log(ask('trace', `--since=${t0}`, '--worst=3'));
  ```
- **Which functions, lines and call paths.** `--profile` for a whole run
  ([Where the time goes](#where-the-time-goes---profile)), or
  `bro.profiler.hotspots(() => advanceTime(2000)).text` for a part of it
  (`docs/profiler-api.js`).

#### The windowed pipeline: `runFrames`

`advanceTime()` is not the frame a window runs. It does style, layout and the
record inline on the calling thread, and renders only when a script asks for
pixels. A window runs a different machine: the frame's layout pass gated on
the raster thread, the raster thread replaying into double-buffered layer pools, the
presenter, frames held while nothing changes (and the idle waits between
them), the event pump and the source watcher. Anything that lives only there
(a leak, a race, a stall) never shows under `advanceTime()`.

`runFrames(n, opts?)` runs `n` frames of that loop, `Engine::windowedFrame`,
the same function `bro`'s window loops on, and presents each to the headless
presenter's offscreen target instead of a swapchain:

| Call | Clock |
|------|-------|
| `runFrames(600)` | Real time: the frame clock is the wall clock, a frame with nothing new is held and the loop waits for work as a window's does (input, a wake, the next timer, at most 16 ms), and a presented frame is paced like a 60 Hz FIFO swapchain. 600 frames take about 10 s. Each frame renders its own length of sound (as a stepped one does), so an `AudioContext`'s clock and analysers go with it. |
| `runFrames(600, { refreshHz: 144, times: true })` | Real time paced like a 144 Hz display's FIFO swapchain (`refreshHz: 0`: not paced, as with vsync off: each frame presents at once and starts the next). This is how to measure what a window would show: the page's own frames (its rAF, its `bro.dynamics` step on its thread, the layout and raster threads, the present) at the display's rate, in wall time. |
| `runFrames(3000, { stepMs: 16 })` | Stepped: the clock moves 16 ms a frame and nothing waits on the wall clock, so thousands of frames run in seconds. Held frames are still held; they just do not wait. Each frame's layout and raster land before the next frame starts, so what a run records and rasters is the same on a fast machine and a slow one. |
| `runFrames(90, { realAudio: true, audioLatencyMs: 12, recordDir: '/tmp/av' })` | Real-time with the Null realtime audio thread at a chosen simulated playout latency and inline AV recording (`frames/`, ear-aligned `audio.wav`, oscilloscope `contact.png`, `timeline.json`, `summary.txt`). Optional `recordScale` (default `0.5`) and `gpuLatencyMs`. The first such call replaces the audio engine, so audio nodes made before it are lost: open it (`runFrames(1, { realAudio: true })`) before the page makes any. Later calls with the same latency keep the device and its streams; a different latency reopens it. |

It returns `{ frames, presented, held, wallMs, frameMs }`: how many frames ran,
were presented, and were held unchanged, the run's wall time, and its frames'
wall times, each from its start to the next's (its work, its present and the
wait for its vblank): `{ mean, median, p90, p99, max, missed }`, `missed` the
frames longer than a refresh and a half. `times: true` adds `times`, a
Float64Array of each frame's. The first call starts the pipeline (the
event loop over the offscreen window, the layout and raster threads, the
audio-inference worker, the source watcher) and it stays up until exit.
Between calls it is idle, so input functions, `advanceTime()`, `flush()` and
screenshots work as usual in between; the virtual clock carries on from where
the frames left it. `--real-audio` adds the audio device a window opens.

Measuring memory over it is the headless way to look for a leak in a running
app: sample `perf.stats().processBytes` between chunks of frames, after a
warm-up (the first frames allocate the layer pools and the offscreen target:
tens of MB). `__host.memory()` says where growth lives: the C/C++ heaps
(`heapCommitted`), the JS heap, or outside every heap
(drivers, GPU memory); on Linux it also populates `rssBytes`, `rssPeakBytes`,
`privateAnonymousBytes`, `fileMappedBytes`, `sharedBytes`, `swapBytes`, and
`openFds` directly from `/proc/self` (no `files` grant required), and when
`brotensor` has initialized Vulkan, `tensorGpu` reports `{ usedBytes,
blockBytes, dedicatedBytes, liveAllocations, deferredFrees, hostMapped,
submits, commands, graphLaunches, pipelines }`; `__host.memory(true)` adds a histogram of heap block
sizes, which usually names the leaked object by its size, and of committed
private regions by protection and size (`regions`: protection 1028, i.e.
write-combined, is mapped GPU memory). Multi-window headless harnesses can also
open persistent local `brolink` control sockets via `__host.connectControl(socketPath)`
(returning `{ call(...argv), close() }`, or `null` before the socket listens)
and pipeline concurrent requests across multiple windows via `__host.batchControl(clients, argvs)`. `heapBusyBytes` against `heapCommitted`
tells a heap that holds more from one that is only fragmented. `imageStore`
is the decoded-image cache (`cachedBytes`, `budgetBytes`); `gpu` is what drawing
holds (`textureBytes`, `pictureBytes`, `bufferBytes`, `texturesLive`) and the
device pool split by `poolHostVisibleBytes` (mapped: the process's own
memory) and `poolDeviceOnlyBytes`; `uploadTexturesLive` counts the textures
uploaded ahead of their draw, and `uploadCopyQueue` says whether their copies
run on a queue of their own (a transfer family apart from graphics) or on the
graphics queue, where a frame submitted after one waits for it; there a copy
over 16 MB goes in bands of rows, each its own submission, so a frame waits
for one band at most. `uploadCopyPath` names it: `'queue'` or `'bands'`.

The hang watchdog a window runs (docs/apps.md, "Crash reports") is started
in a headless run with `__host.startHangWatchdog(reportMs, exitMs)` (exitMs
0 never exits) and stopped with `__host.stopHangWatchdog()`;
`__host.hangReports()` counts the stalls it has reported, and `wallSleep(ms)`
makes one (it blocks the page thread without letting the OS in).
`__host.gpuBreadcrumbs()` is what the scene passes' GPU markers say now, the
line a hang or a lost device logs ("" on a device without
`VK_AMD_buffer_marker`).

A storage buffer bound wider than 2 GiB, or than the device's
`maxStorageBufferRange` / `maxUniformBufferRange`, logs an error naming the
binding and its size and is clamped (`render/vulkan_descriptor_check.h`):
past 2 GiB a shader's runtime array length is not to be trusted, and
bounds-checked reads of such a binding (an app hook's) read zeros.

Collections the host starts are logged with `BRO_GC_LOG=1` (why: idle,
periodic, memory pressure, the DOM sweep; and how long; between frames, a
line per frame that collected, and one per incremental marking cycle; the
policy is in `src/bronze_host/README.md`, "Collecting between frames"). `perf.stats().bronze` has the heap's counts: `gcCollections`,
`gcFullCollections`, `gcCycles` (marking cycles finished between frames),
`gcCycleFrames` (the last one's frames from start to finish), `gcCycleOpen`. Measure with an exe
whose name has no Image File Execution Options set: a `gflags +ust` stack
database adds hundreds of MB of 64 KB regions and skews every number.

```js
// Idle, then in use: is anything still climbing after warm-up?
const mb = () => (perf.stats().processBytes / 1048576).toFixed(1);
runFrames(300, { stepMs: 16 });                 // warm-up
for (let i = 0; i < 10; i++) {
  for (let k = 0; k < 300; k += 4) {
    mouseMove(40 + (k * 7) % 1200, 60 + (k * 13) % 700);
    runFrames(4, { stepMs: 16 });
  }
  const r = runFrames(300);                     // idle, in real time
  console.log(`${mb()} MB  (${r.presented} presented, ${r.held} held)`);
}
```

## Examples

### Inline expressions

```bash
bro-headless ../broworkshop/demos/dom-lab -e "advanceTime(2000)" -e "screenshot('out.png')"
```

Multiple `-e` flags are concatenated and evaluated together.

### Script file

`test.js`:
```js
advanceTime(2000);
assert(document.querySelector('#sidebar') !== null, 'sidebar should exist');
screenshot('after.png');
```

```bash
bro-headless ../broworkshop/demos/dom-lab test.js
```

Exit code is 0 on success, 1 if any assertion fails or an uncaught exception occurs, and 77 if the script called `skipTest()` and nothing failed.

## Integration tests

The `tests/` directory contains integration tests that exercise the engine via `bro-headless`, the same renderer, WebGL, and layer compositing the shipping runtime uses. Run them with:

```bash
bash tests/run_tests.sh          # run all tests
bash tests/run_tests.sh events   # filter by substring
```

Each test is a self-contained JS file that manipulates the DOM and uses `assert()` to verify behavior. The runner discovers all `tests/*/test_*.js` files, runs each against the minimal `tests/test_app/` HTML page, and reports pass/fail with a summary.

The runner exports `BRO_SCENE_BOUNCE=0`, so a test's scenes start with the bounce light off (a test of it calls `scene.setBounce({...})`): the bounce relights its voxels every frame whatever the canvas's size, most of a small scene's frame. `BRO_SCENE_BOUNCE=1` runs the suite with it on, as an app's scenes are. `BRO_TEST_JOBS=N` runs N groups at once (the scene and native groups are dealt into four chunks; the windowed self-tests, and tests with a line `// @realtime` among their first eight, which check something against the wall clock, run alone after the rest, and are skipped where macOS keeps the runner in its background class and a wait of 2 ms takes 100), and a parallel run prints a line for each test of 2 s or more as it ends; CI runs four jobs on Linux and three on macOS. CI runs the suite nightly, before the nightly release is published (`.github/workflows/nightly.yml`), and on demand: "Run workflow" on the CI workflow. A push only builds.

What a headless run never touches (the windowed frame loop, the raster thread, swapchains and the presenters of real windows, both the main one and `bro.window.open()` ones) is covered by the **windowed self-tests**: each `tests/windowed/<app>/` is an app the runner opens with the windowed `bro` under `BRO_WINDOW_SYSTEM=offscreen` (nothing is shown: a Vulkan surface via `VK_EXT_headless_surface`, or on Windows, whose drivers lack it, real windows kept hidden), with `BRO_CAPTURE_PRESENTS=1` so every presented swapchain image is also read back. The app checks pixels with `presentedFrame([windowHandle])` (an ImageData of what the main window, or that secondary window, last presented; `null` without the capture) and `assert()`, then `window.close()`; a failed assert exits 1, `skipTest()` 77, as in headless. bro logs to `bro.log` in its working directory, which the runner reads back.

### Writing tests

Tests run against `tests/test_app/` which provides a minimal HTML page with a `<div id="root">` and a reset stylesheet (`* { margin: 0; box-sizing: border-box }`). Tests create DOM elements dynamically, use `flush()` to trigger layout, and `assert()` to verify:

`flush()` is about the *frame*: painting, observers, events, sub-documents. Measurement does not need it: reading `getBoundingClientRect()`, `offsetWidth`, `getComputedStyle()` and the rest lays the document out first, so an element built and measured in the same turn measures correctly. Anything that waits on a frame (a screenshot, a hit test, a ResizeObserver callback) still needs the flush.

```js
// tests/dom/test_example.js
const root = document.getElementById('root');
root.innerHTML = '<div id="box" style="width:100px;height:50px;">hello</div>';
flush();

const box = document.getElementById('box');
assert(box !== null, 'element exists');
assert(box.textContent === 'hello', 'text content matches');

const rect = box.getBoundingClientRect();
assert(Math.abs(rect.width - 100) < 1, 'width is ~100');

// Cleanup so state doesn't leak to other tests
root.innerHTML = '';
```

For input testing, use coordinate-based functions (`click`, `mouseDown`, etc.) which go through the full hit-testing pipeline:

```js
root.innerHTML = '<div id="btn" style="width:100px;height:50px;">Click me</div>';
flush();

let clicked = false;
document.getElementById('btn').addEventListener('click', () => { clicked = true; });
click(50, 25);
assert(clicked, 'click handler fired');
```

For timer testing, use `advanceTime()` to deterministically advance the virtual clock:

```js
let fired = false;
setTimeout(() => { fired = true; }, 100);
advanceTime(150);
assert(fired, 'timer fired after advancing past deadline');
```

## Rendering

### WebGL2 support matrix

The `webgl2` context maps WebGL 2 onto Vulkan (`WebGLVkContext`,
src/webgl/vulkan/). Behavioral tests live in `tests/webgl/`; each claim
below is exercised there with pixel readback. This is the state of the
backend, not of the WebGL 2 spec: what is missing is listed as missing.

**Command stream.** Every GPU operation (draws, clears, uploads, copies,
blits, layout changes) is recorded in API order into one command stream per
context and submitted at frame end, or earlier once the stream has used its
upload / descriptor budget (32 MB, 4096 sets), so a long burst of uploads in
one turn neither runs out of memory nor stalls. Drawing from top-level
script, timers or across frames reaches the composited frame; the app's
framebuffer binding persists across frames. Only readbacks (`readPixels`,
`getBufferSubData`, a screenshot) and client waits block, on the context's
own work. Several WebGL canvases composite independently.

**Threading.** Calls are encoded into a per-context ring (data copied) and
replayed in order by the engine's WebGL thread (`bro-webgl`); answers from
backend state are round trips (docs/webgl2-api.js lists them). A headless
step's frame end waits for every context's replay and submission (not the
GPU), so after `advanceTime` or `flush()` a screenshot sees what the page
encoded. The live loop (`runFrames`, like a window) waits only for the frame
end before, so the script's next frame overlaps the replay of this one, and
`presentedImage()` may show the frame before the one just drawn; a capture
(`screenshot`, `getPixel`, `frameImage`) composites the frame just drawn.

**Shaders.** GLSL ES 3.00 and 1.00 are compiled to SPIR-V by bro's own
compiler (`src/webgl/essl`), whose linking makes the program's interface:
attributes (placed by `layout(location)`, then
`bindAttribLocation`, then automatically; aliasing fails the link),
uniforms of every type including structs, arrays of structs, square,
non-square and transposed matrices, sampler arrays, `std140` uniform blocks
(including block arrays) and fragment outputs. ES 1.00 `attribute` /
`varying` / `gl_FragColor` / `gl_FragData` / `texture2D` work. As in a
browser, `dFdx`, `texture2DLodEXT`, `gl_FragDepthEXT` and more than one
`gl_FragData` are there once a WebGL 1 context has the extension
(`getExtension('OES_standard_derivatives')`, `EXT_shader_texture_lod`,
`EXT_frag_depth`, `WEBGL_draw_buffers`) and the shader asks for it
(`#extension GL_OES_standard_derivatives : enable`; a GLSL ES 3.00 shader has
all four without), and a loop in ES 1.00 is a `for`. A link fails when a
varying the fragment shader reads is not declared in the vertex shader, or is
`invariant` in only one of two ES 1.00 shaders. `gl_FragCoord` and
`gl_PointCoord` follow GL's window convention. A link fails when the program
needs more uniform vectors, samplers or uniform blocks than `getParameter`
reports; a sampler is visible only to the stages that read it, so the vertex
and fragment stages each have their own sampler budget (16 + 16 = 32
combined even on MoltenVK, whose per-stage limit is 16). Every precision is highp, and `getShaderPrecisionFormat` says so.
What GLSL ES leaves undefined is defined: a variable without a value is zero,
and an index outside an array, a vector or a matrix is the last one's. An
array of structures that hold samplers takes constant indices only.

**Limits.** `getParameter` answers implementation limits from the Vulkan
device: texture, cube, 3D, array-layer, renderbuffer and viewport sizes,
`MAX_SAMPLES`, draw buffers / color attachments, vertex attributes, uniform
vectors and components, varyings, texture units, uniform-buffer bindings,
blocks, block size and offset alignment, `MAX_ELEMENT_INDEX`, texel offsets,
LOD bias, subpixel bits, the point-size range (1 without the device's
`largePoints`), the line-width range (1 without the device's `wideLines`, so
on MoltenVK) and the transform feedback limits. `RED_BITS` ...
`STENCIL_BITS`, `SAMPLES` / `SAMPLE_BUFFERS`, `DRAW_BUFFERi`, `READ_BUFFER`
and `IMPLEMENTATION_COLOR_READ_FORMAT/TYPE` describe the bound framebuffers.
`EXT_float_blend`, `OES_texture_float_linear` and
`EXT_disjoint_timer_query_webgl2` are offered only when the device supports
them.

**Framebuffers.** Color (up to `MAX_COLOR_ATTACHMENTS`), depth, stencil
and `DEPTH_STENCIL` attachments, from texture levels, cube faces,
array / 3D layers (`framebufferTextureLayer`) and renderbuffers; separate
`DRAW_FRAMEBUFFER` / `READ_FRAMEBUFFER` bindings; completeness with
`INCOMPLETE_MISSING_ATTACHMENT`, `INCOMPLETE_ATTACHMENT`,
`INCOMPLETE_MULTISAMPLE` and `UNSUPPORTED` (depth and stencil attached from
different images), and `INVALID_FRAMEBUFFER_OPERATION` for draws, clears,
reads and blits on an incomplete one; `drawBuffers` / `readBuffer` with the
ES 3.0 rules (`BACK` / `NONE` on the canvas, `COLOR_ATTACHMENTi` / `NONE` on
an FBO); `getFramebufferAttachmentParameter` and `getRenderbufferParameter`.
Sampling a texture attached to the draw framebuffer is `INVALID_OPERATION`.
The canvas has a depth/stencil buffer: `D24_UNORM_S8_UINT` where the device has it, else `D32_SFLOAT_S8_UINT` (AMD; `DEPTH_BITS` then reports 32). Renderbuffers take the
color-renderable and depth/stencil formats, multisampled at the counts the
device has (`getInternalformatParameter(RENDERBUFFER, fmt, SAMPLES)`;
integer formats are never multisampled), and start cleared (color 0,
depth 1, stencil 0).

**Clears, blits, reads.** `clear` and `clearBuffer{fv,iv,uiv,fi}`, typed per
buffer (`clear` of an integer buffer is `INVALID_OPERATION`), cut to the
scissor box. `blitFramebuffer` copies color, depth and stencil between the
canvas and FBOs in either direction, scaled (`NEAREST` / `LINEAR`), mirrored,
clipped to both framebuffers and the scissor box, and resolves
multisampled color and depth/stencil (sample zero) into single-sample
targets, with the ES 3.0 validation. `readPixels` reads the read buffer of the
canvas or an FBO as RGBA/`UNSIGNED_BYTE` (normalized buffers), RGBA/`FLOAT`
(float buffers) or `RGBA_INTEGER`/`INT` or `UNSIGNED_INT` (integer buffers),
honours `PACK_ALIGNMENT`, leaves pixels outside the framebuffer untouched,
and can target a `PIXEL_PACK_BUFFER`. Into a pack buffer, a read of the
buffer's own bytes (RGBA8 as RGBA/`UNSIGNED_BYTE`, RGBA32F as RGBA/`FLOAT`,
...) is a GPU copy nothing waits for until the buffer is read on the CPU
(`getBufferSubData`, a mapping); one that converts formats reads back and
packs on the CPU. Into client memory, a read of the buffer's own bytes is a
plain row copy of the readback, with no per-texel conversion.

**Asynchronous readback.** The WebGL 2 pattern (`readPixels` into a pack
buffer or a GPU write by transform feedback, `fenceSync`, poll
`clientWaitSync(sync, 0, 0)` on later frames, then `getBufferSubData`) never
blocks: `fenceSync` copies what the GPU wrote into a buffer hinted
`*_READ` (or one `getBufferSubData` has read GPU writes from before) out to
host memory ahead of the fence, so once the fence has signalled the read is a
`memcpy` that does not submit or wait for anything recorded since. Without a
fence, `getBufferSubData` copies only the bytes it asks for that the GPU
wrote; when the buffer's last GPU write has already completed it copies on a
submission of its own and waits for that alone; while the write is still
unsubmitted it submits the context's open work and waits for it.

**Textures.** 2D, cube, 2D array and real 3D images in every ES 3.0
sized and unsized format (normalized, `SNORM`, integer, sRGB, packed,
16/32-bit float, depth and depth-stencil), stored in the Vulkan format each
names (`RGB` formats in their four-channel form, swizzled to alpha 1);
`texStorage*` is immutable (`TEXTURE_IMMUTABLE_FORMAT` / `_LEVELS`); depth
textures take uploads. Uploads honour every unpack parameter
(`UNPACK_ALIGNMENT`, `_ROW_LENGTH`, `_IMAGE_HEIGHT`, `_SKIP_*`,
`UNPACK_FLIP_Y_WEBGL`, `UNPACK_PREMULTIPLY_ALPHA_WEBGL`), from client memory
or a `PIXEL_UNPACK_BUFFER`; `readPixels` honours the pack ones.
`copyTexImage2D` / `copyTexSubImage*` and `generateMipmap` run on the GPU.
Compressed textures (S3TC, S3TC sRGB, RGTC, BPTC, ETC2/EAC, ETC1, ASTC LDR,
including `compressedTexImage3D` and the PBO overloads) are stored as they
come, and their extension is offered only where the device samples the
format natively. `EXT_texture_filter_anisotropic` is offered where the device
has `samplerAnisotropy`. Depth comparison (`TEXTURE_COMPARE_MODE` /
`_FUNC`, from the texture or a sampler object) is sampled through
`sampler*Shadow`, with WebGL 2's `INVALID_OPERATION` for a shadow sampler
without comparison and a plain sampler with it; on a portability device
without `mutableComparisonSamplers` (an old MoltenVK) a program with a
shadow sampler fails to link instead. `getTexParameter` answers every
parameter.

**Pipeline state.** `polygonOffset`, `blendColor` (the `CONSTANT_*`
factors), `depthRange`, `lineWidth` (where wide lines exist),
`sampleCoverage` and `SAMPLE_ALPHA_TO_COVERAGE` (on multisampled targets;
ignored on single-sampled ones, as GL does) and `RASTERIZER_DISCARD` (which
also skips clears) all apply. `clear` with a partial `colorMask` or stencil
write mask writes only the enabled channels / bits. `DITHER` is accepted
and has no effect.

**Draws.** `drawArrays`, `drawElements`, `drawRangeElements` and the
instanced forms, with WebGL's validation: mode and index type, index
alignment, the index range against each enabled array's buffer, an enabled
array without a buffer, and the WebGL 2 type match between each array or
constant value and the shader input. Primitive restart is always on for
indexed draws (at the type's largest index, in strips and lists alike);
`LINE_LOOP`, 8-bit indices, 32-bit `INT` / `UNSIGNED_INT` / fixed-point
float arrays, and instance divisors above 1 on devices without them are
rewritten for Vulkan (indices regenerated, or vertices converted into the
upload stream). Samplers of different types on one texture unit make a draw
`INVALID_OPERATION`, and `validateProgram` reports it.

**Queries and sync.** `ANY_SAMPLES_PASSED` and `_CONSERVATIVE` are GPU
occlusion queries, available once the frame that recorded them has finished
on the GPU; `TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN` counts what the
captured draws wrote. `EXT_disjoint_timer_query_webgl2` is offered where the
graphics queue has timestamps (`timestampValidBits` > 0; every desktop GPU
and MoltenVK): `TIME_ELAPSED_EXT` through `beginQuery` / `endQuery` is a pair
of Vulkan timestamps, each written once the work recorded before it has
finished, so consecutive queries split the GPU's time between them;
`queryCounterEXT(q, TIMESTAMP_EXT)` writes one; results are nanoseconds.
`QUERY_RESULT_AVAILABLE` turns true a frame or so later without anything
waiting (only `QUERY_RESULT` on an unfinished query waits, on that query's own
submission). Per the WebGL 2 spec it stays false for the rest of the task
that ended the query (`finish()` included) and holds until the event loop
turns: poll across `advanceTime` / `flush()` calls, not in a loop.
`QUERY_COUNTER_BITS_EXT` is the queue's valid timestamp bits,
`getParameter(TIMESTAMP_EXT)` is the GPU clock now (a lone timestamp
submitted and waited for), and `GPU_DISJOINT_EXT` is always false (Vulkan
reports no clock disruptions). Sync objects: `fenceSync` / `clientWaitSync` /
`getSyncParameter`, waits capped at `MAX_CLIENT_WAIT_TIMEOUT_WEBGL` = 1 s;
`waitSync` returns at once (all work is on one queue, so it is already
ordered) and `MAX_SERVER_WAIT_TIMEOUT` is 0.

**Transform feedback.** Where the device has
`vertexPipelineStoresAndAtomics` (else `createTransformFeedback` returns
null and the limits are 0): interleaved and separate capture into up to 4
buffers (`bindBufferBase` / `bindBufferRange`), of float, integer, vector,
matrix and array varyings, members of struct varyings named `s.member`,
array elements named `a[i]`, and `gl_Position` (a whole struct or a bool
varying fails the link), from `drawArrays` /
`drawArraysInstanced` in `POINTS` / `LINES` / `TRIANGLES`; pause / resume;
transform feedback objects; `getTransformFeedbackVarying`; and the ES 3.0
errors (mode mismatch, `drawElements` while capturing, overflow, a capture
buffer bound elsewhere, changing the program while active). The vertex
stage stores the varyings itself, so capture works with or without
`RASTERIZER_DISCARD`.

**Context loss.** `WEBGL_lose_context` loses and restores the context:
while lost every call is a no-op answering what the WebGL spec says a lost
context answers (null for objects and queries (`create*`, `getParameter`,
`getShaderParameter`, `getContextAttributes`, `getSupportedExtensions`,
`getExtension`, ...), false for the `is*` predicates and `isEnabled`, -1
from `getAttribLocation` / `getFragDataLocation`, `WAIT_FAILED` from
`clientWaitSync`, `FRAMEBUFFER_UNSUPPORTED` from `checkFramebufferStatus`),
`getError` reports `CONTEXT_LOST_WEBGL` once, and `webglcontextlost` fires
at the canvas a task later; a page that cancels it may `restoreContext()`,
after which `webglcontextrestored` fires and the context starts over with
default state and none of its old objects. A real Vulkan device loss is not
surfaced this way (the engine has one device for everything).

**Also implemented:** buffers with every `bufferData` / `bufferSubData` /
`getBufferSubData` signature, `copyBufferSubData`, `bindBufferBase` /
`bindBufferRange` (offset-alignment checked; a draw whose block range is
missing or too small is `INVALID_OPERATION`) and `getIndexedParameter`;
VAOs, integer attributes, constant attributes (`vertexAttrib*`,
`vertexAttribI4*`); sampler objects; uniform and block introspection
(`getActiveUniform(s)`, `getUniformIndices`,
`getActiveUniformBlockParameter` / `Name`); the getters `getUniform` (typed
as the IDL says: numbers, booleans, `Float32Array` / `Int32Array` /
`Uint32Array`, a boolean array for `bvec*`, the unit for a sampler),
`getVertexAttrib` / `getVertexAttribOffset`, `getBufferParameter`,
`getShaderSource`, `getAttachedShaders`; the `is*` predicates (a buffer,
framebuffer, renderbuffer, vertex array or transform feedback is one once
it has been bound, a shader or program until it is flagged for deletion);
`invalidateFramebuffer` / `invalidateSubFramebuffer`, validated (target,
attachment names for the bound framebuffer, size) and otherwise a hint the
attachments satisfy by keeping their contents. Resizing the canvas keeps the
viewport the page set.

**Binding layer:** every object a call answers (`createBuffer`,
`getParameter(CURRENT_PROGRAM)`, `getFramebufferAttachmentParameter(...
OBJECT_NAME)`, `getVertexAttrib(..._BUFFER_BINDING)`, `getQuery`, ...) is
the same wrapper object from creation until deletion (and after it, while
another object still names it: a buffer in a vertex array or a transform
feedback object that is not bound), so `===` compares
objects, and `getExtension` answers the same object on every call. Array
results are the typed arrays the IDL names.

**Not implemented:** an antialiased canvas (`antialias` is reported false;
render into a multisampled renderbuffer and blit instead).
[webgl2-api.js](webgl2-api.js) says how the other context attributes are
granted.

**Pictures as sources:** an image, a canvas of any kind, a video, a
`VideoFrame`, an `ImageBitmap` or an `ImageData` goes to `texImage2D` /
`texSubImage2D` and to `texImage3D` / `texSubImage3D`, whose images are under
one another in it (`UNPACK_IMAGE_HEIGHT` rows apart, else the height given).
`UNPACK_FLIP_Y_WEBGL` turns the whole picture before `UNPACK_SKIP_ROWS` and
the size take a part of it.

#### `BRO_buffer_map`: direct access to buffer storage

Not a WebGL extension. WebGL cannot expose `glMapBufferRange`, because doing so
means handing a web page a raw pointer into driver memory; bro is not a browser
and can.

**It is not faster than `bufferSubData`.** A mapping is a view of bro's CPU
copy of the buffer, and unmapping it uploads the mapped range through the
same path `bufferSubData` takes (a staging copy recorded into the context's
command stream), so both move the bytes the same number of times.

What mapping buys is **read-modify-write of a sub-range** with no JS-side
mirror of the buffer: changing a few values in a large buffer otherwise
means keeping a full shadow copy in JS, or reading back first.

```js
const M = gl.getExtension('BRO_buffer_map');   // null if unavailable
gl.bindBuffer(gl.ARRAY_BUFFER, buf);

// Nudge one vertex inside a large buffer, without a JS-side copy of it.
const ab = gl.mapBufferRange(gl.ARRAY_BUFFER, vertexIndex * 12, 12,
                             M.MAP_READ_BIT | M.MAP_WRITE_BIT);
const v = new Float32Array(ab);
v[1] += 0.5;
gl.unmapBuffer(gl.ARRAY_BUFFER);               // `ab` is detached here
```

- `mapBufferRange(target, offset, length, access)` → an `ArrayBuffer` aliasing
  the mapped range, or `null` with a GL error set. `access` takes the
  `MAP_*_BIT` values off the extension object; `READ` with `INVALIDATE_*` or
  `UNSYNCHRONIZED` is `INVALID_OPERATION`, as in ES 3.0. A buffer the GPU
  wrote (transform feedback, `readPixels` into a pack buffer) is read back
  first, so a `READ` mapping sees it.
- `unmapBuffer(target)` → `true`; a `WRITE` mapping uploads its range (one
  with `MAP_FLUSH_EXPLICIT_BIT` uploads only what was flushed).
- `flushMappedBufferRange(target, offset, length)` for `MAP_FLUSH_EXPLICIT_BIT`
  mappings; `offset` is relative to the mapped range.

**The returned `ArrayBuffer` is detached when the mapping ends**
(`unmapBuffer`, `bufferData` on the buffer, which unmaps it as in ES 3.0,
`deleteBuffer`, or context loss), so keep typed-array views inside the
map/unmap pair. Mappings are tracked per buffer object, so rebinding the
target mid-mapping is harmless.

A mapping spans a single update, not a frame. `MAP_UNSYNCHRONIZED_BIT` is
accepted and changes nothing: the upload is ordered after every draw already
recorded, so it can never race one. Drawing from a buffer while it is mapped
draws its contents as of the last upload.

### No Vulkan device

Unless `--no-gpu` is passed (drawn by the CPU, no 3D/WebGL), headless renders on Vulkan; missing Vulkan fails with `Fatal: Headless Vulkan initialization failed`.

### Virtual time

Time does not advance automatically in headless mode. `advanceTime(ms)` steps in 16 ms (~60 fps) increments (what is left at the end goes in one step up to 17 ms, so `advanceTime(1000 / 60)` is one frame), ticking `setTimeout`/`setInterval`, `requestAnimationFrame`, JS microtasks, `brokit` fetch requests, worker threads, dirty DOM layout, periodic GC (~1 s virtual), and the audio DSP pipeline. Virtual time initializes from the wall clock at engine startup.

### The same run again

The frame clock is virtual, so a run's frames and `performance.now()` are the same each time. Two things are not, and each has an option:

- **`--seed N`** makes `Math.random` give the same numbers, in the page and in each Worker. A run without it takes a new seed, logs it, and prints it when the run fails: `This run's random seed was 2718281: --seed 2718281 gives the same numbers again`. So a failure that comes once in twenty runs can be had again.
- **`--date <when>`** starts `Date` at a moment, and moves it with the frame clock: `--date 2026-12-31T23:59:50` (local time; with a `Z`, UTC). For what a page does at midnight, at a change of year, or as a clock goes forward.

`BRO_SEED` and `BRO_DATE` do the same from the environment. `--against` gives both builds one seed and one date. `crypto.getRandomValues` and `randomUUID` stay random, and work that ends in real time (a worker's answer, a file read, the GPU) may still come a frame sooner or later.

A script or page may also override `Math.random` and `Date.now` per realm (`Math.random = seededGenerator; Date.now = () => t;`); all other JS builtins remain frozen by Bronze lockdown.

### Waiting in scripts: await, or pump

A script file with top-level `await` runs as an ES module with the same globals (`require` included). Script files and `-e` expressions run in their own top-level lexical scope (surviving `location.reload()`; assign `window.x` to expose values immediately to the page). Use `require('fs')`, never `import ... from 'node:fs'` (see `docs/brokit-api.js`).

While a top-level `await` is pending, the runner pumps timers, rAF, host tasks, worker messages, and microtasks at 60 Hz virtual time (paced no faster than wall clock so worker/network threads complete). Unsettled top-level awaits time out after 30 s (`BRO_SCRIPT_SETTLE_MS`; set `0` for no timeout, e.g. long-running headless services). A script's `import "/app/main.js"` shares the page's module instance and waits for any pending page top-level `await` first.

To wait synchronously for work to finish, use `waitUntil(pred [, timeoutMs | options])`. It runs frames until `pred()` returns a truthy value, and then returns that value. If `timeoutMs` of wall time passes first (30000 by default), it returns `false`.

Each frame calls `step()` when you pass one. Otherwise it calls `advanceTime(stepMs)`, with `stepMs` defaulting to 16. After the frame it sleeps `wallMs` of real time, 4 by default, which gives worker and IO threads time to run. If `pred` or `step` throws, the exception propagates to the caller.

Tests should wait on a condition this way, not for a fixed number of frames or milliseconds. A loaded CI runner needs more frames than a fast machine, so a fixed count that passes on one fails on the other.

```js
assert(waitUntil(() => img.complete), 'the image loads');
// Frames of the caller's own, not the clock:
assert(waitUntil(() => emitter.occlusion() > 0.75,
                 { step: () => { emitter.excite('impact', 0.4); runFrames(1); } }), 'the wall occludes');
```

For a 3D scene, the condition already exists. `perf.settle()` runs frames until the scene's pipelines are built, its shadow pages and atmosphere are made, and its exposure has reached its meter (see "Settling a scene"). Use it in place of a fixed run of `captureFrame()` calls before a still.

A long-lived headless server (`bro.net.host`) should loop `for (;;) { advanceTime(16); wallSleep(16); }` and exit via `process.exit()`.

### location.reload() and the app realm

`location.reload()` is deferred (coalescing within a frame, tearing down timers/listeners, and re-running in a fresh realm):

- **In an `<iframe>`**: queues an iframe rebuild drained at the engine safe point (`flush()`), observable within the same script.
- **In the top-level document**: tears down and rebuilds the app realm between evaluation units (after boot, after the `-e` expressions, which run as one unit joined in order, or after a script file finishes). Test top-level reloads with a second script argument or a child `bro-headless` process (`tests/engine/test_location_reload_toplevel.js`).

Under `runFrames` the source watcher runs as a window's does ([hot-reload.md](hot-reload.md)). A reload it asks for lands inside the frames of `-e` expressions, but while a script file runs it waits for the script to return, since it would unload the app modules the script imported while the script still runs them (`tests/app/test_reload_under_script.js`).

## Notes

- `[INFO]` and `[console.log]` go to stderr; `-e` results go to stdout (`2>/dev/null` separates them). Screenshots are PNG.
- `bro.app.schedule` records launches without touching the OS scheduler unless `BRO_SCHEDULE_OS=1`; `--scheduled <name>` marks a scheduled launch (`docs/apps.md`).
- Default viewport is 1920x1080 (`--width`/`--height` override `bro.json`); derive test expectations from `window.innerWidth`/`innerHeight`.
- Audio DSP runs in headless mode without opening a device (pass `--audio` for hardware device + mic); `advanceTime()` pumps audio with fractional-frame carry, and `startRecording()`/`exportRecordingToWav()`/`getBusPeakL/R()`/`getBusRmsL/R()`/`getSpectrum()` inspect or export audio.
