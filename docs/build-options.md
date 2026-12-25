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
| `net` | `bro_net` (OpenSSL), `bro_steam`, `bro.net`, `bro.steam`, WebRTC (`RTCPeerConnection`) | - | All |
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
| `BRO_PCH` | **ON** (OFF under `sccache`) | Precompiles the headers that rarely change (the C++ standard library, Vulkan, htmlayout's cascade, bronze's embed API) for `bro_bronze_host` and `bro_engine` (`cmake/bro_pch.cmake`), whose sources spend most of their compile time parsing headers. On an M2 Pro at 4 jobs, an edit to `engine.h` rebuilds in 84 s rather than 109 s, and a single `.cpp` in those targets recompiles in about 1.8 s rather than 2.5 s. Headers bro edits often (`engine.h` and what it includes) stay out, since an edit to a precompiled header rebuilds the whole target. Off under `sccache`, which does not cache sources that use one. |
| `BRO_COMPILE_JOBS` | `4` (Ninja) | Bounds parallel Ninja compile jobs to prevent OOM on memory-constrained systems. |
| `BRO_LINK_JOBS` | `2` (Ninja) | Bounds parallel Ninja link jobs to prevent OOM on memory-constrained systems. |
| `BRO_DEPS_OFFLINE` | **OFF** | Reuse cached dependency commits without querying GitHub (equivalent to `FETCHCONTENT_FULLY_DISCONNECTED`). |
| `BRO_FAST_LINK` | **ON** locally, **OFF** in CI (MSVC) | MSVC Release links use `/DEBUG:FASTLINK` and `/OPT:NOREF` for fast local iteration; `OFF` builds full `/OPT:REF` pruned PDBs. Both keep `/OPT:NOICF` (bronze interns natives by code pointer) and avoid `/INCREMENTAL` (which breaks bronze stack maps). |
| `BRO_SANITIZE` | `OFF` | GCC/Clang sanitizer instrumentation: `OFF`, `ASAN`, `UBSAN`, `ASAN_UBSAN`, or `TSAN`. `UBSAN`/`ASAN_UBSAN` disable `-fsanitize=vptr` and abort on UB (`-fno-sanitize-recover=undefined`). |
| `BRO_BUILD_FUZZERS` | **OFF** | Builds fuzz harnesses of what reads from outside: each `src/fuzz/fuzz_<what>.cpp` is a `bro_fuzz_<what>` (HTML and CSS, images, meshes, sound, office files, PDF, fonts, CAD, WebAssembly and more; `rtc` needs the `net` pack). Each has seeds of its own and runs by itself, or takes files; with `BRO_FUZZ_LIBFUZZER` (clang) libFuzzer drives it. |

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

## 2D drawing and text

`src/gfx` draws everything in 2D (pages, Canvas2D, SVG) on the GPU or the CPU;
there is nothing to fetch or choose. HarfBuzz shapes text, built from its own
source at the commit in `cmake/bro_pins.cmake`. The bidirectional algorithm is
`src/render/bidi_levels.cpp`, over tables `scripts/gen-bidi-data.js` writes from
the Unicode Character Database.
