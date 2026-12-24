# Bro

[![CI](https://github.com/wlejon/bro/actions/workflows/ci.yml/badge.svg)](https://github.com/wlejon/bro/actions/workflows/ci.yml)
[![CodeQL](https://github.com/wlejon/bro/actions/workflows/codeql.yml/badge.svg)](https://github.com/wlejon/bro/actions/workflows/codeql.yml)
[![Nightly](https://github.com/wlejon/bro/actions/workflows/nightly.yml/badge.svg)](https://github.com/wlejon/bro/actions/workflows/nightly.yml)
[![Download nightly](https://img.shields.io/github/v/release/wlejon/bro?label=download%20nightly)](https://github.com/wlejon/bro/releases/latest)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

Native app, 3D, audio, and local GPU AI runtime for **HTML, CSS, and JavaScript**. Built on a custom HTML/CSS layout engine (tracked live against Chromium on [broparity](https://wlejon.github.io/broparity/)), its own GPU 2D renderer, Vulkan 1.3 ray-traced 3D, Box3D physics, real-time HRTF spatial audio, and an in-process JS JIT/AOT compiler. Windows, Mac, and Linux.

**this is pre-alpha**, built daily with coding agents, and built for coding agents.

<table>
  <tr>
    <td width="50%">
      <a href="docs/showcase/creek.jpg"><img src="docs/showcase/creek.jpg" alt="Creek: procedural mountain stream, morning mist, deer, and spatial audio"></a><br>
      <b>Creek:</b> Mountain stream with refractive water, volumetric mist, deer &amp; birds, plus synthesized HRTF birdsong &amp; glen reverb (<code>bro workshop/demos/creek</code> · <a href="https://wlejon.github.io/bro/#showcase">listen</a>)
    </td>
    <td width="50%">
      <a href="docs/showcase/shore.jpg"><img src="docs/showcase/shore.jpg" alt="Shore: coastal cove, breaking surf, wet sand reflections, gulls and sanderlings"></a><br>
      <b>Shore:</b> Coastal cove with volumetric clouds, breaking surf, wet sand reflections &amp; seabirds, plus synthesized spatial waves &amp; gulls (<code>bro workshop/demos/shore</code> · <a href="https://wlejon.github.io/bro/#showcase">listen</a>)
    </td>
  </tr>
  <tr>
    <td width="50%">
      <a href="docs/showcase/halt.jpg"><img src="docs/showcase/halt.jpg" alt="Halt: rainy night country railway platform with volumetric lamps and puddles"></a><br>
      <b>Halt:</b> Rainy night railway halt with volumetric lamps, rippled puddles &amp; a running railcar, plus synthesized rain, bell &amp; engine audio (<code>bro workshop/demos/halt</code> · <a href="https://wlejon.github.io/bro/#showcase">listen</a>)
    </td>
    <td width="50%">
      <a href="docs/showcase/clockroom.jpg"><img src="docs/showcase/clockroom.jpg" alt="Clockroom: procedural clockmaker workshop with Vulkan ray-traced GI"></a><br>
      <b>Clockroom:</b> Procedural clockmaker's room (zero external 3D assets), Vulkan ray-traced GI &amp; geared trains, plus synthesized ticks, chimes &amp; stove (<code>bro workshop/demos/clockroom</code> · <a href="https://wlejon.github.io/bro/#showcase">listen</a>)
    </td>
  </tr>
</table>

## What's in the runtime

Three core pillars in one native C++20 runtime:

- **HTML/CSS/JS app layer** with Chromium-grade layout parity ([broparity](https://wlejon.github.io/broparity/)).
- **Real-time 3D, physics, and audio engine:** Vulkan 1.3 ray-traced GI, procedural geometry & `.bk` GPU kernels, Box3D rigid bodies, and lock-free HRTF spatial audio & synthesis.
- **On-device GPU AI:** local text, vision, diffusion, 3D splats, speech, and music inference callable directly from JS.

## Getting started

The fastest way to try `bro` is the automated **nightly bundle** (one download with the native runtime, bundled `workshop/` apps, starter templates, offline API `docs/`, and `AGENTS.md`):

```bash
# Linux (x64) & macOS (Apple Silicon)
curl -fsSL https://wlejon.github.io/bro/install.sh | sh

# Windows (PowerShell)
irm https://wlejon.github.io/bro/install.ps1 | iex
```

Or grab the nightly zip directly from [GitHub Releases](https://github.com/wlejon/bro/releases/tag/nightly), then run:

```bash
bro                         # open the project manager (includes Bro Workshop)
bro --init hello            # scaffold a new app (see: bro --list-templates)
bro hello                   # run your app
bro --install hello         # stamp a standalone native executable with AOT JS
```

Full walkthrough, runnable examples, and live API reference: **[wlejon.github.io/bro](https://wlejon.github.io/bro/)** and [docs/getting-started.md](docs/getting-started.md).

## Broworkshop

[broworkshop](https://github.com/wlejon/broworkshop) houses runnable apps built with bro (living 3D worlds with procedural audio like `creek`, `shore`, `halt`, `clockroom`, and `reef`, plus physics sandboxes, synths, games, tools, and local AI labs) and ships bundled inside every nightly download as `workshop/`.

```bash
bro ../broworkshop/bro.json               # open the app launcher
bro ../broworkshop/demos/creek            # launch any single app directly
```

The launcher and starter apps live in the sibling [broworkshop](https://github.com/wlejon/broworkshop) repo: clone and reshape them for your own thing. bro is the runtime; the workshop is where the patterns are worked out.

## Why

Coding agents build web UIs well, while native GUI toolkits usually take far more trial and error to get right.

`bro` keeps HTML, CSS, and JavaScript as the app and UI layer, and owns the rendering, compute, physics, audio, and local AI pipelines underneath. A 3D scene graph with Vulkan ray-traced GI, Box3D rigid-body dynamics, HRTF spatial audio and synthesis, custom GPU/CPU kernels (`.bk`), mesh generation, game networking, native dialogs/menus, and local GPU models all sit directly beside the DOM in the same frame loop.

With `bro.eye` (deterministic visual, DOM, 3D geometry, motion, and lookdev critics), `bro.ear` (deterministic acoustic & perceptual audio analysis), `bro-headless` (virtual time, screenshots, and audio capture), `bro-ctl` (text-diffed live window view & control), and bundled offline `*-api.js` docs matching each binary, coding agents can build, measure, see, hear, and verify complete native apps in a closed loop.

## Hello world

```html
<!-- hello/index.html -->
<h1 id="msg">Hello</h1>
<button id="btn">Click me</button>
<script>
  document.getElementById('btn').addEventListener('click', () => {
    document.getElementById('msg').textContent = 'Hello, bro';
  });
</script>
```

```bash
bro path/to/hello
```

See [broworkshop](https://github.com/wlejon/broworkshop) for example applications.

## What you get

**The app layer.** Write UI the way you already do: HTML5, CSS (flexbox, grid, gradients, border radius, overflow/scroll), SVG, Canvas 2D, WebGL 2.0, Web Components with Shadow DOM, Web Animations, Web Workers, Fetch, `localStorage`, `indexedDB`, Node-style `brokit` APIs (`fs`, `crypto`, `sqlite`, `child_process`, `WebSocket`), native `<terminal>` and `<appview>` elements, and real text inputs.

HarfBuzz shapes text with bidi reordering, so ligatures, cursive joining, and RTL come out right. `three.js` and jQuery just work, and your web knowledge (and your coding agent's) transfers directly.

**Engine subsystems.** Built into the runtime and callable directly from JS:

| Reach for | to |
|---|---|
| `bro.scene` · `bro.rigging` · `bro.animation` | 3D scene graph (meshes, splats, sprites, particles, PBR & ray-traced GI lighting), skeletons/IK/autoRig, keyframe & state-machine animation |
| `scene.createTerrain` · `createTileWorld` · `bro.tiles` · `bro.voxeldag` · `bro.flora` | chunked height-field terrain, square/hex tile grids, plane/cube-sphere GPU tile caches, GPU-raymarched sparse voxel DAGs, plant ecosystem simulation |
| `bro.kernel` · `bro.table` | brokernel (one `.bk` source compiled in-process to SPIR-V and native CPU code) · off-heap SIMD-JIT columnar tables (CSV/Parquet/Arrow, zero-copy `KernelBuffer` & tensor views) |
| `bro.dynamics` | deterministic rigid bodies over Box3D in worlds the caller steps: shapes, breakable joints, touches/hits, raycasts, `@cpu` kernel fields |
| `AudioContext` · `SynthGraph` · `bro.audio` · `bro.ear` | real-time audio (synthesis, effects, spatial, MIDI), procedural synth graphs, physical world acoustics, offline audio analysis |
| `bro.mesh` · `bro.ai.game` · `bro.net` | mesh generation + CSG · navmesh/steering/MCTS/NN game AI · game networking + rollback sessions (determinism lint & state-hash desync detection) |
| `<video>` · `VideoEncoder` · `GifEncoder` · `bro.media` | VP8, VP9, AV1, H.264 and H.265 playback, VP9 + hardware AV1/HDR10 + GIF encoding, media probing/peaks/thumbnails |
| `<terminal>` · `bro.terminal` · `bro.search` · `bro.themes` | GPU VT/xterm terminal element over `bropty`/`bromux`, fzf/rg search, Oklab/WCAG/APCA themes |
| `bro.eye` · `bro.ear` · `bro.ctl` | closed-loop visual, DOM, 3D geometry, motion & 4D world critics (`audit`, `scene`, `structure`, `lookdev`, `diagnose`, `motion`, `world`, `fit`) · deterministic audio measurement, spectrograms, cochleagrams & SynthGraph fitting · live text-diffed app control |
| `bro.window` · `bro.menu` · `bro.gizmo` · `bro.app` · `bro.permissions` · `bro.settings` · `bro.steam` | multi-window, native dialogs & menu bars, 3D gizmos, app lifecycle/grants/settings, Steamworks, `bro.profiler`, and `bro.inbox` |

**On-device AI.** Every modality above, the engine can also **generate and perceive**, locally, on the GPU, in the frame loop. No API key, no network, runs offline. `bro.gpu` probes the live CUDA/Vulkan/Metal/CPU backend, and `bro.models` discovers and downloads verified weights.

| Reach for | to |
|---|---|
| `bro.lm` | generate & understand **text** (Qwen3, Qwen3.5, Qwen3-VL, Mistral, Gemma, Llama 3, NLLB, CLIP/T5, Laya) |
| `bro.diffusion` · `bro.vision` | generate **images** (U-Net/VAE, LoRA, ControlNet) · perceive them (SAM / SAM 2.1, depth, normals, matting, wildlife) |
| `bro.triposplat` · `bro.motion` | generate **3D** Gaussian splats from a single image · generate **animation** from text |
| `bro.tts` · `bro.stt` · `bro.diar` | **speak** (Kokoro, Qwen3-TTS, OmniVoice) · **hear** (Whisper, Parakeet, Qwen3-ASR) · **separate speakers** |
| `bro.music` · `bro.rave` | generate & separate **music** (YuE2-3B songs, endless steered streams, HTDemucs 4-stem separation) · neural audio encode/decode |
| `bro.wake` · `bro.kws` · `bro.mic` · `bro.sense` · `bro.gesture` · `bro.listen` | wake words, keyword spotting, live mic, model-free acoustic sensors, gestures, concurrent streams |
| `bro.tensor` · `bro.image` | the tensor + CPU/GPU image-kernel substrate underneath them all |

**Symbolic constraint solving & static checks.** `bronze` and `brass` include an in-process 32-bit bitvector (`int32`) SMT solver over straight-line JS functions (`bro.solve`, `bro.solveWithCert`, `bro.solveAll`, `bro.prove`, `bro.optimize`, `bro.superoptimize`, `bro.rewriteSource`, `bro.fuzz`, `bro.layout.solve`) and static kernel/rollback lint checks.

Every `bro.*` namespace and host global has an annotated JSDoc reference in [`docs/`](docs/) (`docs/catalog.json` and `docs/bro.d.ts` index the full surface; read the `*-api.js` files, not the C++ source).

**For development.** Headless mode runs the full GPU/font/WebGL pipeline without a window (or CPU-only with `--no-gpu`), driven by JS with virtual time for deterministic tests ([docs/headless.md](docs/headless.md)). Line coverage via OpenCppCoverage (Windows/MSVC) runs via `pwsh scripts/coverage.ps1` in any repo ([docs/coverage.md](docs/coverage.md)).

## Architecture

C++20 on Vulkan 1.3 (MoltenVK on macOS) and Box3D, drawing its own 2D and 3D, with its own windows and input on every platform (Win32, Cocoa, Wayland). JavaScript compiles in process via [bronze](https://github.com/wlejon/bronze) on [brass](https://github.com/wlejon/brass): interpreter + tiered JIT at boot, and profile-guided AOT for installed apps (`bro --install myapp`) with no external linker ([docs/apps.md](docs/apps.md)).

The core engine is one shared library, `libbro`, with optional capability packs lazy-loaded as sidecar libraries on Linux/macOS or linked statically on Windows ([docs/build-options.md](docs/build-options.md)). Four runtime executables sit over `libbro`: `bro` (windowed), `bro-headless` (scripting and testing), `bro-server` (dedicated headless server), and `bro-app-stub` (stamped into installed app binaries by `bro --install`), alongside `bro-ctl` ([docs/agent-control.md](docs/agent-control.md)), `bromux`, and `bronze`. The underlying libraries live in focused sibling repos; see [docs/ecosystem.md](docs/ecosystem.md) if you want the full map.

## Building

See [BUILDING.md](BUILDING.md) for prerequisites and build commands across Windows, Linux, and macOS, and [docs/build-options.md](docs/build-options.md) for build options and platform-specific subsystems.

## Usage

Running `bro` with no arguments opens the **project manager**: create projects from skeletons, open folders, or drop in folders and .zip files. See [docs/projects.md](docs/projects.md).

To run a specific app directly, pass its path:

### Windowed mode

```bash
# Windows
./build/Release/bro.exe ../broworkshop/bro.json

# Linux / macOS
./build-release/bro ../broworkshop/bro.json
```

Loads the app's `index.html`, applies stylesheets, executes scripts, and opens a window.

### Headless mode

```bash
bro-headless ../broworkshop/demos/dom-lab test.js                           # script file
bro-headless ../broworkshop/demos/dom-lab -e "document.querySelector('#btn').click()"
```

Core headless globals include `screenshot(path)`, `advanceTime(ms)`, `flush()`, `sleep(ms)`, `assert(cond, msg?)`, `skipTest(reason)`, and input/pixel helpers (`click`, `getPixel`, `runFrames`, ...).

See [docs/headless.md](docs/headless.md) for full documentation.

## App structure

An app is a directory containing at minimum an `index.html`:

```
myapp/
  index.html      # required
  style.css       # linked via <link rel="stylesheet">
  app.js          # loaded via <script src="...">
```

For more elaborate setups, such as multiple apps under a project root with shared `lib/` and `system/` directories, see [broworkshop](https://github.com/wlejon/broworkshop) for the layout pattern (project-level `bro.json` with `default_app`, `lib`, `system`).

## JS API reference

Every binding is documented in an annotated `*-api.js` file in [docs/](docs/) (JSDoc plus examples; load them in your editor, or use `docs/bro.d.ts` and `docs/catalog.json`), alongside the guides (`headless.md`, `settings.md`, `apps.md`, ...). `docs/reference.html` indexes them all.

## Warning

while you technically could easily wire this up to be an actual web browser, it was not built for that. this exposes a _lot_ more of your system to javascript than a browser does.

apps request capabilities one at a time in `bro.json` (files, network, processes, mic, screen, ...) and users grant them at one gate ([docs/apps.md](docs/apps.md#permissions)). that contains mistakes, not hostile code: everything shares one process and reads outside home don't prompt, so don't run untrusted internet code.

## why are there so many repos?

splitting the codebase into focused libraries makes coding agents work much better. you don't need to manage them manually: the nightly bundle ships everything prebuilt, and building from source resolves sibling libraries automatically. if you want to browse the full repo graph, [docs/ecosystem.md](docs/ecosystem.md) is the map.

## License

[MIT](LICENSE)

Third-party dependencies are under their own permissive licenses (MIT, BSD-3-Clause, zlib, Apache-2.0). See each library's LICENSE file in its respective repository or vcpkg port.
