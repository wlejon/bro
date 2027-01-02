# Settings System

Persistent, layered settings system for graphics, audio, input, and appearance configuration. The engine provides sensible defaults; apps can override them; users can override those. User settings persist across sessions.

The user has two layers. A **profile every app shares** ("all apps"), and, for an app with an id, **that app's own** over it. Lowest first:

engine defaults < the app's (`bro.json`, `setDefault`) < the user's for all apps < the user's for this app

An app with no id has no layer of its own: its user layer is the shared profile.

Some keys are each app's own whatever the scope. These are the window's size, fullscreen and kept place (`graphics.width`, `.height`, `.fullscreen`, `window.placement`), the action bindings, and an app's own keys (any key the engine doesn't define, such as `game.difficulty`).

## JS API: `bro.settings`

### Reading settings

| Function | Description |
|----------|-------------|
| `bro.settings.get(key)` | Get a single setting value, typed: a boolean, number, string, list or object. A string that reads as one of the others comes back as that: `"1.5"` as a number, JSON text (`"[1,2]"`, `"{}"`) as the list or object, so store the object itself. `undefined` when unset or an empty string |
| `bro.settings.getAll()` | Get all settings as `{graphics: {...}, audio: {...}, input: {...}, appearance: {...}}` |
| `bro.settings.getAll(category)` | Get all settings in a category (`"graphics"`, `"audio"`, `"input"`, or `"appearance"`) |
| `bro.settings.getDefaults()` | `{graphics: {...}}`: the graphics settings without the user's overrides (the engine and `bro.json` layers) |
| `bro.settings.getDefaults("graphics")` | The same, for graphics alone (other categories give `{}`) |
| `bro.settings.getUser(prefix, {scope})` | `{key: value}` of what the user set themselves under `prefix` (a category, a part of one such as `"audio.eq"`, or one key; all when omitted) in one layer: `scope` `"app"` (the default, this app's own) or `"all"` (the shared profile). What a reset of it would forget, so a panel can put it back |
| `bro.settings.scopeOf(key)` | Where the value comes from: `"app"` (this app's own), `"all"` (the shared profile) or `"default"` (`bro.json` or the engine) |
| `bro.settings.perApp` | `true` when this app has a layer of its own over the profile (an app with an id, and every `bro-headless` run) |

```js
bro.settings.get("graphics.vsync")         // true
bro.settings.get("audio.masterVolume")      // 1.0
bro.settings.get("graphics.width")          // 1920

let all = bro.settings.getAll("audio");
// { masterVolume: 1, muted: false, outputLatencyOffsetMs: 0,
//   "music.volume": 1, "eq.bands": [], "limiter.mode": "instant", ... }
```

### Writing settings

| Function | Description |
|----------|-------------|
| `bro.settings.set(key, value, {scope})` | Set a user override (persisted, takes effect immediately). `scope`: `"app"` (the default: this app's own layer), `"all"` (the profile every app shares), or `"auto"` (this app's own where it already sets the key, else the scope the Preferences header shows; what the panels write). Another scope is a `TypeError`; a key that is each app's own goes to this app's layer whatever the scope |
| `bro.settings.setDefault(key, value)` | Set an app-level default (not persisted, overridden by user settings). The video output's keys (`graphics.quality.*`, `.picture.*`, `.comfort.*`, `.colorVision.*`) take effect at once, so an app can lower its own quality while it runs and leave what the user chose alone |
| `bro.settings.declare(key, spec)` | Describe one of the app's own settings for Preferences: the app's panel shows it ([The app's own settings](#the-apps-own-settings)). `spec.default`, when given, is set as `setDefault` would. An unknown `spec.type`, or a `choice` without `options`, is a `TypeError` |

```js
// User overrides, persisted (see Persistence), applied at runtime
bro.settings.set("graphics.fullscreen", true);
bro.settings.set("audio.masterVolume", 0.7);
bro.settings.set("graphics.vsync", false);

// App defaults, not persisted, lower priority than user overrides
bro.settings.setDefault("graphics.width", 1280);
bro.settings.setDefault("graphics.height", 720);
```

### Resetting

| Function | Description |
|----------|-------------|
| `bro.settings.reset(prefix, {scope})` | Clear the user's overrides under `prefix`: a category, a part of one (`"audio.eq"`), or one key (`"audio.eq.on"`). `scope`: `"app"` (the default: this app's own, so the profile's value shows again), `"all"` (the profile's), or `"both"` (back to the app and engine defaults) |
| `bro.settings.reset()` | Clear all user overrides (in the same scopes: `reset(undefined, {scope: "both"})`) |

```js
bro.settings.reset("audio");    // audio reverts to defaults
bro.settings.reset();           // everything reverts to defaults

// Undo a reset: put back what the user had set.
const saved = bro.settings.getUser("audio.eq");
bro.settings.reset("audio.eq");
for (const [k, v] of Object.entries(saved)) bro.settings.set(k, v);

// The profile beneath this app's own.
bro.settings.set("graphics.colorVision.mode", "deutan", { scope: "all" });  // every app
bro.settings.set("graphics.picture.contrast", 1.2);                          // this app alone
bro.settings.scopeOf("graphics.picture.contrast");                           // "app"
bro.settings.reset("graphics.picture.contrast");                             // every app's value again
```

### Observing changes

| Function | Description |
|----------|-------------|
| `bro.settings.onChange(listener)` | Register one listener called with `(category, key)` after the engine has applied a user-layer change: a `set` (from code or from the settings panels), a `reset(category)` (key `"*"`), or a `reset()` (`"*"`, `"*"`). App defaults and action rebinds do not fire it. Delivered from the frame seam (the next frame), never from inside the call that made the change. A non-function is a `TypeError`; a later call replaces the listener. |

```js
bro.settings.onChange((category, key) => {
    if (category === "audio") applyVolume(bro.settings.get(`audio.${key}`));
});
```

### Display modes

| Function | Description |
|----------|-------------|
| `bro.settings.getDisplayModes()` | Enumerate available fullscreen resolutions and refresh rates |

```js
let modes = bro.settings.getDisplayModes();
// [{ width: 2560, height: 1440, refreshRate: 144 },
//  { width: 1920, height: 1080, refreshRate: 60 }, ...]
```

## Settings keys

### Graphics (`graphics.*`)

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `graphics.width` | int | 1920 | Window width in pixels |
| `graphics.height` | int | 1080 | Window height in pixels |
| `graphics.fullscreen` | bool | false | Fullscreen mode |
| `graphics.vsync` | bool | true | Vertical sync (FIFO_RELAXED where the surface has it, else FIFO; off is MAILBOX or IMMEDIATE) |
| `graphics.resizable` | bool | true | Whether the window can be resized |
| `graphics.maxFps` | number | 0 | Present-rate cap independent of vsync (0 = uncapped). Also settable via the `maxFps` manifest key |
| `graphics.backgroundFps` | number | 30 | The rate a window without input focus is held to (0 = the same as focused) |

#### Video output

The viewer's shaping of everything an app shows, over every app
(`src/engine/video_output.cpp` holds the keys and their defaults). Four
**parts**:

- **picture**: a pass in the presenter, as the frame goes to the screen. It changes every pixel: page, canvas, WebGL and 3D. A neutral picture skips the pass entirely and costs nothing; an active one adds a copy and a full-screen draw, about 0.01 ms a frame at 1080p and 0.04 ms at 4K on a desktop GPU (`perf.presentMs()`, the Performance tab's Picture pass meter).
- **colorVision**: correction or simulation for a colour-vision weakness, a matrix in the same pass.
- **quality**: overrides for the 3D renderer's choices. `"app"` leaves the app's own `bro.scene` setting.
- **comfort**: field of view, lens effects, and less motion.

An app turns parts off with `bro.json`'s `videoOutput` (below) or
`bro.video.output.allow` ([video-output-api.js](video-output-api.js)).

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `graphics.picture.bypass` | bool | false | Sets the picture aside (colour vision stays), to compare |
| `graphics.picture.brightness` | float | 0 | Added to the signal (-0.5 - 0.5) |
| `graphics.picture.contrast` | float | 1 | About mid grey (0.25 - 3) |
| `graphics.picture.gamma` | float | 1 | 0.4 - 2.5; above 1 lifts the mid-tones |
| `graphics.picture.saturation` | float | 1 | 0 (grey) - 3 |
| `graphics.picture.temperature` | float | 0 | -1 (cool) - +1 (warm); the white balance keeps luminance |
| `graphics.picture.tint` | float | 0 | -1 (green) - +1 (magenta) |
| `graphics.picture.sharpen` | float | 0 | Edge sharpening (0 - 1) |
| `graphics.picture.invert` | bool | false | Inverts colours |
| `graphics.colorVision.mode` | text | `"none"` | `none`, `protan` (red-weak), `deutan` (green-weak), `tritan` (blue-weak) or `mono` (greyscale) |
| `graphics.colorVision.filter` | text | `"correct"` | `correct` moves the differences that cone misses into ones it sees. `simulate` shows the window as that eye sees it (Machado 2009), for checking an app |
| `graphics.colorVision.strength` | float | 1 | 0 - 1 |
| `graphics.quality.antialiasing` | text | `"app"` | `app`, `off`, `fxaa`, `taa` (temporal), `msaa2`, `msaa4` or `msaa8` |
| `graphics.quality.upscale` | float | 0 | With temporal AA, the fraction of the size drawn before it fills in the rest (0.5 - 1; 0 = the app's) |
| `graphics.quality.sharpness` | float | -1 | Temporal AA's sharpening (0 - 1; -1 = the app's) |
| `graphics.quality.resolution` | float | 1 | Render resolution as a multiple of the window (0.25 - 2) |
| `graphics.quality.shadows` | text | `"app"` | `low` (1 tap, no contact shadows, a texel two pixels wide, redrawn a third as often), `medium` (3, half as often), `high` (5), `ultra` (5 and contact shadows) |
| `graphics.quality.ambientOcclusion`, `.reflections`, `.bounce`, `.dither` | text | `"app"` | `app`, `off` or `on` each (SSAO, screen-space reflections, bounce light, dither) |
| `graphics.quality.rayTracing` | bool | true | Ray tracing where the GPU has it |
| `graphics.quality.bloom` | float | 1 | Scales the app's bloom (0 - 3; 0 turns it off) |
| `graphics.quality.frameBudget` | number | 0 | The ms a frame aims for, which sets how much world streaming a frame does (0 = the app's) |
| `graphics.comfort.fov` | float | 1 | Widens or narrows every perspective camera's field of view (0.5 - 2, on the tangent). `scene.camera`'s fov reads back the app's value |
| `graphics.comfort.lensEffects` | bool | true | Depth of field and tilt-shift |
| `graphics.comfort.reduceMotion` | bool | false | Lens effects off, and `@media (prefers-reduced-motion: reduce)` matches in every document |
| `graphics.comfort.flashes` | text | `"mild"` (`"off"` in `bro-headless`) | Flash reduction, in every app whatever its policy: the screen's mean light may rise only so fast, and a frame brighter than that is dimmed to it, so a white flash, a strobe or lightning across the screen comes out dim. Darkening is let through at once, and a still screen is exact. `mild` lets black reach white in half a second, `strong` in two, `off`. The presenter measures each frame before its picture pass (`render/vulkan_presenter_flash.cpp`) |
| `graphics.comfort.vignette` | text | `"off"` | The steady view's vignette, in every app whatever its policy, only while a 3D scene draws: `moving` darkens the edges as the camera turns or moves (2 rad/s of turn or 15 m/s counts in full, closing in over about 80 ms and opening over 350 ms; a cut counts as still), `always` keeps them darkened. Every scene's camera is measured as it renders (`scene/camera_comfort.h`), and the presenter's picture pass draws it |
| `graphics.comfort.vignetteStrength` | number | 0.6 | How far the vignette darkens the corners, 0.1 - 0.9 |
| `graphics.comfort.centerDot` | text | `"off"` | A mark at the window's centre for the eye to rest on, only while a 3D scene draws: `dot` or `cross`, white ringed in black |
| `graphics.comfort.centerDotSize` | number | 4 | The mark's core, in CSS px (2 - 16) |
| `time.speed` | float | 1 | The viewer's speed for the app's clock (0.1 - 4): over `bro.time.scale`, so animations, timers, rAF time and game time run slower or faster (sound keeps its pitch). An app that must keep its own pace sets `bro.time.followsViewer = false`, and the panel says so ([time-api.js](time-api.js)) |

```js
bro.settings.set("graphics.colorVision.mode", "deutan");
bro.settings.set("graphics.quality.antialiasing", "taa");
bro.settings.set("graphics.quality.upscale", 0.75);
```

### Audio (`audio.*`)

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `audio.masterVolume` | float | 1.0 | Master volume (0.0 - 1.0) |
| `audio.muted` | bool | false | Master mute toggle |
| `audio.outputLatencyOffsetMs` | number | 0 | Added to the reported output latency, for a device that reports it wrong |

#### Audio output

The listener's shaping of everything an app plays, applied in broaudio's
output stage after the app's own master bus (`src/engine/audio_output.cpp`
holds the keys and their defaults). Every sound belongs to one of five
**groups**, `music`, `effects`, `voice`, `ambience` and `interface`: the app
tags its voices, playbacks and buses (`setVoiceGroup`, `setPlaybackGroup`,
`setBusGroup`, [audio-engine-api.js](audio-engine-api.js)), and an untagged
sound is an effect. Groups cost nothing while every group is at full volume,
unmuted and unequalized: sounds then sum straight into the master bus.

None of it adds delay, except the lookahead limiter when the listener picks it.
An app turns parts off with `bro.json`'s `audioOutput` (below) or
`bro.audio.output.allow` ([audio-output-api.js](audio-output-api.js)), which also
has the meters, spectra and curve responses the Audio panel draws.

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `audio.bypass` | bool | false | Sets aside every equalizer, hearing compensation, stereo width and swap, crossfeed, night mode and leveller (volumes, mutes, mono, balance and the limiter stay), to compare |
| `audio.<group>.volume` | float | 1 | A group's volume (0 - 2) |
| `audio.<group>.muted` | bool | false | Mutes a group |
| `audio.<group>.eq.on`, `.eq.preamp`, `.eq.bands` | curve | on, 0, `[]` | A group's own equalizer |
| `audio.eq.on`, `.preamp`, `.bands` | curve | on, 0, `[]` | The tone equalizer, over the whole output |
| `audio.correction.on`, `.preamp`, `.bands` | curve | off, 0, `[]` | Headphone or speaker correction, applied first. `audio.correction.name` names it (text) |
| `audio.hearing.on` | bool | false | Hearing compensation |
| `audio.hearing.left`, `.right` | number[9] | zeros | Each ear's boost in dB (-12 - +24) at 125, 250, 500, 1000, 2000, 3000, 4000, 6000 and 8000 Hz (`bro.audio.output.hearingHz`) |
| `audio.hearing.strength` | float | 1 | Scales every band (0 - 1) |
| `audio.hearing.compress` | float | 0 | How much less of the boost loud moments get (0 - 1): all of it below -50 dBFS, and at 1 none at -10 dBFS |
| `audio.stereo.balance` | float | 0 | -1 (left) - +1 (right) |
| `audio.stereo.width` | float | 1 | 0 (mono) - 2 (twice as wide) |
| `audio.stereo.mono` | bool | false | Both ears hear both channels |
| `audio.stereo.swap` | bool | false | Swaps left and right |
| `audio.crossfeed.on`, `.amount` | bool, float | off, 0.5 | Headphone crossfeed: each ear hears the other channel's lows, delayed and softened, as from speakers (amount 0 - 1) |
| `audio.night.on` | bool | false | Night mode: loud moments pulled down and quiet ones lifted, judged against the mix's own running level |
| `audio.night.compress`, `.lift` | float | 0.5, 0.5 | How far loud moments come down and quiet ones come up (0 - 1 each; 0 leaves that side alone) |
| `audio.night.attack`, `.release` | number | 10, 300 | How fast it acts on a loud moment and lets go, in ms (1 - 200, 20 - 3000) |
| `audio.night.window` | number | 3 | How long it listens to judge the mix's level, in seconds (0.5 - 20) |
| `audio.leveller.on` | bool | false | Holds the output's loudness near a target, slowly |
| `audio.leveller.target` | number | -20 | Its target in LUFS (-40 - -6) |
| `audio.leveller.maxBoost`, `.maxCut` | number | 12, 12 | The most it lifts and lowers, in dB (0 - 24) |
| `audio.leveller.speed` | float | 1 | 0.25 - 4: at 1 it moves at most 3 dB/s up and 8 dB/s down |
| `audio.output.gain` | number | 0 | Gain before the limiter, in dB (-30 - +18) |
| `audio.limiter.mode` | text | `"instant"` | `"instant"` (catches peaks on the sample, no delay) or `"lookahead"` (5 ms of delay, gentler). Whether the limiter runs, its ceiling and release are the app's (`setLimiterEnabled`, ...) |

A **curve**'s bands are an array of `{type, freq, gain, q, slope, channel, on}`:
`type` is `bell`, `lowshelf`, `highshelf`, `lowcut`, `highcut`, `notch` or
`bandpass`; `freq` in Hz; `gain` in dB (-30 - +30, bells and shelves); `q`
(0.1 - 40); `slope` in dB per octave for cuts (6 - 48); `channel` is `both`,
`left`, `right`, `mid` or `side`. Up to 24 bands. Missing fields take
`bell`, 1000 Hz, 0 dB, Q 0.707, 12 dB/oct, `both`, on.

```js
bro.settings.set("audio.voice.volume", 1.3);
bro.settings.set("audio.eq.bands", [
    { type: "lowshelf", freq: 105, gain: 4 },
    { type: "bell", freq: 3200, gain: -2.5, q: 1.4 },
]);
```

### Input (`input.*`)

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `input.scrollSpeed` | float | 48.0 | Pixels per mouse wheel tick |
| `input.doubleClickThresholdMs` | number | 500.0 | Max time between clicks for double-click (ms) |
| `input.doubleClickDistancePx` | float | 5.0 | Max movement between clicks for double-click (px) |

#### Input assistance

The viewer's input settings sit between the devices and every app (`engine/input_assist.h`). An app sees keys, text, buttons, motion and sticks as they shape them, with nothing of its own to do; the Preferences panels and test scripts go through them too.

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `input.keyboard.repeat` | bool | true | Off: a held key never repeats |
| `input.keyboard.repeatDelayMs` | number | 0 | The engine repeats a held key after this (0 = the system's; 500 when only the rate is set) |
| `input.keyboard.repeatRate` | number | 0 | Repeats a second once started (0 = the system's; 30 when only the delay is set) |
| `input.keyboard.slowKeysMs` | number | 0 | A key counts only once held this long; let go sooner, it never happened (0 = off) |
| `input.keyboard.bounceKeysMs` | number | 0 | The same key pressed again this soon after its release is ignored (0 = off) |
| `input.keyboard.stickyKeys` | bool | false | Shift, Ctrl, Alt or the system key pressed alone holds for the next key or click; twice locks it, a third time lets go. Held through another key it is an ordinary chord |
| `input.mouse.swapButtons` | bool | false | The right button is primary |
| `input.mouse.sensitivity` | float | 1 | Scales `movementX`/`movementY` (what a pointer-locked game reads; 0.1 - 10). The pointer itself moves as the system sets |
| `input.mouse.invertY` | bool | false | Inverts `movementY` |
| `input.scroll.invert` | bool | false | Natural scrolling: the wheel moves the content the other way |
| `input.gamepad.deadzone` | float | 0 | Radial stick deadzone (0 - 0.5; 0 = as the pad reports). Past it the deflection is rescaled to 0 - 1 |
| `input.gamepad.curve` | float | 1 | Exponent on that deflection (0.25 - 4): above 1 finer near the centre, below quicker off it |
| `input.gamepad.invertLeftY`, `.invertRightY` | bool | false | Inverts a stick's vertical axis |
| `input.gamepad.swapSticks` | bool | false | The left stick drives the right's axes and the other way |
| `input.gamepad.swapConfirm` | bool | false | The bottom (south) and right (east) buttons trade places |
| `input.gamepad.vibration` | float | 1 | Scales every rumble (0 - 1) |
| `input.gamepad.labels` | text | `"auto"` | The face-button labels apps show: `xbox` (A B X Y), `playstation` (shapes), `nintendo` (B A Y X), or `auto` from the pad's name. Read as `Gamepad.labels` |
| `input.actions.toggle` | text | `""` | Actions (comma list) a press turns on and the next press off, for whoever can't hold a key. Their releases do nothing; `isActionPressed` and the `action` events follow the toggle |

Slow keys and the engine's repeat run on the engine's clock, so headless `advanceTime` moves them. The text a key types goes with its key: held back with it, dropped with it, typed again on each repeat, and typed as shifted while sticky keys holds Shift (the layout's shifted character). Gamepad settings shape `navigator.getGamepads()` axes and buttons and the `gamepad:` action bindings alike.

### Appearance (`appearance.*`)

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `appearance.colorScheme` | string | `"system"` | Color scheme fed to CSS `@media (prefers-color-scheme: ...)`: `"system"` follows the OS theme (live, an OS theme flip restyles running apps), `"light"`/`"dark"` force a scheme. Applies to the app document, iframes, and system panels. Changing it at runtime re-evaluates every `@media` block and restyles immediately, which also makes it the headless-test hook for deterministic dark/light rendering. |

```js
// App prefers dark unless the user says otherwise
bro.settings.setDefault("appearance.colorScheme", "dark");

// User forces light regardless of the OS theme (persisted)
bro.settings.set("appearance.colorScheme", "light");
```

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `appearance.contrast` | text | `"no-preference"` | `more` or `less`: what `@media (prefers-contrast)` answers |
| `appearance.reduceTransparency` | bool | false | `@media (prefers-reduced-transparency: reduce)` matches |
| `appearance.forcedColors` | text | `"off"` | Forced colours: a palette replaces every page's (text, painted backgrounds, borders, links, buttons; shadows and gradients go). `dark` (white on black, yellow links), `light` (black on white), `deep` (white on dark grey, cyan links), `warm` (dark grey on cream), or `custom`. `@media (forced-colors: active)` matches, and `(prefers-contrast)` answers `more` for dark and light, `custom` for the others, unless `appearance.contrast` says otherwise. An element with `forced-color-adjust: none` keeps its own colours; pictures, canvases, video and 3D are untouched |
| `appearance.forcedColors.background`, `.text`, `.link`, `.button`, `.buttonText`, `.highlight` | text | the dark palette | The `custom` palette, as `#rrggbb` |
| `appearance.accent` | text | `""` | The viewer's accent colour (`#rrggbb` or a name; empty: the app's). Controls a page leaves at `accent-color: auto` take it, and so does the `AccentColor` system colour wherever a page names it, with `AccentColorText` black or white over it |
| `appearance.focusRing` | text | `"app"` | `visible`: what has keyboard focus (`:focus-visible`) is outlined 2 px in every page, even one that set `outline: none`; `strong`: 4 px, 3 px out. The ring comes from the viewer's sheet at the user origin with `!important`, which beats a page's own `!important` |
| `appearance.focusRing.color` | text | `""` | The ring's colour (empty: the accent) |
| `appearance.animationSpeed` | number | 1 | How fast pages' CSS transitions and animations run, 0 to 4: their durations and delays are divided by it, and 0 finishes them at once. Script animations (`element.animate`, canvas, 3D) keep their pace; `time.speed` slows an app's own clock |

### Language and region (`locale.*`)

The locale every page formats in by default, and the viewer's own formats over it (`engine/locale_prefs.h`, data in `util/locale_data.h`). Intl, `toLocale*String` and `navigator.language(s)` use it; apps read it as `bro.locale` ([locale-api.js](locale-api.js)). A change fires window's `languagechange`. The Language panel holds them.

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `locale.language` | text | `""` | A BCP 47 tag (`de-DE`), or empty for the OS's first preferred language |
| `locale.hourCycle` | text | `"auto"` | `auto` (the region's), `12` or `24` |
| `locale.dateOrder` | text | `"auto"` | `auto`, `dmy`, `mdy` or `ymd`: a numeric date's order, keeping the region's separator |
| `locale.firstDay` | text | `"auto"` | `auto`, `monday`, `saturday` or `sunday` |
| `locale.units` | text | `"auto"` | `auto`, `metric` or `imperial` |
| `locale.temperature` | text | `"auto"` | `auto`, `celsius` or `fahrenheit` |

The clock and date order apply where a page formats in the viewer's locale (none named, or that same tag); a page naming another locale gets its formats as they are.

### Window (`window.*`)

Where each app's window opens and whether it stays above others (`engine/window_placement.h`). The Window panel holds them.

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `window.remember` | bool | true | Open each app's window where it was when it last closed: its position, size and whether it was maximized. A place no display shows any more is ignored, and the window opens centered as usual. Only an app with an id (a settings layer of its own) is remembered. |
| `window.placement` | text | `""` | Each app's own (whatever the scope): its kept place, `x,y,width,height,maximized`, written as the app closes (not while fullscreen or minimized) |
| `window.onTop` | text | `"app"` | `app` (the manifest's `alwaysOnTop` and `bro.window.alwaysOnTop`), `always` or `never` for the main window |

### Power (`power.*`)

The battery saver (`engine/power_saver.h`): while it is on, every app is held to a lower frame rate and, unless the viewer keeps them, renders without the costliest 3D effects. No app policy turns it off. The engine reads the battery every 5 s. `bro-headless` starts with it off (`__host.setPower({state, percent})` gives a test a battery). The Power panel holds them.

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `power.saver` | text | `"low"` | When it is on: `off`, `low` (on battery at `power.lowPercent` or less), `battery` (on any battery) or `always` |
| `power.lowPercent` | number | 20 | The charge that counts as low, 1 - 100 |
| `power.saverFps` | number | 30 | The frame rate every app is held to while it is on (0: unchanged), 10 - 240 |
| `power.saverEffects` | bool | true | While on, also turn off ambient occlusion, reflections, bounce light and lens effects, and render 3D at 75% resolution at most |

### Attention (`attention.*`)

What apps may do to get the viewer's attention, and the app while another window has focus (`engine/viewer_style.h`). The Notifications panel holds them.

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `attention.notifications` | text | `"all"` | `bro.window.notify`: `all` (shown, with sound), `silent` (shown without sound) or `off` (not shown: `notify` returns 0) |
| `attention.flash` | text | `"allow"` | `allow` or `never`: whether `bro.window.flash` / `requestAttention` (and a window handle's) flash the taskbar. Turning a flash off always goes through |
| `attention.quiet` | bool | false | Quiet: no notifications, flashing or beeps from any app |
| `attention.quietUntil` | number | 0 | When quiet ends, ms since the epoch (0: when it is turned off) |
| `attention.backgroundVolume` | number | 1 | The app's sound while its window is unfocused, 0 - 1 of its volume |
| `attention.pauseInBackground` | bool | false | Stop the app's clock and sound while its window is unfocused, unless the app keeps its own pace (`bro.time.followsViewer = false`) |

`bro.window.beep` sounds only with `attention.notifications` at `all` and not quiet. The unfocused frame rate is `graphics.backgroundFps`.

### Captions (`captions.*`)

What apps caption with `bro.audio.caption` ([audio-world-api.js](audio-world-api.js)), shown by the engine's captions overlay (`system/captions.html`, `engine/captions.h`) over every app. The overlay never takes the pointer.

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `captions.show` | bool | false | Show the app's captions: speech with its speaker, sounds in brackets, an arrow toward a placed one. Apps read it as `bro.audio.captionsWanted` |
| `captions.sounds` | bool | true | Sounds described as well as speech |
| `captions.size` | number | 1 | Their size, 0.5 - 3 (1: 22 px) |
| `captions.background` | number | 0.75 | How dark their backing is, 0 - 1 |
| `captions.position` | text | `"bottom"` | `bottom` or `top` |
| `captions.indicators` | bool | false | Marks at the screen's edge toward the loudest sounds: every placed sound caption, and the loudest world audio emitters (by the world audio's own audibility ranking, named by material), brighter the louder. Ahead is the top edge |

### Text and reading (`text.*`)

Every page's text as the viewer reads best (`engine/viewer_style.h`, applied by htmlayout's user style to every computed style, in the app's document, its iframes, other windows and the system panels alike). The page does nothing; `getComputedStyle` and layout show the change.

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `text.scale` | float | 1 | Absolute font sizes times this (0.5 - 3). Scaled once where set; `em` and `%` sizes compute against the scaled parent; boxes keep their own sizes |
| `text.minSize` | number | 0 | No text smaller than this many px (0 = no minimum) |
| `text.font` | text | `""` | A font family put ahead of every page's own (monospace text keeps its own); a font that isn't installed falls through to the page's |
| `text.lineHeight` | float | 0 | Line height at least this times the text (0 = the page's) |
| `text.letterSpacing`, `text.wordSpacing` | float | 0 | At least this, in em |
| `text.paragraphSpacing` | float | 0 | A `<p>`'s bottom margin at least this, in em. WCAG 2.2's text spacing is 1.5, 0.12, 0.16 and 2 |

### Models (`models.*`)

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `models.dirs` | string | `""` | Directories holding model weights, a path list (`;` between entries on Windows, `:` elsewhere), searched by `bro.models.find` after `BRO_MODELS` and before the per-user models directory. An app's model directories are readable to it without `files`, so setting this reads each directory named: outside the app's own folders that needs `files`, and a refusal throws an Error with `code: 'EACCES'` (docs/apps.md, Permissions). See [models-api.js](models-api.js). |
| `models.sources` | string | `""` (= `wlejon/brovisionml-data wlejon/brosoundml-data wlejon/bro-assets`) | Where `bro.models.fetch` / `bro.models.available` look for a model folder, in order, separated by spaces or commas: a Hugging Face dataset `<owner>/<repo>`, or a full URL `<endpoint>/datasets/<owner>/<repo>` for a mirror or local server answering the same tree/resolve paths. Empty means the default. Installs go to the per-user models directory. See [models-api.js](models-api.js). |

## Action binding system

Define named actions with default key bindings. Users can rebind them. Key presses dispatch `"action"` events on the document.

### Defining and rebinding

| Function | Description |
|----------|-------------|
| `bro.settings.defineAction(name, keys [, options])` | Define an action with default bindings (app-level, not persisted). `options.deadzone` sets the axis-binding deadzone for this action (default 0.1) |
| `bro.settings.rebindAction(name, keys)` | Rebind an action (user-level, persisted) |
| `bro.settings.resetAction(name)` | Remove user-level rebind for a single action, reverting to app/engine defaults |
| `bro.settings.resetAllActions()` | Remove all user-level rebinds for actions at once |
| `bro.settings.getActionKeys(name)` | Get the current key bindings for an action |
| `bro.settings.getKeyAction(key)` | Get the action bound to a key (or `null`) |
| `bro.settings.getActions()` | Get all defined actions (engine + app) as `[{action, keys}, ...]` |
| `bro.settings.getAppActions()` | Get actions declared by the current app only |

A binding string is one of (all forms mix freely in one action, and are
accepted everywhere binding strings are: `defineAction` defaults,
`rebindAction`, and persisted rebinds):

| Form | Examples | Meaning |
|------|----------|---------|
| Web `KeyboardEvent.key` value | `" "`, `"ArrowUp"`, `"a"`, `"Enter"` | Keyboard key ([key values](https://developer.mozilla.org/en-US/docs/Web/API/KeyboardEvent/key/Key_Values): the strings you see in `event.key`) |
| `"mouse:<button>"` | `"mouse:left"`, `"mouse:right"`, `"mouse:x2"` | Mouse button: `left`, `middle`, `right`, `x1` (back), `x2` (forward) |
| `"gamepad:<button>"` | `"gamepad:south"`, `"gamepad:lefttrigger"` | Gamepad button (standard-layout names; triggers press past 0.1) |
| `"gamepad:<axis><+/->"` | `"gamepad:leftx+"`, `"gamepad:righty-"` | Stick axis direction: `leftx`, `lefty`, `rightx`, `righty`, each with `+` or `-` |

```js
// App defines actions with default bindings
bro.settings.defineAction("jump", [" ", "ArrowUp"]);
bro.settings.defineAction("attack", ["j", "x"]);
bro.settings.defineAction("move_left", ["a", "ArrowLeft"]);

// User rebinds (persisted across sessions)
bro.settings.rebindAction("jump", [" ", "w"]);

// Query bindings
bro.settings.getActionKeys("jump");    // [" ", "w"]
bro.settings.getKeyAction(" ");        // "jump"
bro.settings.getKeyAction("z");        // null

bro.settings.getActions();
// [{action: "jump", keys: [" ", "w"]},
//  {action: "attack", keys: ["j", "x"]},
//  {action: "move_left", keys: ["a", "ArrowLeft"]}]
```

### Gamepad bindings

Gamepad buttons participate in the same binding system via `"gamepad:<name>"`
strings, using the standard-layout button names (the common mapping-string
fields): `south`, `east`, `west`, `north`, `leftshoulder`, `rightshoulder`,
`lefttrigger`, `righttrigger`, `back`, `start`, `leftstick`, `rightstick`,
`dpup`, `dpdown`, `dpleft`, `dpright`, `guide`. Keyboard and gamepad bindings
mix freely in one action:

```js
bro.settings.defineAction("jump", [" ", "gamepad:south"]);
bro.settings.rebindAction("jump", ["w", "gamepad:north"]);   // persisted

bro.settings.getKeyAction("gamepad:south");  // null (after the rebind)
bro.settings.getKeyAction("gamepad:north");  // "jump"
```

A bound button's press/release edges dispatch the same `"action"` events as
keys (the analog triggers count as pressed past 0.1). `detail.key` carries the
`"gamepad:<name>"` string and `detail.gamepad` the controller's slot index.
See [gamepad-api.js](gamepad-api.js) for the full Gamepad API.

### Mouse-button bindings

`"mouse:left"`, `"mouse:middle"`, `"mouse:right"`, `"mouse:x1"` (back), and
`"mouse:x2"` (forward) bind mouse buttons. The action `"down"` fires when the
press reaches the app layer (presses consumed by engine overlays or system
panels never start an action, the same rule as keyboard actions, which never
fire for consumed keydowns); once a `"down"` fired, the matching `"up"` is
always dispatched on release regardless of what consumes it, so down/up pairs
stay balanced.

```js
bro.settings.defineAction("fire", ["mouse:left", "gamepad:righttrigger"]);
bro.settings.defineAction("aim", ["mouse:right"]);
```

### Gamepad-axis bindings

`"gamepad:<axis><+/->"` binds one direction of a stick axis (`leftx`, `lefty`,
`rightx`, `righty`) as a pressable input: it counts as pressed once the
deflection along that direction crosses the action's **deadzone** (default
0.1, matching the trigger convention; per-action override via
`defineAction(name, keys, { deadzone })`).

Release uses **hysteresis**: a pressed axis binding releases only when the
deflection falls below `deadzone * 0.75` (a 25% release margin), so jitter
right at the threshold can't spam down/up pairs.

```js
// WASD + left stick, with a wider stick deadzone for this action
bro.settings.defineAction("move_right", ["d", "gamepad:leftx+"], { deadzone: 0.25 });
bro.settings.defineAction("move_left",  ["a", "gamepad:leftx-"], { deadzone: 0.25 });
```

### Action events

When a key bound to an action is pressed or released, an `"action"` event is dispatched on `document.body` with a `detail` object:

```js
document.addEventListener("action", (e) => {
    console.log(e.detail.action);  // "jump"
    console.log(e.detail.phase);   // "down" or "up"
    console.log(e.detail.key);     // " " (the actual key pressed)

    if (e.detail.action === "jump" && e.detail.phase === "down") {
        player.jump();
    }
});
```

| `detail` property | Description |
|--------------------|-------------|
| `action` | The action name (e.g. `"jump"`) |
| `phase` | `"down"` on press, `"up"` on release |
| `key` | The binding string that triggered the action (`" "`, `"mouse:left"`, `"gamepad:leftx+"`, ...) |
| `strength` | The binding's contribution at the edge: 1/0 for keys and mouse buttons, the analog value for triggers, the deadzone-rescaled deflection for axis bindings (0 on `"up"`) |
| `gamepad` | Controller slot index: present only for gamepad-originated events |

Keyboard action events fire after the standard `keydown`/`keyup` event. Both events propagate independently.

### Polled action state

For per-frame game loops, poll instead of (or alongside) listening:

| Function | Description |
|----------|-------------|
| `bro.settings.getActionStrength(name)` | Current analog strength 0..1: the max over all of the action's bindings. Keyboard keys and mouse buttons contribute 0/1, gamepad buttons their analog value (triggers are analog), axis bindings their deadzone-rescaled deflection `(m - deadzone) / (1 - deadzone)` |
| `bro.settings.isActionPressed(name)` | Polled pressed state. Axis bindings use the same hysteresis latch that drives their `"action"` events, so polling always agrees with the down/up stream |

```js
bro.settings.defineAction("move_right", ["d", "gamepad:leftx+"]);

function tick() {
    const v = bro.settings.getActionStrength("move_right");  // analog on stick,
    player.x += v * speed * dt;                              // 0/1 on the key
    if (bro.settings.isActionPressed("jump")) { /* ... */ }
}
```

Unlike `"action"` events (edges only), `getActionStrength` tracks analog
changes continuously, a trigger held at 0.9 reads 0.9 even though no new
event fired since it crossed the press threshold.

## Priority system

Settings are resolved with four layers (later wins):

1. **Engine defaults**: hardcoded values (see tables above)
2. **App overrides**: set via `bro.json` or `bro.settings.setDefault()` at runtime
3. **The user's for all apps**: `bro.settings.set(k, v, {scope: "all"})` and the panels at All apps, persisted in the shared profile
4. **The user's for this app**: `bro.settings.set()`, persisted in the app's own file (an app with no id has no such layer)

The highest layer that sets a key wins. `bro.settings.reset()` clears this app's own layer; `{scope: "all"}` the profile's, `{scope: "both"}` both.

## Runtime behavior

Settings changed via `bro.settings.set()` take effect immediately:

| Setting | Runtime effect |
|---------|---------------|
| `graphics.fullscreen` | Toggles fullscreen |
| `graphics.vsync` | Recreates the swapchain with the new present mode |
| `graphics.width/height` | Resizes window (windowed mode only) |
| `graphics.resizable` | Toggles window resizability |
| `graphics.maxFps` | Changes the present-rate cap |
| `graphics.backgroundFps` | Changes the unfocused rate |
| Video output keys | Apply on the next frame |
| `audio.masterVolume` | Adjusts master gain |
| `audio.muted` | Mutes/unmutes audio |
| Audio output keys | Reshape the output on the next frame, gliding rather than clicking |
| `input.*` | Updates input behavior immediately |
| Action bindings | Lookup tables rebuilt immediately |

## Persistence

The shared profile is the engine-global `.bro_settings.json` next to the executable (inside a macOS app bundle, in the user data directory instead).

- An app whose `bro.json` gives it an id keeps its own layer in its own file, `bro_settings.json` in its config directory (`bro.app.configDir`, [app-api.js](app-api.js)), over that profile.
- Any other app's user layer is the profile itself.
- A `bro-headless` run keeps both layers in two files of its own in the temp directory, deleted when it exits, so tests never change what the user set, nor what another run sees.

A write to the profile from an app with a file of its own reads the file first. Values another app has written since are kept, except for the keys this app set or reset. A running app sees another app's change to the profile the next time it starts.

The file uses a flat key-value JSON format:

```json
{
  "graphics.vsync": "false",
  "audio.masterVolume": "0.7",
  "input.bindings.jump": " ,w"
}
```

It is written automatically on every `bro.settings.set()` or `bro.settings.rebindAction()` call, and read at engine startup.

## Preferences modal

The engine ships a standard Preferences dialog reachable in every app, menu bar or not, with **Ctrl+,** (**Cmd+,** on macOS; the page's keydown sees the chord first, and an app that cancels it keeps it for its own settings), and also via **Edit → Preferences** or any key an app binds to `system_toggle_settings` (unbound by default). `bro.settings.openPreferences(panel)` shows it from a menu item or button of the app's own, at a panel by its file's name in `system/settings` (`"privacy"`), or without one at the panel last shown; it answers `false` when there is no such panel. An app that keeps Ctrl+, for itself owes its users such an item. It fills the window and closes with its × or **ESC**; in a window under 720 px wide the list of panels is a menu under the title instead of a sidebar.

Default panels are `Video`, `Audio`, `Input`, `Reading`, `Appearance` and `Profiles`, covering the keys in the tables above. The Video panel has five tabs over the graphics and [video output](#video-output) keys:
- **Display**: window size (a preset or exact width and height), windowed or fullscreen, resizable, vsync, a frame cap (presets or an exact rate), the background rate, and what the display and GPU offer.
- **Quality**: a preset (App, Low, Medium, High, Ultra; changing a choice shows Custom), antialiasing, upscaling and sharpening, render resolution, shadows, ambient occlusion, reflections, bounce light, ray tracing, bloom, dither, and the frame budget.
- **Picture**: a calibration pattern for brightness and contrast, the picture sliders and invert, and colour vision. A colour test shows pairs of shades along each confusion line, with the filters set aside while it runs. The pairs you can't tell apart suggest a correction.
- **Comfort**: field of view, lens effects, reduce motion, flash reduction, the steady view (a vignette while moving or always, how far in, a centre dot or cross and its size), and the game speed (with a note in an app that keeps its own pace).
- **Performance**: the frame rate and its history, where a frame's time goes (script, layout, raster, GPU, draw, present and the picture pass's part of it), the perf overlay, and what this app allows.

Its scripts are `system/lib/video-panel.js` (the shell and Display), `video-quality.js`, `video-picture.js`, `video-comfort.js` and `video-perf.js`. The Audio panel has seven tabs over the [audio output](#audio-output) keys:
- **Volume**: master and group volumes with live meters, mute, and solo (one group alone while the panel is open, never saved).
- **Equalizer**: the tone curve and each group's on a graph over the output's spectrum. Drag a node for frequency and gain, use the wheel for Q or slope, and double-click to add a band. It has presets and copying a curve to another, each undoable.
- **Headphones**: paste an AutoEq / Equalizer APO correction; crossfeed, width and swap.
- **Dynamics**: the last ten seconds of loudness in and out with each stage's gain; night mode with strengths, its amounts and timing, and its law drawn with where the sound is now; the leveller.
- **Hearing**: per-ear compensation drawn as an audiogram, with strength and how much less loud moments get. A hearing test plays pulsed tones per ear and frequency, rising until you hear them. Each threshold is read against ISO 226's threshold of hearing, and the result is how far each one sits from the best. Balance and mono.
- **Captions**: the app's captions on or off, sounds described too, their size, backing and place, a sample, and sound indicators (`system/lib/audio-captions.js`).
- **Output**: how the limiter catches peaks and what it is doing, output gain, levels and loudness, the output's delay, and what this app allows.

A footer holds Bypass for comparing and the resets, which ask first and can be undone. A part the app has turned off shows as off in this app.

The Input panel has four tabs over the input and [input assistance](#input-assistance) keys:
- **Keyboard**: repeat on or off, its delay and rate; slow keys, bounce keys, sticky keys; a field to try them in, with what sticky keys holds.
- **Mouse**: the primary button, double-click time and reach, sensitivity and inverted motion, scroll speed and direction.
- **Gamepad**: deadzone, response curve, inverted sticks, swapped sticks, which button confirms, the face-button labels, vibration strength, and each connected pad's sticks as the app reads them.
- **Controls**: the app's actions with their keys (click a key to rebind it, right-click to remove it, + to add one), each with **Press to toggle**.

Its scripts are `system/lib/input-panel.js` (Keyboard, Mouse, Gamepad) and `input-controls.js`.

The Reading panel has two tabs over the [text](#text-and-reading-text) and appearance keys:
- **Text**: size, the smallest text, a font (a list or any installed font), spacing with one button for comfortable spacing, and a sample page.
- **Colours**: contrast, less transparency, forced colours chosen from swatches of each palette, your own palette's colours, and the sample.

Its script is `system/lib/reading-panel.js`.

The Appearance panel has two tabs:
- **Accent and focus**: accent swatches or any `#rrggbb`, the focus ring (the app's, always shown, thick) and its colour, and a sample of accent controls beside a button that hides its outline.
- **Animation**: the speed, with Off, Slower, Normal and Faster, and a moving sample.

Its script is `system/lib/appearance-panel.js`.

The Notifications panel (`system/lib/notifications-panel.js`) has two tabs:
- **Notifications**: quiet for an hour, three hours or until turned off, with when it ends; notifications shown with sound, silently or not at all; flashing allowed or never.
- **In the background**: the volume while another window has focus, and pausing the app until you come back.

The Privacy panel (`system/lib/privacy-panel.js`) is this app's permissions (docs/apps.md, Permissions) rather than settings: each capability it declares with the viewer's answer (Allow, Ask, Deny) and when it was last used, the files and folders picked for it with Forget beside each, and, once there are answers, a button that takes them all back. Changes go to the grant store through `__bro.privacy` and reach the running app at once; only the viewer's own clicks there make them.

The Window panel (`system/lib/window-panel.js`) turns remembering on and off, shows the place kept for this app with a button to forget it, and sets keep-on-top.

The Power panel (`system/lib/power-panel.js`) shows the battery (on battery, charging, the charge and time left) and whether the saver is on, and sets when it turns on, what counts as low, its frame rate and whether it trims effects.

The Language panel (`system/lib/language-panel.js`) chooses the region (or the system's), the clock, date order, first day of the week, measures and temperature, with a sample of a date, a long date, a time, a number and measures written that way.

The Video, Input, Reading, Appearance, Notifications, Language, Profiles and app panels' tab shell is `system/lib/panel-tabs.js`.

The Profiles panel keeps named copies of the profile every app shares (everything set for All apps), in `profiles.saved`, with the one in use in `profiles.active`:
- **Profiles**: use one (what it sets is set, the rest of the shared profile goes back to the defaults; an app's own settings stay), update it with the settings as they are, delete it (with undo), or save the settings as a new one. Each can switch in by itself when a gamepad connects or when the window is on a given display (`profiles.rules`), and the one before comes back when that ends. The panel watches for these whether Preferences is open or not, built at startup once there is a rule.
- **Export and import**: the profiles and their rules as text to copy, and text pasted from another machine imported (its profiles added, replacing any of the same name).

Its script is `system/lib/profiles-panel.js`.

The sidebar's **Search settings** field finds a setting in any panel by its words: labels, group titles, tabs and choices, each result naming its panel (`__bro.settingsUI.search`). Choosing one shows the panel with the setting brought into view and lit for a moment (`PanelUI.reveal`, on the tab it is on). A panel never shown yet is built for the search.

Text fields in Preferences take typing like the app's own (the search, a profile's name, a font, a colour): keys go to the focused field after its listeners, and Escape there leaves the field rather than closing Preferences.

In an app with a layer of its own, the header's **Changes apply to** switch picks where the panels' changes go: **All apps** (the default) or **Only <app>**. A control whose key this app sets of its own shows a **This app ×** chip; clicking it hands the key back to the all-apps value. Its changes keep going to this app while it sets the key, whatever the switch says. With All apps, a reset forgets the value for this app and for all apps; with Only <app>, only this app's. Its scripts are `system/lib/audio-panel.js` (the shell and Volume), `audio-eq-tab.js`, `audio-dynamics.js`, `audio-hearing.js` and `audio-output-tab.js`, drawing with `audio-eq.js` and `audio-plots.js` on `panel-controls.js`. Apps extend the dialog by dropping HTML files into `<app-dir>/system/settings/`. The engine scans that directory at startup and the nav auto-populates tabs from whatever it finds, no registration step.

See [system-panels.md](system-panels.md) for the full system-panel authoring surface (the `__bro` bridge, panel lifecycle hooks, `<script src>` support). The rest of this section covers just the settings-specific piece: getting a new tab's content region positioned correctly.

### The app's own settings

An app describes its own settings with `bro.settings.declare`, and Preferences shows them first in its list, in a panel named after the app (`system/settings/app.html`, `system/lib/app-panel.js`). The panel appears with the first declaration, follows later ones, and starts again from nothing when the app reloads. Its controls write the app's own keys, which are always this app's layer, and its footer resets one tab or every declared key.

```js
bro.settings.declare("game.difficulty", { type: "choice", label: "Difficulty", group: "Play", default: "normal",
                                          options: [["easy", "Easy"], ["normal", "Normal"], ["hard", "Hard"]] });
bro.settings.declare("game.hints", { type: "toggle", label: "Hints", text: "Show where to go next", group: "Play", default: true });
bro.settings.declare("game.fov", { type: "slider", label: "Field of view", min: 60, max: 110, step: 1, unit: "°", group: "Camera", default: 80 });
bro.settings.declare("game.cape", { type: "color", label: "Cape", tab: "Profile", default: "#aa3322" });
```

| Spec field | Meaning |
|------------|---------|
| `type` | `toggle` (a switch), `slider`, `choice`, `text`, or `color` (`#rrggbb`) |
| `label`, `hint` | The row's label (the key when omitted) and its tooltip |
| `group`, `tab` | The group the row sits in and the tab the group is on, in the order first declared. With one tab the strip is hidden |
| `default` | The app's default, as `setDefault` |
| `min`, `max`, `step`, `unit`, `percent` | A slider's range, step, and how its value reads (`percent: true` shows 0.5 as 50%) |
| `options` | A choice's values: plain values, `[value, label]`, or `{value, label}`. Up to four are pills, more a list. The value written keeps its type |
| `text` | A toggle's text beside the switch |
| `placeholder` | A text field's placeholder |

### A panel of its own

For anything the declared controls can't show, an app can bring its own panel. Create `<app-dir>/system/settings/gameplay.html`:

```html
<!DOCTYPE html>
<html>
<head>
<title>Gameplay</title>
<style>
html, body { margin: 0; padding: 0; background: transparent;
             font-family: Consolas, monospace; font-size: 12px; color: #e0e0e0; }
#panel { position: absolute; background: #1a1a1a; padding: 24px 28px; box-sizing: border-box; }
h1 { margin: 0 0 20px 0; font-size: 16px; color: #e0e0e0; }
.row { margin-bottom: 14px; }
.label { display: inline-block; width: 140px; color: #999; }
</style>
</head>
<body>
<div id="panel">
    <h1>Gameplay</h1>
    <div class="row"><span class="label">Difficulty</span>
        <select id="difficulty">
            <option value="easy">Easy</option>
            <option value="normal">Normal</option>
            <option value="hard">Hard</option>
        </select>
    </div>
</div>

<script src="../lib/panel-runtime.js"></script>
<script>
(function() {
    var panel = document.getElementById('panel');
    PanelLayout.onResize(function() {
        PanelLayout.positionContent(panel);
    });

    var sel = document.getElementById('difficulty');
    sel.value = bro.settings.get('game.difficulty') || 'normal';
    sel.addEventListener('change', function() {
        bro.settings.set('game.difficulty', sel.value);
    });
})();
</script>
</body>
</html>
```

The tab label comes from the `<title>` element; the file's stem (`gameplay`) becomes the panel id. Use `bro.settings.set(...)` for any key, custom app keys are persisted alongside engine keys and survive restarts. `PanelLayout` (`system/lib/panel-runtime.js`) is what keeps this tab's content region aligned with the modal shell. See [system-panels.md](system-panels.md#panellayout--shared-modal-geometry).

## bro.json integration

Settings from `bro.json` flow into the app override layer. These keys are supported:

```json
{
    "app": ".",
    "title": "My App",
    "width": 1200,
    "height": 800,
    "vsync": false,
    "resizable": true,
    "maxFps": 120,
    "scrollSpeed": 60,
    "doubleClickThreshold": 400,
    "doubleClickDistance": 8
}
```

User overrides take priority over `bro.json` values.

`audioOutput` says which parts of the listener's [audio output](#audio-output)
apply while the app runs. A part turned off acts as if the listener had it off;
their settings are kept for other apps, and the Audio panel shows the part as
off in this app. The parts are `groups` (group volumes, mutes and equalizers),
`eq` (the tone equalizer), `correction`, `hearing` (with mono and balance),
`spatial` (width, swap, crossfeed) and `dynamics` (night mode, leveller).

| Value | Parts that apply |
|-------|------------------|
| `true` (the default) | All |
| `false` or `"exact"` | `correction` and `hearing` only: the app's own mix exactly, through the listener's headphones and ears. For a music app, a mastering tool, a rhythm game |
| `"none"` | None |
| `{"dynamics": false, ...}` | All but those set false |

```json
{ "audioOutput": { "dynamics": false } }
```

An app can change its policy at run time with `bro.audio.output.allow(...)`
([audio-output-api.js](audio-output-api.js)).

`videoOutput` does the same for the viewer's [video output](#video-output). Its
parts are `picture`, `colorVision`, `quality` and `comfort`.

| Value | Parts that apply |
|-------|------------------|
| `true` (the default) | All |
| `false` or `"exact"` | `colorVision` and `comfort` only: the app's own picture and rendering choices exactly, for an app whose look depends on its exact colours |
| `"none"` | None |
| `{"quality": false, ...}` | All but those set false |

```json
{ "videoOutput": { "quality": false } }
```

At run time: `bro.video.output.allow(...)` ([video-output-api.js](video-output-api.js)).

Additionally, `bro.json` carries **startup-only window-management keys**. These
configure the window at creation and are *not* settings (no user-override layer,
no persistence; runtime control is `bro.window.*`. See
[window-api.js](window-api.js)):

```json
{
    "borderless": true,
    "alwaysOnTop": true,
    "minWidth": 320,
    "minHeight": 240,
    "maxWidth": 1600,
    "maxHeight": 900,
    "windowX": 100,
    "windowY": 100,
    "display": 1
}
```

`windowX`/`windowY` (both required together; negative values are legal on
multi-monitor desktops) win over `display` (a display *index* to center the
window on). Positioning keys are skipped in headless mode.
