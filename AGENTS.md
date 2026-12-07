# bro — Agent Instructions

`bro` is a cross-platform C++20 HTML/CSS/JS native desktop and game runtime (Windows, Linux, macOS) built on Skia, Vulkan 1.3 Core (MoltenVK on macOS), SDL3, Box3D, HarfBuzz, and the `bronze`/`brass` JavaScript AOT/JIT compiler. Apps live in `../broworkshop/` and `../helmapps/` (`bro` is the runtime only; `helm` mounts desktop-shell extensions).

## Operating Rules & Execution Defaults
- **Wait for reactive wakeups**: Launch background tasks/subagents and wait for notifications; never poll.
- **GitHub CLI (`gh`) discipline**: Never call `gh` in a polling loop. Watch active runs with a single background `gh run watch <id> -R <owner>/<repo> --interval 60 --compact --exit-status` command, and batch multi-repo status queries into one `gh api graphql` call.
- **File size limits**: Keep all source files strictly under 1,000 lines; decompose cleanly along semantic seams (files over 2,000 lines must be decomposed).
- **Build & test concurrency defaults**: Ninja compilation is bounded by `BRO_COMPILE_JOBS` (default `4`) and `BRO_LINK_JOBS` (default `2`) to stay within physical RAM. `tests/run_tests.sh` runs serially (1 job) by default; parallel runs are opt-in (`BRO_TEST_JOBS=auto` or `BRO_TEST_PARALLEL=1`).

## Build, Run & Test
Modular capability build: core subsystems (HTML/CSS/JS, 3D scene graph, Box3D dynamics, audio, game AI, terminal, desktop substrate, video/AVIF, tensor/kernel/table/image) live in `libbro`; optional capability packs (`flora`, `lm`, `soundml`, `vision`, `diffusion`, `net`, `remote`, `wl`, `lua`) are selected via `BRO_PACKS` (default `ALL`, `NONE`, or semicolon subset) and built as lazy-loaded sidecar shared libraries (`libbro_ext_<pack>.{so,dylib}`) on Linux/macOS (`BRO_SHARED_PACKS=ON`) or static pack archives on Windows and static embedders (`BRO_SHARED_PACKS=OFF`). **vcpkg** and **Vulkan 1.3** are required. Linux-only (`bro.seat`, `bro.wl`, `brodmabuf`, `brodbus`) and Linux/Windows-only (`bro.remote`, `brovideo`) APIs select by target OS. Prebuilt Skia (`chrome/m147`) auto-downloads at configure (`-DBRO_FETCH_SKIA=OFF` disables). See [BUILDING.md](BUILDING.md) and [docs/build-options.md](docs/build-options.md).

- **Linux / macOS (Ninja, separate build dir per config):**
  ```bash
  cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build-release
  ./build-release/bro ../broworkshop/demos/dom-lab
  ```
- **Windows (Visual Studio multi-config; do not use MinGW):**
  ```bash
  cmake -B build && cmake --build build --config Release
  ./build/Release/bro.exe ../broworkshop/demos/dom-lab
  ```
- **Executables over `libbro`:** `bro` (windowed), `bro-headless` (offscreen Vulkan; pass `--no-gpu` for CPU `RasterRenderer` without Vulkan/3D), `bro-server` (dedicated headless server), `bro-app-stub` (stamped into installed app executables by `bro --install`), plus `bro-ctl`, `bromux`, and `bronze`.
- **Headless & tests:** `bro-headless <appdir> <test.js | -e "expr">` (globals: `screenshot()`, `advanceTime(ms)`, `flush()`, `sleep()`, `assert()`; see [docs/headless.md](docs/headless.md)). Run `tests/run_tests.sh` (needs bash 4+; on macOS `brew install bash`). Vulkan validation runs wherever installed; errors fail tests unless their VUID is listed in `tests/vk_validation_known.txt`.
- **Packaging:** `scripts/package-release.sh --build-dir build-release` on Linux/macOS (`--config` is Windows-only).

## Multi-Repo & Dependency Workflow
- Every ecosystem repo is listed in [docs/ecosystem.md](docs/ecosystem.md) and machine-readable [scripts/repos.txt](scripts/repos.txt), checked out beside `bro` at `../<name>`.
- **Edit siblings in `../<name>`, never under `<build>/_deps/<name>-src`.**
- **Dependencies track `main`:** There are no git submodules and no commit pins for ecosystem repos. `cmake/bro_deps.cmake` (`bro_dependency()`) resolves an existing target, else `../<name>` (or `-DFETCHCONTENT_SOURCE_DIR_<NAME>`), else GitHub `main` via `git ls-remote` (cached offline). Third-party code (`SDL`, `libjpeg-turbo`, `glslang`, `Skia`) stays pinned to exact commits in `cmake/bro_pins.cmake` / `third_party/skia/skia.cmake` / `cmake/glslang.cmake`. Push siblings before consumers (`scripts/repo-status.sh --push`). Only release tags carry `cmake/bro_lock.cmake` (`scripts/lock-deps.sh`); never commit a lock to `main`. Sync `bro_deps.cmake` across repos with `scripts/sync-deps.sh`.
- **JS API ownership:** Standalone siblings own their native code and `<name>_api` Bronze JS bindings, except C++-only libraries (`bromath`, `htmlayout`, `box3d`, `bropty`, `bromux`, `brolink`, `brovideo`, `brodmabuf`, `brodbus`), which `bro` wraps directly.

