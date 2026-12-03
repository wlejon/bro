# The bro ecosystem

Every repository in the family: what each one is for, what it builds against, and where it runs. The same list in machine-readable form is [`scripts/repos.txt`](../scripts/repos.txt), which `scripts/repo-status.sh`, `scripts/repo-status.ps1` and `tests/run_tests.sh` read. Change both together.

**Where it is going.** The goal is a cross-platform desktop environment, on Windows and Linux at least, with apps written in HTML/CSS/JS on the bro runtime. On Linux bro drives the screen itself.

All repositories are at `github.com/wlejon/<name>` under the MIT license unless noted, and each is checked out beside bro at `../<name>`.

## The layers

```
apps          broworkshop · helm (hosts helmapps) · ffmpeg-bro   (tools: broparity, FastNoise2)
                 │ run on / link (helm adds desktop libs)
runtime       bro ──────────────────────────────┐
                 │ links                        │ runs all JavaScript through
engine libs   htmlayout brokit broaudio ...     bronze ── brass
terminal libs bropty brosearch brothemes bromux brolink
desktop libs  (bro)  brodisplays brocompositor broa11y broseat brodmabuf brodbus browl brovideo broremote
              (helm) embedded in helm/libs/ + src/desktop/ (brovfs, brosys, broapps, brothumb, brocred, broportal, broclip, brompris, bropulse + JS conf/keys/decor/ime)
```

## Runtime and compiler

