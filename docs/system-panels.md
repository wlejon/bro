# System panels

bro ships a handful of engine-level UI overlays, the menu bar, the perf HUD, the preferences modal and its settings tabs, the startup splash screen, and the DOM inspector. These are **system panels**: HTML files rendered through the same layout, CSS and drawing pipeline as an app's own document, each with its own `dom::Document`.

> **Not to be confused with:** `system/inspector.html` (this doc) is a visual DOM-tree overlay panel toggled from the View menu. `docs/inspect.md`'s `inspect()`/`inspectTree()`/`computedStyle()` globals are a completely different, headless-only scripting API for querying layout from a `bro-headless` script. Same-ish name, unrelated code paths.

## How panels are discovered

The panels are `SystemPanels` (`src/engine/system_panels.h`), reached through `Engine::systemPanels()`. At startup, `SystemPanels::init()` scans two directories, in order:

1. `<appDir>/system/`: the app's own override directory, if it has one.
2. The shared `system/`: the project's `/system` mount, else `./system`, else the one shipped beside the executable (this repo's `system/` directory).

The scan only lists the panels. A panel is built (parsed, laid out, its scripts run) the first time it is shown, at the top of the next frame (`SystemPanels::loadVisible`), or when a headless script inspects it (`inspectOverlay`). Most windows never open the inspector or the preferences, and building every panel at startup cost each app ~250 ms before its first frame.

Both scans match panels by relative path (`menu.html`, `settings/video.html`, etc.). If the app directory provides a file at the same relative path as an engine one, the app's version wins (the shared scan skips a name already found), same mechanism apps use to add new settings tabs (drop a file at `<appDir>/system/settings/gameplay.html`) or replace a built-in panel outright (drop a file at `<appDir>/system/menu.html`).

**Exception:** a subdirectory containing its own `bro.json` (e.g. `system/projects/`, the built-in project manager. See [projects.md](projects.md)) is treated as a self-contained app, not a panel, and is skipped entirely by this scan.

## Built-in panels