## Architecture & Key Invariants
- **Shared engine library (`libbro`):** Built from static libraries under `src/` (`src/runtime/bro_entry.h` exports the C ABI everywhere and the full C++ surface on ELF/Mach-O). All code lives under `bro::` with sub-namespaces matching `src/` directories (`a11y`, `bronze_host`, `canvas`, `compositor`, `dom`, `dynamics`, `engine`, `eye`, `layout`, `net`, `platform`, `render`, `runtime`, `scene`, `steam`, `terminal`, `tile`, `tilecache`, `util`, `video`, `webgl`).
- **Module flow:** `util → platform (SDL3/DRM/Wayland) → render → dom → terminal | video → layout (htmlayout + SVG traversal) → canvas | webgl | scene | tile | tilecache | dynamics | audio_inference | a11y | compositor → engine ↔ bronze_host (+ optional packs: flora | lm | soundml | vision | diffusion | net/steam | remote | wl | lua) | eye | ctl → runtime`. Keep SDL headers fenced inside `src/platform/` (`cmake/sdl_fence.cmake`).
- **DOM, layout & SVG:** gumbo parses into `bro::dom`; `htmlayout::css::Cascade` resolves style; `layoutTree()` lays out; `DrawTraversal` issues `bro::render::Renderer` calls (`SkiaRenderer` on GPU, `RasterRenderer` on CPU, `RecordingRenderer`). Geometry reads flush layout via `Engine::flushLayoutForRead`. SVG renders through `src/layout/svg_*` (Skia's SVG module is not built). All text shapes via HarfBuzz (`render/shaped_run.h`) + Skia UAX#9 bidi (`render/bidi.h`).
- **Vulkan frame core (`src/render`):** One shared `VulkanContext` for Skia (Ganesh-Vulkan), WebGL2 (`src/webgl/`, replayed on the WebGL thread), the 3D scene (`src/scene/vulkan/`), and `VulkanPresenter`. `VulkanQueue` owns all submissions and returns timeline tickets; never call `vkQueueWaitIdle`/`vkDeviceWaitIdle` outside teardown (or swapchain retire). Per-frame CPU writes use `VulkanFrames` arenas and `defer()`. Engine, scene, and `bro.kernel` GPU programs are brokernel (`.bk`) compiled in-process by `brass` to SPIR-V (`BRO_SCENE_SHADER_SOURCE=1` reads `.bk` from disk); only WebGL2 compiles GLSL via `glslang`.
- **HiDPI:** CSS px are window coordinates everywhere; `DeviceScale` (`engine/device_scale.h`) sizes backing surfaces while `SkiaRenderer::setDeviceScale` maps CSS commands onto them.
- **Threading:** Data plane lock-free (atomics/snapshots; never lock on RT audio threads); cold control plane may use mutex+condvar.
- **Bronze host bindings (`src/bronze_host/`):** `bro`'s namespaces live in `native_<ns>.cpp` using `bronze::embed` (`embed_bind.h`) and install via `installBroRoots` (`host_bro_root.cpp`) or lazy modules (`host_js_modules.cpp`); headless hooks go on `__host` (`host_headless_test_hooks.cpp`). Core sibling `<name>_api` libraries install **once per realm** via `packs/core_*.cpp`; the 9 optional capability packs (`flora`, `lm`, `soundml`, `vision`, `diffusion`, `net`, `remote`, `wl`, `lua`) register through `host_extensions.h/.cpp` (`packs/pack_*.cpp`, `packs/packs.cmake`) and load lazily on first JS touch (or statically when `BRO_SHARED_PACKS=OFF`). Filter enabled packs at runtime via `EngineConfig::enabledPacks`, `HeadlessHooks::enabledPacks`, or `"packs"` in `bro.json`. Use `HostClass` for branded handles and register teardown via `engine.addShutdownHook(...)` / `ev::registerRealmShutdownHook`. See [src/bronze_host/README.md](src/bronze_host/README.md).
- **Settings:** Three-layer (`engine < app < user`) persisted to `<bro.app.configDir>/bro_settings.json` (or `.bro_settings.json` beside the executable). See [docs/settings.md](docs/settings.md).

## Documentation Index
- **JS API contracts (`docs/*-api.js`, `docs/catalog.json`):** Read the matching `docs/<topic>-api.js` before using or changing any JS API; never invent shapes. After editing `docs/*-api.js`, regenerate `docs/bro.d.ts` and `docs/catalog.json` with `bronze run scripts/gen-docs-catalog.js` (CI verifies `--check`). Desktop-shell extensions (`apps`, `clip`, `conf`, `cred`, `decor`, `ime`, `keys`, `mpris`, `portal`, `pulse`, `sys`, `thumb`, `vfs`) are provided by `helm` and stubbed in standalone `bro`.
- **Guides (`docs/*.md`):** `apps.md` (manifests, permissions, `--install`, AOT), `headless.md`, `agent-control.md` (`bro-ctl`), `agent-view.md`, `agent-inbox.md`, `embedding.md`, `build-options.md`, `code-cache.md`, `compile-progress.md`, `hot-reload.md`, `inspect.md`, `projects.md`, `screen-capture.md`, `settings.md`, `system-panels.md`, `perf-ratchet.md` (`bench/ratchet.sh`), `coverage.md`, `ecosystem.md`, `multi-repo-workflow.md`.