| Repo | Role | Depends on | Platforms |
|------|------|------------|-----------|
| [bro](https://github.com/wlejon/bro) | The app runtime: HTML/CSS/JS apps on a GPU (Vulkan 1.3) engine with 3D, physics, audio, a native terminal element and on-device AI | every engine, terminal and desktop library (except brocas), bronze, brass | Windows, Linux, macOS |
| [bronze](https://github.com/wlejon/bronze) | JavaScript compiler and shared runtime: AOT to native modules, plus in-process JIT. bro runs every app's script through it | brass | Windows x64, Linux x64, macOS arm64 |
| [brass](https://github.com/wlejon/brass) | Code-generation backend, GPU compiler, formal verification & runtime: MIR, JIT/AOT for x86-64 and AArch64, SPIR-V / PTX / MSL GPU targets, bitvector SMT solver, moving GC | none | Windows, Linux, macOS |
| [brasslua](https://github.com/wlejon/brasslua) | Lua 5.4 JIT/AOT compiler and runtime on `brass` with shared `brass::gc::Heap` and `bronze::embed` bridge (`brasslua_bronze`) | brass, bronze (optional) | Windows, Linux, macOS |
| [brokernel](https://github.com/wlejon/brokernel) | The kernel language for world code: one WGSL-like source (modules, generics, f64, grids and stencils) compiled through brass to SPIR-V for the GPU and native code for the CPU, with FastNoise2's nodes as `std::noise`; bro mounts its binding as `bro.kernel` | brass, bronze for its JS binding (FastNoise2 for its tests and bench) | Windows, Linux, macOS |

## Engine libraries (linked by bro)

Each has a JavaScript binding, `<name>_api` under its own `src/api/`, that bro mounts (bromath and htmlayout have none). Those bindings need bronze and brass beside the library.

| Repo | Role | Depends on | Platforms |
|------|------|------------|-----------|
| [bromath](https://github.com/wlejon/bromath) | Header-only math: vectors, quaternions, matrices, transforms, colour, curves, RNG/hash, spatial hash | none | Windows, Linux, macOS |
| [htmlayout](https://github.com/wlejon/htmlayout) | HTML5 parsing, CSS cascade and selectors, block/inline/flex/grid layout, hit testing | none | Windows, Linux, macOS |
| [brotable](https://github.com/wlejon/brotable) | Mutable, reactive, SIMD-JIT-compiled columnar table engine (COW snapshots, hash/range/spatial indexes, CSV/Parquet/Arrow IPC, mmap, timelines, graphs); its JS binding `brotable_api` is `bro.table`, packing columns into brokernel KernelBuffers | brass; bronze and brokernel for its JS binding | Windows, Linux, macOS |
| [brokit](https://github.com/wlejon/brokit) | Web-standard and Node-style system APIs: fetch, streams, storage, fs, crypto, child_process | bromath, broimage (codecs), bronze, brass | Windows, Linux, macOS |
| [box3d](https://github.com/wlejon/box3d) | The fork of Erin Catto's Box3D rigid-body engine (MIT, C17) bro builds: the bodies, joints and contacts under `src/dynamics` and `bro.dynamics`. No JavaScript binding of its own | none | Windows, Linux, macOS |
| [broimage](https://github.com/wlejon/broimage) | Image decode/encode, geometric and colour ops, composable typed-buffer kernels, ML preprocessing | bromath, brotensor, brokernel, bronze, brass | Windows, Linux, macOS |
| [broaudio](https://github.com/wlejon/broaudio) | Real-time audio engine: synthesis, effects, spatial mixing, MIDI, lock-free bus routing; device I/O on native PipeWire (Linux) or SDL3 | bromath, brokernel, bronze, brass | Windows, Linux, macOS |
| [bromesh](https://github.com/wlejon/bromesh) | Mesh generation, CSG, simplification, rigging, glTF/FBX/STL I/O | bromath, bronze, brass | Windows, Linux, macOS |
| [broflora](https://github.com/wlejon/broflora) | Plant ecosystem simulation emitting branch and foliage geometry | bromath, bromesh, bronze, brass | Windows, Linux, macOS |
| [brotensor](https://github.com/wlejon/brotensor) | One tensor type, device-neutral ops including training; CPU always, CUDA JIT + Vulkan on Linux/Windows, Metal on macOS | bronze, brass | Windows, Linux, macOS |
| [brogameagent](https://github.com/wlejon/brogameagent) | Game AI: navigation, steering, perception, MCTS planners, an autograd-free NN stack | bromath, brotensor (NN half), bronze, brass | Windows, Linux, macOS |
| [brolm](https://github.com/wlejon/brolm) | Text-model inference: tokenizers, CLIP/T5 encoders, LLMs from safetensors and GGUF | bromath, brotensor, broimage, bronze, brass | Windows, Linux, macOS |
| [brodiffusion](https://github.com/wlejon/brodiffusion) | Diffusion inference: text-to-image, image-to-3D, text-to-motion, terrain | bromath, brotensor, brolm, broimage, brovisionml, bronze, brass | Windows, Linux, macOS |
| [brosoundml](https://github.com/wlejon/brosoundml) | Audio-ML inference: TTS, STT, diarization, RAVE, keyword spotting, wake words | bromath, brotensor, broimage (for brolm), brolm, broaudio, bronze, brass | Windows, Linux, macOS |
| [brovisionml](https://github.com/wlejon/brovisionml) | Vision-ML inference: segmentation, depth, normals, matting, pose, ControlNet annotators | bromath, brotensor, broimage, bronze, brass | Windows, Linux, macOS |

All of them build and test on Windows, Linux and macOS.

## Terminal libraries (linked by bro)

`brolink` backs `bro-ctl` as well as `bromux` and `broremote`; `bropty` and `bromux` power `<terminal>`. Neither they nor `brolink` have a JavaScript binding or depend on bro or bronze. `brosearch` (`bro.search`) and `brothemes` (`bro.themes`) also ship `<name>_api` bindings that need bronze and brass.

| Repo | Role | Depends on | Platforms |
|------|------|------------|-----------|
| [bropty](https://github.com/wlejon/bropty) | Headless terminal: VT/xterm emulation, scrollback, reflow, inline images, Kitty keyboard protocol, PTY and ConPTY plumbing | brosearch | Windows, Linux, macOS |
| [brosearch](https://github.com/wlejon/brosearch) | Search: fzf-compatible fuzzy matching, rg-compatible file walking with gitignore rules, a linear-time Unicode regex engine for grep | bronze, brass | Windows, Linux, macOS |
| [brothemes](https://github.com/wlejon/brothemes) | Colour schemes: import/export of terminal and editor theme formats, Oklab/Oklch, WCAG and APCA contrast. bro uses it for the terminal's minimum contrast | bronze, brass | Windows, Linux, macOS |
| [bromux](https://github.com/wlejon/bromux) | Terminal multiplexer as a library: a server owns PTY sessions and their emulators, clients attach locally or over ssh. Backs persistent terminal sessions; optional in bro | bropty, brosearch, brolink, broimage (optional), bromath (optional) | Windows, Linux, macOS |
| [brolink](https://github.com/wlejon/brolink) | Local IPC and ssh transport, platform APIs only: length-prefixed framing and LE/LEB128 wire helpers, a local listener and connector with peer-credential checks (AF_UNIX on Linux and macOS, named pipes with a user-only DACL on Windows), an event loop, byte streams over local connections, a spawned child's stdio (how ssh is run) and our own, the `proxy` relay (binary-clean `--pty` mode too), runtime paths, and lanes: a session as a bundle of connections joined with a one-time CSPRNG token. The transport under bromux, broremote and bro's agent control channel (`bro-ctl`) | none | Windows, Linux, macOS |

## Desktop-environment libraries

Standalone C++20 libraries retained in `bro` for the compositor, Wayland client/DRM seat, accessibility, DMA-BUF, hardware codec, and remote session substrate. (`helm` directly embeds the app-oriented desktop libraries `brovfs`, `brosys`, `brocred`, `broapps`, `brothumb`, `broportal`, `broclip`, `brompris`, and `bropulse` under `helm/libs/` alongside the Bronze JS modules `conf`, `keys`, `decor`, and `ime`.)

| Repo | Role | Depends on | Platforms | Host / gate |
|------|------|------------|-----------|-------------|
| [brocas](https://github.com/wlejon/brocas) | Content-addressed storage: BLAKE3, FastCDC chunking, Merkle DAG manifests, a sync wire protocol | none | Windows, Linux, macOS | — |
| [brodisplays](https://github.com/wlejon/brodisplays) | Display configuration: enumeration, modes, scale, EDID, HDR, gamma and night light, hot-plug, test-then-revert | bronze, brass | Windows, macOS, Linux (X11 and Wayland) | `bro` |
| [brocompositor](https://github.com/wlejon/brocompositor) | Window management and compositing: a portable WM core, a shell over DWM on Windows, window tracking on macOS, a wlroots Wayland compositor on Linux whose output the host renders | brodisplays, bronze, brass | Windows, Linux, macOS | `bro` |
| [broa11y](https://github.com/wlejon/broa11y) | Accessibility tree with AT-SPI 2, UI Automation and NSAccessibility bridges | bronze, brass | Windows, Linux, macOS | `bro` |
| [broseat](https://github.com/wlejon/broseat) | Session and seat management: libseat / logind device access, systemd user session, XDG autostart, inhibitors | brodbus, bronze, brass | Linux | `bro` (Linux) |
| [brodmabuf](https://github.com/wlejon/brodmabuf) | GPU buffer sharing: DMA-BUF and DRM formats, GBM allocation, Vulkan external memory, DRM sync objects | none | Linux | `bro` (Linux) |
| [brodbus](https://github.com/wlejon/brodbus) | D-Bus layer: connection setup with private bus Hello, signal matching, property caching, message containers, and test fixtures | none | Linux (Windows and macOS build stubs that report unavailable) | `bro` / `helm` |
| [browl](https://github.com/wlejon/browl) | Wayland shell-protocol client: layer shell, session lock, foreign toplevels, screencopy, idle inhibit | bronze, brass | Linux | `bro` (Linux) |
| [brovideo](https://github.com/wlejon/brovideo) | Hardware video encode and decode through platform APIs only: VA-API encode and decode on Linux (H.264, HEVC, AV1; dmabuf with its acquire fence, or CPU NV12), Media Foundation encode and decode on Windows (D3D11 textures or CPU NV12; H.264, HEVC, AV1), VideoToolbox encode and decode on macOS (H.264, HEVC), the Raw codec everywhere, and a capability probe. broremote's codec layer, with no remoting concepts | brodmabuf (Linux) | Linux (VA-API), Windows (Media Foundation), macOS (VideoToolbox) | `bro` (Linux, Windows) |
| [broremote](https://github.com/wlejon/broremote) | Remote sessions: a server the host feeds composited frames (dmabuf or CPU) and drains input from, encoding through brovideo, and the viewer's session with no window (`ViewerSession`, shown by bro's `<remoteview>`; `broremote probe` for scripted checks) that reaches it locally or over ssh. Backs `bro.remote` and `helm --remote` | brovideo, brolink, bronze, brass | Linux (VA-API), Windows (Media Foundation and Raw) | `bro` (Linux, Windows) |

## Apps and tools

| Repo | Role | Depends on | Platforms |
|------|------|------------|-----------|
| [broworkshop](https://github.com/wlejon/broworkshop) | The launcher and starter apps (games, tools, demos, AI labs) that show what the engine does. Run by bro, not built against it | bro | Windows, Linux, macOS |
| [helmapps](https://github.com/wlejon/helmapps) | The helm desktop's core apps, one bro folder app each (no native code, no build step), starting with term/, the terminal over bro's `<terminal>` element | helm | Windows, Linux, macOS |
| [helm](https://github.com/wlejon/helm) | The desktop environment shell and desktop app runtime (`helm <app>`), owning the embedded desktop libs in `libs/` and Bronze JS desktop modules in `src/desktop/`. Links `libbro` | bro, brodbus | Windows, Linux, macOS |
| [ffmpeg-bro](https://github.com/wlejon/ffmpeg-bro) | A GUI for ffmpeg: in-process playback, a timeline, a filtergraph editor, exports. GPLv3: it links bro, and bro never links GPL code | bro | Windows, Linux, macOS |
| [broparity](https://github.com/wlejon/broparity) | Rendering parity between bro and Chromium: pixel and layout-tree diffs over small HTML cases ([live report](https://wlejon.github.io/broparity/)) | bro (`bro-headless`) | Windows, Linux, macOS |
| [FastNoise2](https://github.com/wlejon/FastNoise2) | The fork of Auburn's SIMD noise library (MIT): positions relative to a double origin, so a field's fine octaves hold far from zero. bro does not build it; brokernel's tests and bench check `std::noise` against it. Its default branch is `master` | none | Windows, Linux, macOS |

How dependencies resolve, how to push, and the release lock: [multi-repo-workflow.md](multi-repo-workflow.md).
