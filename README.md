# Bro

[![CI](https://github.com/wlejon/bro/actions/workflows/ci.yml/badge.svg)](https://github.com/wlejon/bro/actions/workflows/ci.yml)
[![CodeQL](https://github.com/wlejon/bro/actions/workflows/codeql.yml/badge.svg)](https://github.com/wlejon/bro/actions/workflows/codeql.yml)
[![Nightly](https://github.com/wlejon/bro/actions/workflows/nightly.yml/badge.svg)](https://github.com/wlejon/bro/actions/workflows/nightly.yml)
[![Download nightly](https://img.shields.io/github/v/release/wlejon/bro?label=download%20nightly)](https://github.com/wlejon/bro/releases/latest)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

Build native desktop apps and games in **HTML/CSS/JS** with 3D, physics, audio, and on-device GPU AI — in one native process, no Chromium, no IPC. Custom HTML/CSS layout engine (~99.8% Chromium layout parity on [broparity](https://wlejon.github.io/broparity/)), Skia, Vulkan 1.3 Core, and an in-process JS JIT/AOT compiler. Windows, Mac, and Linux.

**this is pre-alpha** — built daily with coding agents, and built *for* coding agents.

<table>
  <tr>
    <td width="50%">
      <a href="docs/showcase/clockroom.jpg"><img src="docs/showcase/clockroom.jpg" alt="Clockroom — procedural Vulkan RT-GI 3D scene in JS"></a><br>
      <b>Clockroom</b> — 100% procedural 3D scene (zero external 3D assets), Vulkan ray-traced GI, geared clocks &amp; custom <code>.bk</code> shaders (<code>bro workshop/demos/clockroom</code>)
    </td>
    <td width="50%">
      <a href="docs/showcase/voxel-world.jpg"><img src="docs/showcase/voxel-world.jpg" alt="Voxel World — sparse voxel DAG canyon + HTML/CSS telemetry panel"></a><br>
      <b>Voxel World</b> — Sparse Voxel DAG canyon (351M virtual voxels in 1.5 MB) + raymarched flora beside a native HTML/CSS HUD (<code>bro workshop/demos/voxel-world</code>)
    </td>
  </tr>
  <tr>
    <td width="50%">
      <a href="docs/showcase/caustic-atelier.jpg"><img src="docs/showcase/caustic-atelier.jpg" alt="Caustic Atelier — neural inverse-optics 3D crystal solver"></a><br>
      <b>Caustic Atelier</b> — 19 ms neural inverse-optics solver sculpting a refractive 3D crystal lens with live CSS controls (<code>bro workshop/demos/caustic-atelier</code>)
    </td>
    <td width="50%">
      <a href="docs/showcase/unit-forge.jpg"><img src="docs/showcase/unit-forge.jpg" alt="Unit Forge — local AI synthesis, SMT solver verification, MIR & 3D arena"></a><br>
      <b>Unit Forge</b> — On-device AI synthesis, in-process SMT verification, compiled MIR circuits &amp; live 3D duel (<code>bro workshop/demos/unit-forge</code>)
    </td>
  </tr>
</table>

## What can I compare it to?

Two familiar yardsticks, plus one that doesn't have a name yet:

- **Rendering parity with Chromium** (HTML/CSS). The app layer should look right.
- **Feature parity with Godot's engine** (no editor). 3D, physics, audio, the game runtime.
- **On-device generation and perception as a native engine subsystem.** Every modality the engine renders, it can also generate and understand, locally.

## Getting started

The fastest way to try `bro` is the automated **nightly bundle** (~155–210 MB all-in-one download: native runtime + `workshop/` with 125+ runnable games, 3D demos, tools & AI labs + starter templates + offline API `docs/` + `AGENTS.md`):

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

[broworkshop](https://github.com/wlejon/broworkshop) houses 125+ runnable apps built with bro — procedural 3D scenes, physics sandboxes, synths, games, shader tools, and local AI labs — and ships bundled inside every nightly download as `workshop/`.

```bash
bro ../broworkshop/bro.json               # open the full 125+ app launcher
bro ../broworkshop/demos/clockroom        # launch any single app directly
```

The launcher and starter apps live in the sibling [broworkshop](https://github.com/wlejon/broworkshop) repo: clone and reshape them for your own thing. bro is the runtime; the workshop is where the patterns are worked out.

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

**The app layer.** Write UI the way you already do: HTML5, CSS (flexbox, grid, gradients, border radius, overflow/scroll), SVG, Canvas 2D, WebGL 2.0, Web Components with Shadow DOM, Web Animations, Web Workers, Fetch, `localStorage`, `indexedDB`, Node-style `brokit` APIs (`fs`, `crypto`, `sqlite`, `child_process`, `WebSocket`), native `<terminal>` and `<appview>` elements, and real text inputs.

HarfBuzz shapes text with bidi reordering, so ligatures, cursive joining, and RTL come out right. `three.js` and jQuery just work, and your web knowledge (and your coding agent's) transfers directly.

**Beyond the web.** Reachable from the same JS, one process, no IPC:

| Reach for | to |
|---|---|
| `bro.scene` · `bro.rigging` · `bro.animation` | 3D scene graph (meshes, splats, sprites, particles, PBR lighting), skeletons/IK/autoRig, keyframe & state-machine animation |
| `scene.createTerrain` · `createTileWorld` · `bro.tiles` · `bro.voxeldag` · `bro.flora` | chunked height-field terrain, square/hex tile grids, plane/cube-sphere GPU tile caches, GPU-raymarched sparse voxel DAGs, plant ecosystem simulation |
| `bro.kernel` · `bro.table` | brokernel (one `.bk` source compiled in-process to SPIR-V and native CPU code) · off-heap SIMD-JIT columnar tables (CSV/Parquet/Arrow IPC, zero-copy `KernelBuffer` & tensor views) |
| `bro.dynamics` | deterministic rigid bodies over Box3D in worlds the caller steps: shapes, breakable joints, touches/hits, raycasts, `@cpu` kernel fields |
| `AudioContext` · `SynthGraph` · `bro.audio` · `bro.ear` | real-time audio (synthesis, effects, spatial, MIDI), procedural synth graphs, physical world acoustics, offline audio analysis |
| `bro.mesh` · `bro.ai.game` · `bro.net` | mesh generation + CSG · navmesh/steering/MCTS/NN game AI · game networking (GNS) + rollback sessions (determinism lint & state-hash desync detection) |
| `<video>` · `VideoEncoder` · `GifEncoder` · `bro.media` | WebM/VP9 playback, VP9 + hardware AV1/HDR10 + GIF encoding, media probing/peaks/thumbnails |
| `<terminal>` · `bro.terminal` · `bro.search` · `bro.themes` | GPU VT/xterm terminal element over `bropty`/`bromux`, fzf/rg search, Oklab/WCAG/APCA themes |
| `bro.window` · `bro.menu` · `bro.gizmo` · `bro.app` · `bro.permissions` · `bro.settings` · `bro.steam` | multi-window, native dialogs & menu bars, 3D gizmos, app lifecycle/grants/settings, Steamworks, plus `bro.eye`, `bro.profiler`, `bro.inbox`, `bro.displays`, `bro.compositor`, `bro.a11y`, `bro.remote`, `bro.wl`, `bro.seat` |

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

C++20 on Skia, Vulkan 1.3 (MoltenVK on macOS), SDL3, and Box3D. JavaScript compiles in process via [bronze](https://github.com/wlejon/bronze) on [brass](https://github.com/wlejon/brass) — interpreter + tiered JIT at boot, and profile-guided AOT for installed apps (`bro --install myapp`) with no external linker ([docs/apps.md](docs/apps.md)).

The core engine is one shared library, `libbro`, with optional capability packs (`flora`, `lm`, `soundml`, `vision`, `diffusion`, `net`, `remote`, `wl`) lazy-loaded as sidecar libraries (`libbro_ext_<pack>`) on Linux/macOS or linked statically on Windows ([docs/build-options.md](docs/build-options.md)). Four runtime executables sit over `libbro` — `bro` (windowed), `bro-headless` (scripting and testing), `bro-server` (dedicated headless server), and `bro-app-stub` (stamped into installed app binaries by `bro --install`) — alongside `bro-ctl` ([docs/agent-control.md](docs/agent-control.md)), `bromux`, and `bronze`. The rest lives in sibling libraries; see [docs/ecosystem.md](docs/ecosystem.md) and [docs/multi-repo-workflow.md](docs/multi-repo-workflow.md).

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

apps request capabilities one at a time in `bro.json` (files, network, processes, mic, screen, ...) and users grant them at one gate ([docs/apps.md](docs/apps.md#permissions)). that contains mistakes, not hostile code — everything shares one process and reads outside home don't prompt, so don't run untrusted internet code.

## why are there so many repos?

splitting the codebase exploration into chunks makes coding agents work better for my workflow. i'll try to keep setup reasonable but i expect the list of sibling repos will continue to grow. [docs/ecosystem.md](docs/ecosystem.md) is the map: every repo, what it's for, and how they depend on each other, including the desktop-environment libraries.

## License

[MIT](LICENSE)

Third-party dependencies are under their own permissive licenses (MIT, BSD-3-Clause, zlib, Apache-2.0). See each library's LICENSE file in its respective repository or vcpkg port.