| Panel | File | Visibility flag | Shown via |
|---|---|---|---|
| Menu bar | `system/menu.html` | `MenuBar::visible` | `bro.menu.show()` (app-facing, opt-in; hidden by default) |
| Perf HUD | `system/perf.html` | overlay toggle | `system_toggle_perf` action (default `F8`; the page's `keydown` comes first and may cancel it): frame/phase timings plus a "Secondary windows" section (one row per live `bro.window.open` window, hidden when there are none) |
| Preferences modal | `system/nav.html` + `system/settings/{graphics,audio,input}.html` | `SystemPanels::settingsVisible()` | Ctrl+, (Cmd+, on macOS), the `system_toggle_settings` action, or the `__system.preferences` menu item |
| Splash screen | `system/splash.html` | `Engine::splash().splashVisible()` | shown automatically at startup if `splash().splashEnabled()`; dismisses itself (see "Background work" below) |
| Captions | `system/captions.html` | `Engine::captionsShown()` | while `captions.show` or `captions.indicators` is on: the app's captions and the sound indicators, polled from `__bro.captions.state()` every 50 ms. It never takes the pointer: hit testing skips it |
| Work status | `system/status.html` | `Engine::splash().statusVisible()` | shown by the engine after the splash while the scene's pipelines build; fades out when they are done |
| DOM inspector | `system/inspector.html` | `Engine::inspector().visible()` | the `__system.inspector` menu item |

### Background work: the splash's line and the status panel

A cold start compiles the page's script, its shaders and kernels, builds the
scene's pipelines (docs/code-cache.md "Pipelines built off the frame thread")
and the kernels' CPU builds, and builds the scripts' native code for the next
launch. That work is shown, for every app, with no code of its own
(`SplashStatus`, `src/engine/splash_status.h`):

- **The splash** is drawn from the first moment the GPU is up, and keeps
  drawing through every busy stretch (a compile, a long run of the page's
  script, a frame building its pipelines; docs/compile-progress.md "The
  splash during a busy stretch"), at the window's current size. The engine
  writes what it says into the panel's elements, which `system/splash.html`
  lays out (it has no script of its own):

  | Element | What the engine writes |
  |---|---|
  | `#bro-app` | the app's title |
  | `#bro-phase` | what the boot is doing: `starting`, `compiling main.js 42%`, `running main.js`, `running scripts`, `building graphics`, `setting up`, `ready` |
  | `#bro-busy` | how long the current stretch has run, once it passes 0.4 s: `script running 3.2 s`, or `frame busy 1.1 s` when the frame is in the engine's own work |
  | `#bro-work` | what `bro.building()` lists, one line each (`compiling shaders 2`, `building pipelines 3`, ...; docs/compile-progress.md "What is building"), except `building native code`, which is for the next launch |
  | `#bro-elapsed` | the time since launch |
  | `bro-progress` attribute and `--bro-progress` on `<html>` | how far it is, 0 to 1: the compile's estimate while the page's script compiles, then what the app says with `bro.loading(done)` |
  | `bro-loading` attribute on `<html>` | it is the app's `bro.loading()`, not a compile |
  | `bro-dismiss` attribute on `<html>` | set when the splash starts to go; the page fades out on it |
- **Its animations** run on real time in a window, so they go on through the
  whole of a boot, before the page's first frame too. An app's own
  `system/splash.html` is its loading scene: markup and CSS alone, moving from
  the first moment while the app's script builds.
- **What it says** comes after 0.6 s (a delay in the stock page's CSS): an app
  that is there by then shows over the plain ground, with no splash flashing by.
- **Dismissal** waits for all of: the page's compile done, the run loop
  running, and then frames coming steadily (each within 150 ms of the last,
  for 0.2 s) with nothing in `#bro-work`. An app that shows its own making as it goes
  sets `"splash": false` in `bro.json`. An app whose first frames
  each run seconds of script keeps the splash over them, drawn and moving,
  where the app's own loading screen would stand still. It waits at most
  20 s, counted from the first frame boundary after the first two hold (a
  frame that runs for seconds starts the count late), then goes regardless.
  Going, it sets `bro-dismiss` (the stock page fades out on it), calls
  `window.__onDismiss` on the panel, and hides the panel 0.25 s later. An
  app's own `system/splash.html` with a fade of its own may hide it sooner by
  calling `__bro.splash.dismiss()`.
- **After the splash**, while anything is still building for
  more than a moment (250 ms), the status panel shows the same line in a small
  box in the bottom-right corner (`pointer-events: none`), here too without
  `building native code`. The engine sets
  `bro-busy` on its `<html>` while there is work; without it the box fades out
  (a CSS transition) and the engine hides the panel. Work still under way as
  the splash goes shows at once. It is shown in every window (`bro`,
  `bro --drm`) and, like the splash, not in headless unless `--splash` is
  passed, so headless screenshots stay clean by default.

The lines are `bronze_host::buildingWork` (`src/bronze_host/host_building.cpp`);
the pipeline count is the same number `scene.pendingWork()` reports as
`pipelines: N building` (docs/scene-api.js). An app that builds nothing
has an empty line, so its splash and its window are unchanged. An app overriding
`system/splash.html` or `system/status.html` gets the line in its own
`#bro-work` element, if it has one.

## Panel DOM and APIs

Each panel gets its own `dom::Document`, with DOM and Canvas 2D layout. Notably:

- **`bro.settings.*`** is available, so panels can read/write settings directly. See [settings.md](settings.md).
- **`bro.menu.*`** (the app-facing menu tree *mutation* API, `set`, `addItem`, `updateItem`, `on`, etc., documented in [menu-api.js](menu-api.js)) is **not** available here. It is installed only on the application's main document context. Panels read/dispatch the menu through `__bro.menu` instead (below), a much narrower, render-only surface.
- **ES modules are not supported.** Each panel is an isolated execution context, so `<script type="module">` is skipped with a `LOG_WARN` rather than misevaluated. Use classic scripts (inline or `<script src="...">`) and share code via plain functions attached to `window`.

### Lifecycle hooks

A panel's script can define any of these on `window`; the engine calls them when relevant:

| Hook | Called when |
|---|---|
| `window.__onResize` | The viewport or window size changes |
| `window.__onMenuChanged` | The menu tree is mutated (via `bro.menu.*` from app JS) |
| `window.__onInspectorChanged` | Inspector state changes (selection, dock, size, picker mode) |
| `window.__onDismiss` | Sent to the splash panel when the engine starts to dismiss it (with `bro-dismiss` set on its `<html>`) |
| `window.__onPanelsReady` | Fired once, when this panel has been built. Every panel is listed from startup, so the panel list it reads is complete (used by `nav.html` to build tabs; a settings tab is built when it is first shown) |

## `<script src>` and `<link rel="stylesheet">` support

Panels support both inline `<script>` bodies and `<script src="...">`, resolved relative to the panel's own directory (via the same `AppLoader::resolvePath`/`loadFile` used for app documents). This is how the settings/nav panels share layout code. See `PanelLayout` below. `<link rel="stylesheet" href="...">` resolves the same way, and its CSS joins the panel's `<style>` blocks in document order: the preferences panels share `system/lib/panel.css`.

Put shared helpers in `system/lib/` and reference them by **relative path** (`lib/panel-runtime.js` from `nav.html`; `../lib/panel-runtime.js` from `settings/*.html`) rather than through the `/system` asset mount. The mount resolves to `<appDir>/system` (or the project-root `system`), which is a *different* directory than the `system` scan root. They usually coincide but aren't guaranteed to, so a relative path sidesteps the ambiguity.

## `PanelLayout`, shared modal geometry

`system/lib/panel-runtime.js` exposes `window.PanelLayout`, used by `nav.html` and all three settings tabs so the preferences modal's card/sidebar/content geometry is defined exactly once. The card is sized from the viewport: 72% of its width (760 to 1120 px) and 82% of its height (540 to 780 px), never closer than 12 px to an edge:

```js
PanelLayout.SIDEBAR_W // 200
PanelLayout.HEADER_H  // 52

PanelLayout.cardRect(vp)     // { left, top, width, height }, the whole modal card
PanelLayout.contentRect(vp)  // { left, top, width, height }, inside the card, right of the sidebar, below the header
PanelLayout.content()        // contentRect of the viewport now, for a panel sizing its own parts

PanelLayout.positionCard(cardEl, backdropEl)  // nav.html: position the card + size the backdrop
PanelLayout.positionContent(panelEl)          // settings/*.html: position this tab's content

PanelLayout.onResize(fn)  // call fn() now, then wire it as window.__onResize
```

A new panel loads `panel-runtime.js` and calls `PanelLayout.onResize(...)` rather than re-deriving these constants; any file under `system/settings/` shows the pattern.

## `PanelUI`, shared controls

`system/lib/panel-controls.js` exposes `window.PanelUI`, the controls the settings panels build from, drawn by `system/lib/panel.css`:

- `slider`, `toggle` (a switch), `tag` (a small lit pill), `seg` (a segmented choice) and `select`, each bound to a settings key (or a `get`/`set` pair). Writes while a control drags are throttled to one per 60 ms, since every `bro.settings.set` saves the file.
- `group` is a titled block with an optional on/off switch in its head; the body dims while it is off. Its `part` option names an `audioOutput` policy part, and the group shows a note when the app has turned that part off.
- `meter`, `stereoMeter` and `meterPos` show levels with a peak hold.
- `onRefresh(fn)` / `refreshAll()` re-read every control, for example after a reset.
- `resetButton(parent, footer, opts)` resets in two steps. The first click asks in the footer ("Reset graphics to the defaults?" with Cancel and Reset). Once confirmed it resets, and for 15 s a toast offers Undo, which puts back what the user had set: by default each prefix's `bro.settings.getUser` values, or a `snapshot`/`doReset`/`restore` trio for state that is not settings keys (the Input panel's bindings use one).

## `__bro` reference

`__bro` is the engine-to-panel bridge: a host global holding plain objects, registered by `src/bronze_host/host_bro_root.cpp` and bound by `src/bronze_host/native_dunder_bro.cpp` (`embed_bind`, see `src/bronze_host/README.md`). Panel scripts run in the same realm as the app's own host globals, so they read the same `__bro` the app could. It's grouped by concern:

### `__bro.perf` / `__bro.viewport` / `__bro.bronze`

Accessors, read on demand: `perf.{fps, frameTime, js, layout, raster, gpu, draw}` are getters over the engine's own 500 ms rolling frame statistics (`Engine::perfFps()` and siblings), `perf.{present, picture}` the newest finished present's GPU ms and its picture pass's part (`VulkanPresenter::presentTiming`), `viewport.{width, height}` over the current viewport. The engine writes no panel DOM; `perf.html` polls these on its own timer and renders them.

`perf.windows` is a getter that builds an array with one entry per live secondary window (`bro.window.open`, see [window-api.js](window-api.js)), `{id, title, width, height, focused, minimized}`, empty when the app has opened none. `perf.html` renders it as its "Secondary windows" table. `perf.scene` holds the 3D cull counters, `{meshDrawn, meshCulled, instancedDrawn, ..., shadowPagesResident}`.

`__bro.bronze.{heapUsedBytes, heapCommittedBytes, heapReservedBytes, gcCollections, gcPauseNs, shapeTransitions}` is the JavaScript runtime's own telemetry (`getHostTelemetry()`), which `perf.html` shows beside the frame numbers.

### `__bro.menu`

| Function | Description |
|---|---|
| `__bro.menu.getTree()` | The current menu tree, parsed from `MenuBar::toJSON()` |
| `__bro.menu.click(id)` | Dispatch a menu action by id (routes through `Engine::triggerMenuAction`) |
| `__bro.menu.getHeight()` | The authoritative bar height in px (`MenuBar::height`): also drives `Engine::contentInsets()`, so `menu.html` sizes `#menu-bar` from this instead of a hardcoded value |

### `__bro.settingsUI`

The preferences-modal chrome, distinct from `bro.settings.*` (the settings *values* API, also available in this context since it's installed on every panel).

| Function | Description |
|---|---|
| `__bro.settingsUI.show(name)` | Switch the active settings tab |
| `__bro.settingsUI.getAllPanels()` | Every panel with a tab label, any group: `[{name, tabLabel}]` |
| `__bro.settingsUI.getActivePanel()` | The currently active panel name |
| `__bro.settingsUI.getScope()` / `setScope(s)` | Where the panels' changes go, `"all"` (every app) or `"app"` (this one over them): what `bro.settings.set(k, v, {scope: "auto"})` follows ([settings.md](settings.md)). The Preferences header's switch |
| `__bro.settingsUI.appName()` | The running app's title, for the panels' "this app" |
| `__bro.settingsUI.appSettings()` | `{generation, items: [{key, spec}]}`: the settings the app declared (`bro.settings.declare`), in order |
| `__bro.settingsUI.search(text)` | `[{panel, label, text}]`: every settings panel's labels, group titles, tabs and choices holding `text` (any case, two characters or more), at most 40. Panels not yet shown are built first |
| `__bro.settingsUI.reveal(panel, text)` / `takeReveal(panel)` | What a panel shown from a search brings into view: set by the search, taken once by that panel (`PanelUI.reveal` in `panel-controls.js` polls it for its own name, `settings/<its title>`) |
| `__bro.settingsUI.followsViewerSpeed()` | Whether the app's clock follows the viewer's speed (`bro.time.followsViewer`) |
| `__bro.settingsUI.appSettingsGeneration()` | A number that changes whenever the app declares a setting or reloads |
| `__bro.settingsUI.stickyModifiers()` | `{latched, locked}`: the modifiers sticky keys holds for the next key or click, as bits (1 Shift, 64 Ctrl, 256 Alt, 1024 the system key) |
| `__bro.settingsUI.toggle()` | Open/close the preferences modal |
| `__bro.settingsUI.isVisible()` | Whether the modal is open |
| `__bro.settingsUI.getSettingsPanels()` | Panels in the `"settings"` group only: `[{name, label}]`; what `nav.html` builds tabs from. `settings/app` comes first, labelled with the app's title, and only once the app declares a setting |
| `__bro.settingsUI.getViewport()` | `{width, height, contentTop}`: current viewport metrics, consumed by `PanelLayout` |

### `__bro.splash`

| Function | Description |
|---|---|
| `__bro.power.state()` | `{state, percent, secondsLeft, saver, saverFps, quality}`: the battery as the engine last read it (`state` is `battery`, `charging`, `charged`, `mains` or `unknown`; -1 for an unknown charge or time), whether the battery saver is on and its frame rate, and what the scene renders with now (`quality: {ssao, reflections, resolution}`, -1 the app's own) |
| `__bro.privacy.state()` | `{app, id, identity, install, devMode, capabilities, picked}`: this app's permissions for the Privacy panel. `capabilities` is each ask capability it declares, `{name, summary, decision ('allow', 'deny' or 'ask'), lastUsed}` (ms since the epoch, 0 never), and `picked` the files and folders picked for it (docs/apps.md, Permissions) |
| `__bro.privacy.set(capability, decision)` / `forget(path)` / `reset()` | Answer one capability for this app, take back a picked path, or forget every answer, in the grant store (the running app sees it at once). Taken only while the engine dispatches the viewer's own click or key to a system panel (`Engine::panelGesture`); called any other way (an app's own script reaches `__bro` too) it throws |
| `__bro.captions.state()` | `{generation, lines, indicators}`: the captions showing now (`{id, text, speaker, sound, placed, yaw, pitch, distance}`, past ones dropped; a placed one's direction from the audio listener in degrees, yaw positive to the right) and the sound indicators (`{yaw, pitch, distance, level, label}`: placed sound captions and the loudest world audio emitters, merged within 20 degrees) |
| `__bro.splash.dismiss()` | Hides the splash panel now. The stock `splash.html` never calls it (the engine hides it 0.25 s after `bro-dismiss`); an app's own splash page may, when its fade ends sooner |

### `__bro.inspector`

| Function | Description |
|---|---|
| `__bro.inspector.getLayout()` | `{visible, dock, width, height, pickerMode, viewportWidth, viewportHeight, menuTop}` |
| `__bro.inspector.getAppTree(maxDepth?)` | Full app-document tree from `documentElement`, or `maxDepth` levels deep; resets the per-fetch node-id map |
| `__bro.inspector.getAppChildren(nodeId)` | One level of children for a given node id |
| `__bro.inspector.select(nodeId)` | Select a node by id |
| `__bro.inspector.setDock("right"\|"bottom")` | Dock the panel |
| `__bro.inspector.setSize(px)` | Resize the panel along its docked axis |
| `__bro.inspector.setPickerMode(bool)` | Toggle click-to-pick-a-node mode |
| `__bro.inspector.getSelected()` | `{id, tag}` for the current selection, or `null` |
| `__bro.inspector.toggle()` | Same effect as the View → Inspector menu item |

## Testing panels

Automated headless tests cover the menu bar and panel animations (`tests/engine/test_menu.js`, `tests/engine/test_panel_animations.js`, `tests/headless/test_menu_inset.js`, `tests/headless/test_menu_layer_offset.js`, `tests/headless/test_menu_scroll_offset.js`, `tests/layout/test_menu_startup_layout.js`). Two things to know when scripting checks:

- **`bro-headless` honors `MenuBar::visible` identically to windowed mode.** The menu bar starts hidden (`visible = false`, 0 px top inset); calling `bro.menu.show()` reserves the 28 px `contentTop()` inset and renders it into headless screenshots and `getFramePixel()`.
- **Panel DOMs need the overlay globals, not the app ones.** `document.querySelector`/`inspect()`/`inspectTree()` only see the app's own document, each panel is a separate `Document`. Query a panel with `inspectOverlay(panelName, selector [, verbose])` and `inspectOverlayTree(panelName, selector [, depth])`, which resolve the selector against that panel's `Document` (`Engine::overlayQuerySelector`); `overlayPanels()` lists the names they accept (`"perf"`, `"menu"`, `"nav"`, `"settings/video"`, ...). See [inspect.md](inspect.md). Drive panels with screen-coordinate `click(x, y)` (routed through the same input path as a real click) and assert with the overlay inspectors or `screenshot()`.
