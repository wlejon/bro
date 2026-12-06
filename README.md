# Bro

[![CI](https://github.com/wlejon/bro/actions/workflows/ci.yml/badge.svg)](https://github.com/wlejon/bro/actions/workflows/ci.yml)
[![CodeQL](https://github.com/wlejon/bro/actions/workflows/codeql.yml/badge.svg)](https://github.com/wlejon/bro/actions/workflows/codeql.yml)
[![Nightly](https://github.com/wlejon/bro/actions/workflows/nightly.yml/badge.svg)](https://github.com/wlejon/bro/actions/workflows/nightly.yml)
[![Download nightly](https://img.shields.io/github/v/release/wlejon/bro?label=download%20nightly)](https://github.com/wlejon/bro/releases/latest)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

Build desktop apps and games in **HTML/CSS/JS** with 3D, physics, audio, and on-device AI, in one native process. Custom layout engine, Skia, and Vulkan 1.3 Core. Windows, Mac, and Linux.

** this is pre-alpha **

## What can I compare it to?

Two familiar yardsticks, plus one that doesn't have a name yet:

- **Rendering parity with Chromium** (HTML/CSS). The app layer should look right.
- **Feature parity with Godot's engine** (no editor). 3D, physics, audio, the game runtime.
- **On-device generation and perception as a native engine subsystem.** Every modality the engine renders, it can also generate and understand, locally.

## Getting started

The fastest way to try `bro` is the automated **nightly bundle** — one download includes the runtime, `workshop/` (90+ runnable games, tools & demos), starter templates, offline API `docs/`, and `AGENTS.md`:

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

[broworkshop](https://github.com/wlejon/broworkshop) houses the apps built with bro used to demonstrate the functionality.

>bro broworkshop/bro.json

![launcher](docs/launcher.png)

The launcher and a curated set of starter apps live in the sibling [broworkshop](https://github.com/wlejon/broworkshop) repo: games, tools, demos, and AI/research apps you can clone and reshape for your own thing. bro is the runtime; the workshop is where the patterns are worked out.

## Why

Coding agents build web UIs really well. While they can build native UIs, in my experience, there's a lot more debugging happening to get something working. Electron solves that, but only for what the web platform natively supports.

In bro, HTML/CSS/JS is the UI/app layer like Electron, but the rendering pipeline is ours — so we can plug in whatever we want underneath.

We expose a 3D scene graph, rigid-body dynamics, real-time audio, mesh generation and CSG, navmesh pathfinding, GNS game networking, native file dialogs, and menu bars directly to JS. Everything runs in one process with no IPC to a Chromium renderer.

None of this is new, it's just a reconfiguration that works better for coding agents.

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

**The app layer.** Write UI the way you already do: HTML5, CSS (flexbox, grid, gradients, border radius, overflow/scroll), SVG, Canvas 2D, WebGL 2.0, Web Components with Shadow DOM, Web Workers, Fetch, `localStorage`, and real text inputs.

HarfBuzz shapes text with bidi reordering, so ligatures, cursive joining, and RTL come out right. `three.js` and jQuery just work, and your web knowledge (and your coding agent's) transfers directly.

**Beyond the web.** Reachable from the same JS, one process, no IPC:

| Reach for | to |
|---|---|
| `bro.scene` | 3D scene graph: meshes, sprites, particles, PBR lighting, skinned characters |
| `scene.createTerrain` · `createTileWorld` · `bro.tiles` | chunked height-field terrain, square/hex tile grids, GPU tile caches over a plane or cube-sphere |
| `bro.kernel` | brokernel: one kernel source compiled in process to SPIR-V and native code, dispatched on the GPU or run on the CPU |
| `bro.dynamics` | rigid bodies over Box3D in worlds the caller steps: shapes, joints that break, touches and hits, raycasts |
| `AudioContext` (broaudio) | real-time audio: synthesis, effects, spatial, MIDI |
| `bro.mesh` · `bro.ai.game` · `bro.net` | mesh generation + CSG · navmesh + A* pathfinding · game networking (GNS) + rollback sessions (determinism lint & runtime state-hash desync detection) |
| `<video>` · `VideoEncoder` · `GifEncoder` | WebM/VP9 playback, and encoding RGBA frames back out to a file |
| native dialogs · menu bars · gizmos · multi-window · `bro.steam` | OS-native app chrome and Steamworks integration |

**On-device AI.** Every modality above, the engine can also **generate and perceive**, locally, on the GPU, in the frame loop. No API key, no network, runs offline. `bro.gpu` probes the live CUDA/Vulkan/Metal/CPU backend.

| Reach for | to |
|---|---|
| `bro.lm` | generate & understand **text** (local LLMs: Qwen3, Qwen3.5, Mistral) |
| `bro.diffusion` · `bro.vision` | generate **images** (U-Net/VAE, LoRA) · perceive them (SAM, depth, normals, matting, ControlNet) |
| `bro.triposplat` · `bro.motion` | generate **3D** from a single image · generate **animation** from text |
| `bro.tts` · `bro.stt` · `bro.diar` | **speak** (Kokoro, Qwen3-TTS) · **hear** (Whisper, Parakeet, Qwen3-ASR) · **separate speakers** |
| `bro.wake` · `bro.kws` · `bro.mic` · `bro.sense` · `bro.gesture` · `bro.listen` | wake words, keyword spotting, live mic, model-free acoustic sensors, gestures, concurrent streams |
| `bro.tensor` · `bro.image` · `bro.rave` | the tensor + image-kernel substrate underneath them all, plus neural audio encode/decode |

**Symbolic constraint solving & static checks.** `bronze` and `brass` include an in-process 32-bit bitvector (`int32`) SMT solver over straight-line JS functions (`bro.solve`, `bro.solveAll`, `bro.prove`, `bro.fuzz`, `bro.layout.solve`) and static kernel/rollback lint checks.

The left-hand `bro.*` names are the whole surface. Each has an annotated JSDoc reference in [`docs/`](docs/) (read the `.js` files, not the source).

**For development.** Headless mode runs the full GPU/font/WebGL pipeline without a window, driven by JS with virtual time for deterministic tests ([docs/headless.md](docs/headless.md)). Line coverage via OpenCppCoverage runs via `pwsh scripts/coverage.ps1` in any repo ([docs/coverage.md](docs/coverage.md)).

## Architecture

C++20 on Skia, Vulkan 1.3 (MoltenVK on macOS), SDL3, and Box3D. JavaScript compiles in process via [bronze](https://github.com/wlejon/bronze) on [brass](https://github.com/wlejon/brass) — interpreter + tiered JIT at boot, and profile-guided AOT for installed apps (`bro --install myapp`) with no external linker ([docs/apps.md](docs/apps.md)).

The engine is one shared library, `libbro`, under three executables: `bro` (windowed), `bro-headless` (scripting and testing), and `bro-server` (dedicated game server, no window or renderer). The rest lives in sibling libraries; see [docs/ecosystem.md](docs/ecosystem.md) and [docs/multi-repo-workflow.md](docs/multi-repo-workflow.md).

## Building

See [BUILDING.md](BUILDING.md) for prerequisites, Skia setup, and build commands across Windows, Linux, and macOS, and [docs/build-options.md](docs/build-options.md) for build options and platform-specific subsystems.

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

Headless globals: `screenshot(path)`, `advanceTime(ms)`, `flush()`, `sleep(ms)`, `assert(cond, msg?)`.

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

Every binding is documented in an annotated `.js` file in [docs/](docs/) (JSDoc plus examples; load them in your editor), alongside the guides (`headless.md`, `settings.md`, `apps.md`, ...). `docs/reference.html` indexes them all.

## Warning

while you technically could easily wire this up to be an actual web browser, it was not built for that. this exposes a _lot_ more of your system to javascript than a browser does.

apps request capabilities one at a time in `bro.json` (files, network, processes, mic, screen, ...) and users grant them at one gate ([docs/apps.md](docs/apps.md#permissions)). that contains mistakes, not hostile code — everything shares one process and reads outside home don't prompt, so don't run untrusted internet code.

## why are there so many repos?

splitting the codebase exploration into chunks makes coding agents work better for my workflow. i'll try to keep setup reasonable but i expect the list of sibling repos will continue to grow. [docs/ecosystem.md](docs/ecosystem.md) is the map: every repo, what it's for, and how they depend on each other, including the desktop-environment libraries.

## License

[MIT](LICENSE)

Third-party dependencies are under their own permissive licenses (MIT, BSD-3-Clause, zlib, Apache-2.0). See each library's LICENSE file in `third_party/` or its respective repository.
