# Build options

Operational CMake knobs and platform subsystem availability. Quickstart: [BUILDING.md](../BUILDING.md).

Core rendering, DOM/CSS, audio, terminal, desktop-substrate, 3D scene/dynamics/game-AI, video, and base tensor/kernel/table/image subsystems always build into `libbro`. Nine optional capability packs can be selected at configure time (`BRO_PACKS`) and built either as lazy-loaded sidecar shared libraries (`BRO_SHARED_PACKS=ON`, default on Linux/macOS) or static pack archives (`BRO_SHARED_PACKS=OFF`, automatic on Windows and static embedders).

## Modular capability packs (`BRO_PACKS` / `BRO_SHARED_PACKS`)

| Pack | Libraries / namespaces | Prerequisites | Platforms |
|---|---|---|---|
| `flora` | `broflora`, `bro.flora`, `FloraWorld` | - | All |
| `lm` | `brolm`, `bro.lm`, tokenizer & LLM classes | - | All |
| `soundml` | `brosoundml`, `bro.{stt,tts,diar,rave,music,wake,kws,sense,gesture,listen}`, `bro.ear.loadClap` | `lm` | All |
| `vision` | `brovisionml`, `bro.vision`, `bro.vision.wildlife`, `__host.visionProbe` | - | All |
| `diffusion` | `brodiffusion`, `bro.diffusion`, `bro.triposplat`, `bro.motion` | `lm`, `vision` | All |
| `net` | `bro_net` (`GameNetworkingSockets`), `bro_steam`, `bro.net`, `bro.steam` | - | All |
| `remote` | `broremote`, `bro.remote`, `<remoteview>` | - | Linux & Windows |
| `wl` | `browl`, `bro.wl` | - | Linux only |

Prerequisites expand automatically (`-DBRO_PACKS="soundml"` enables `soundml;lm`; `-DBRO_PACKS="diffusion"` enables `diffusion;lm;vision`). Pass `-DBRO_PACKS=NONE` to build only the lean core engine. Disabled or missing packs expose `{ available: false }` stubs on `bro.<ns>` and never link or `dlopen` their backing libraries (for example, omitting `net` skips `GameNetworkingSockets`, `protobuf`, and `abseil`).

## Platform subsystem availability

| Subsystem / library | Namespace / feature | Availability | Notes |
|---|---|---|---|
| `broseat` | `bro.seat` | Linux only | Unavailable stub on Windows/macOS |
| `browl` | `bro.wl` | Linux only | Unavailable stub on Windows/macOS |
| `brodmabuf` | (C++ only: DMA-BUF import, KMS) | Linux only | Compiled on Linux |
| `brodbus` | (C++ only: systemd user timers) | Linux (`libsystemd` present) | Fallback stub if `libsystemd` missing |
| `brovideo` | `bro.camera`, `VideoEncoder`'s AV1 | All | |
| `broremote` | `bro.remote`, `<remoteview>`, `bro-ctl --remote` | Linux & Windows | Unavailable stub on macOS |
| `brotensor` GPU backends | `bro.gpu` / `bro.tensor` | Linux/Windows: CUDA JIT + Vulkan<br>macOS: Metal | CUDA loads `libcuda.so.1` / `nvcuda.dll` dynamically at runtime; Vulkan loads `libvulkan.so.1` / `vulkan-1.dll` dynamically at runtime |

Additional desktop extensions (`apps`, `vfs`, `thumb`, `cred`, `sys`, `portal`, `clip`, `mpris`, `pulse`, `conf`, `decor`, `keys`, `ime`) live in `helm` rather than `bro`, and expose unavailable stubs unless hosted by `helm`.

## Operational CMake options

