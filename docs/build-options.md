# Build options

Operational CMake knobs and platform subsystem availability. Quickstart: [BUILDING.md](../BUILDING.md).

All rendering, audio, terminal, desktop-substrate, service (`vcpkg`), and AI subsystems are always built into `bro`. Only OS-specific subsystems and operational build knobs remain.

## Platform subsystem availability

| Subsystem / library | Namespace / feature | Availability | Notes |
|---|---|---|---|
| `broseat` | `bro.seat` | Linux only | Unavailable stub on Windows/macOS |
| `browl` | `bro.wl` | Linux only | Unavailable stub on Windows/macOS |
| `brodmabuf` | (C++ only: DMA-BUF import, KMS) | Linux only | Compiled on Linux |
| `brodbus` | (C++ only: systemd user timers) | Linux (`libsystemd` present) | Fallback stub if `libsystemd` missing |
| `brovideo` + `broremote` | `bro.remote`, `<remoteview>`, `bro-ctl --remote` | Linux & Windows | Unavailable stub on macOS |
| `brotensor` GPU backends | `bro.gpu` / `bro.tensor` | Linux/Windows: CUDA JIT + Vulkan<br>macOS: Metal | CUDA loads `libcuda.so.1` / `nvcuda.dll` dynamically at runtime; Vulkan loads `libvulkan.so.1` / `vulkan-1.dll` dynamically at runtime |

Additional desktop extensions — `apps`, `vfs`, `thumb`, `cred`, `sys`, `portal`, `clip`, `mpris`, `pulse`, `conf`, `decor`, `keys`, `ime` — live in `helm` rather than `bro`, and expose unavailable stubs unless hosted by `helm`.

## Operational CMake options

| Option | Default | What it does |
|---|:--:|---|
| `BRO_BUILD_EXECUTABLES` | ON top-level, **OFF** under `add_subdirectory` | Builds `bro` / `bro-headless` / `bro-server` / `bro-app-stub`. An embedder linking `bro_engine` / `libbro` with its own `main` wants the libraries, not extra executables. See [embedding.md](embedding.md). |
| `BRO_BUILD_TESTS` | ON top-level, **OFF** under `add_subdirectory` | Builds bro's own C++ tests and smoke tools (`bro_*_test`, `bro_videoinspect`, `bro_videoencodetest`, `bro_mediabackendtest`, `bro_mediaclocktest`, ...). The JS suite under `tests/` runs separately on `bro-headless`. |
| `BRO_COMPILER_CACHE` | **ON** | Compiles through `ccache` (else `sccache`) when found on `PATH` under Ninja and Makefiles. Ignored by Visual Studio generators; an explicit `-DCMAKE_CXX_COMPILER_LAUNCHER` is preserved. `ccache` uses `base_dir` set to the projects parent root so sibling build trees share hits. |
| `BRO_COMPILE_JOBS` | `4` (Ninja) | Bounds parallel Ninja compile jobs to prevent OOM on memory-constrained systems. |
| `BRO_LINK_JOBS` | `2` (Ninja) | Bounds parallel Ninja link jobs to prevent OOM on memory-constrained systems. |
| `BRO_FAST_LINK` | **ON** locally, **OFF** in CI (MSVC) | MSVC Release links use `/DEBUG:FASTLINK` and skip `/OPT:REF` / `/OPT:ICF` for fast local iteration; CI/packaging builds full pruned PDBs. Not `/INCREMENTAL` (which breaks bronze module stack maps). |
| `BRO_FETCH_SKIA` | **ON** | Auto-downloads Skia (`chrome/m147`) headers, source bundle, and prebuilt Release library on first configure. Set `OFF` to use manually built local Skia artifacts. |

## Native manifest

`bro-native-manifest` prints the manifest bro's own JavaScript is compiled
against. It links only the native tables (`natives/<ns>/native_<ns>_register.cpp`
and `native_tables.cpp`, compiled with `BRO_NATIVE_TABLE_ONLY`; see
`src/bronze_host/native_table.h`) and bronze, so an engine edit does not
relink or rerun it. A new native's registration goes in its register file,
never inline in a body `.cpp`; `tests/bronze_host/run_checks.sh natives`
fails otherwise.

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
`third_party/skia/{src,include,lib}` are gitignored and managed by
`third_party/skia/skia.cmake`. HarfBuzz, ICU bidi subset, and libwebp decode are
always compiled from the Skia source bundle (`third_party/skia/skia_modules.cmake`).