| Option | Default | What it does |
|---|:--:|---|
| `BRO_PACKS` | `ALL` | Capability packs to fetch and build: `ALL`, `NONE`, or a semicolon-separated subset of `flora;lm;soundml;vision;diffusion;net;remote;wl`. Prerequisites expand automatically. |
| `BRO_SHARED_PACKS` | **ON** on Linux/macOS, **OFF** on Windows / `HELM_STATIC_ENGINE` | Build enabled optional packs as lazy-loaded sidecar shared libraries (`libbro_ext_<pack>.{so,dylib}`) beside `libbro`, or statically into `bro_bronze_host` when `OFF`. |
| `BRO_BUILD_EXECUTABLES` | ON top-level, **OFF** under `add_subdirectory` | Builds `bro` / `bro-headless` / `bro-server` / `bro-app-stub`. An embedder linking `bro_engine` / `libbro` with its own `main` wants the libraries, not extra executables. See [embedding.md](embedding.md). |
| `BRO_BUILD_TESTS` | ON top-level, **OFF** under `add_subdirectory` | Builds bro's own C++ tests and smoke tools (`bro_*_test`, `bro_videoinspect`, `bro_videoencodetest`, `bro_mediabackendtest`, `bro_mediaclocktest`, ...). The JS suite under `tests/` runs separately on `bro-headless`. |
| `BRO_COMPILER_CACHE` | **ON** | Compiles through `ccache` (else `sccache`) when found on `PATH` under Ninja and Makefiles. Ignored by Visual Studio generators; an explicit `-DCMAKE_CXX_COMPILER_LAUNCHER` is preserved. `ccache` uses `base_dir` set to the projects parent root so sibling build trees share hits, and the sloppiness (`pch_defines,time_macros,include_file_mtime,include_file_ctime`) that lets it cache sources compiled with a precompiled header. |
| `BRO_PCH` | **ON** (OFF under `sccache`) | Precompiles the headers that rarely change (the C++ standard library, Skia, Vulkan, htmlayout's cascade, bronze's embed API) for `bro_bronze_host` and `bro_engine` (`cmake/bro_pch.cmake`), whose sources spend most of their compile time parsing headers. On an M2 Pro at 4 jobs, an edit to `engine.h` rebuilds in 84 s rather than 109 s, and a single `.cpp` in those targets recompiles in about 1.8 s rather than 2.5 s. Headers bro edits often (`engine.h` and what it includes) stay out, since an edit to a precompiled header rebuilds the whole target. Off under `sccache`, which does not cache sources that use one. |
| `BRO_COMPILE_JOBS` | `4` (Ninja) | Bounds parallel Ninja compile jobs to prevent OOM on memory-constrained systems. |
| `BRO_LINK_JOBS` | `2` (Ninja) | Bounds parallel Ninja link jobs to prevent OOM on memory-constrained systems. |
| `BRO_DEPS_OFFLINE` | **OFF** | Reuse cached dependency commits without querying GitHub (equivalent to `FETCHCONTENT_FULLY_DISCONNECTED`). |
| `BRO_FAST_LINK` | **ON** locally, **OFF** in CI (MSVC) | MSVC Release links use `/DEBUG:FASTLINK` and `/OPT:NOREF` for fast local iteration; `OFF` builds full `/OPT:REF` pruned PDBs. Both keep `/OPT:NOICF` (bronze interns natives by code pointer) and avoid `/INCREMENTAL` (which breaks bronze stack maps). |
| `BRO_FETCH_SKIA` | **ON** | Auto-downloads Skia (`chrome/m147`) headers, source bundle, and prebuilt Release library on first configure. Set `OFF` to use manually built local Skia artifacts. |
| `BRO_SANITIZE` | `OFF` | GCC/Clang sanitizer instrumentation: `OFF`, `ASAN`, `UBSAN`, `ASAN_UBSAN`, or `TSAN`. `UBSAN`/`ASAN_UBSAN` disable `-fsanitize=vptr` for compatibility with `-fno-rtti` `glslang` and abort on UB (`-fno-sanitize-recover=undefined`). |
| `BRO_BUILD_FUZZERS` | **OFF** | Builds standalone/libFuzzer-compatible parser fuzz harnesses under `src/fuzz/` (`bro_fuzz_html_css_svg`, `bro_fuzz_json_settings`, `bro_fuzz_terminal_vt`). |

## Built-in JS PGO (`BRO_JS_HARVEST_DIR` / `BRO_JS_PROFILE_DIR`)

`src/bronze_host/CMakeLists.txt` supports two-stage profile-guided AOT for
bro's built-in JS modules (`bro_bronze_js`):

1. Configure/build with `-DBRO_JS_HARVEST_DIR=<dir>` so the compiled modules
   record inline-cache and counter harvests on exit (`writeInlineCacheHarvests()`).
2. Run representative training workloads through `bro-headless`, then reconfigure
   with `-DBRO_JS_HARVEST_DIR="" -DBRO_JS_PROFILE_DIR=<dir>` so `bronze`
   consumes those matching `.tfb` profiles via `--feedback-in`.

`scripts/harvest-builtin-js.sh` drives both stages (`--smoke-only` verifies
`bronze --emit-obj --harvest-out` on `geometry.js`).

## Skia & text shaping

Skia is core (DOM, Canvas2D, SVG, and 2D rendering depend on it);
`third_party/skia/{src,lib}` are gitignored and managed by
`third_party/skia/skia.cmake`. HarfBuzz, ICU bidi subset, and libwebp decode are
always compiled from the Skia source bundle (`third_party/skia/skia_modules.cmake`).
