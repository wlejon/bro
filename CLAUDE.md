# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Build Commands

**Apps live in `../broworkshop/`** (launcher + starter apps: `games/`, `tools/`, `demos/`, `ai/`). bro is the runtime only; run any app by passing its directory to `bro` or `bro-headless`. Naked `bro` opens the project manager (`system/projects/`); new projects seed from `system/skeletons/<name>/`; registry persists in the OS user-data dir. See [docs/projects.md](docs/projects.md). A folder with `bro.json` + a page is a desktop app (helm's core apps are folders in `../helmapps/`): manifest identity/single-instance/permissions, `bro.app`, and `bro --install` (desktop entries) are in [docs/apps.md](docs/apps.md); app capabilities go into bro, never into the app.

**Unified build:** always builds the full runtime (HTML/CSS/JS, 3D scene graph, dynamics, audio, game-AI, terminal, desktop substrate, net/video/AVIF/Steam, and the AI tower with CUDA + Vulkan JIT on Linux/Windows and Metal on macOS). **vcpkg is required.** Linux-only APIs (`bro.seat`, `bro.wl`, `brodmabuf`, `brodbus`) and Linux/Windows-only APIs (`bro.remote`, `brovideo`) select by target OS rather than feature flags. See [BUILDING.md](BUILDING.md), [docs/build-options.md](docs/build-options.md).

Windows (VS multi-config generator; do not use MinGW, and use one build dir picking the config at build time):
```bash
cmake -B build
cmake --build build --config Release        # or Debug
./build/Release/bro.exe ../broworkshop/demos/dom-lab    # bro-headless.exe alongside
```

Linux/macOS (Ninja, single-config, so use a separate build dir per config):
```bash
cmake -B build-release -DCMAKE_BUILD_TYPE=Release && cmake --build build-release
./build-release/bro ../broworkshop/demos/dom-lab
```
`scripts/package-release.sh` on Linux/macOS needs `--build-dir build-release` (its `--config` default is the Windows-style selector, a no-op for Ninja).

Headless: `bro-headless <appdir> test.js` or `bro-headless <appdir> -e "expr"`; the script is compiled in-process by bronze and run against the engine. There is no REPL. A Vulkan device is required (headless included); there is no CPU rendering mode. No submodules: configure uses `../<name>` when it exists, else fetches the dependency (wlejon repos at main's head, third-party code at its pinned commit; see below).

**Skia is pre-built.** Headers + Release lib auto-download at configure on Windows/Linux/arm64-macOS, pinned to one Skia commit (`chrome/m147`) so the lib always matches the headers; `-DBRO_FETCH_SKIA=OFF` disables. Hand-build only for Intel macOS, a Windows Debug lib, or a version change: `third_party/skia/build_skia_{linux,mac}.sh` / `build_skia_windows.ps1`, lib into `third_party/skia/lib/{Debug,Release}/`.

macOS: `tests/run_tests.sh` needs bash 4+ (`brew install bash`); system bash is 3.2.

## Architecture

Lightweight app runtime: HTML/CSS apps, GPU-accelerated. C++20 under `src/`. Stack: brokit + htmlayout + broaudio + bromesh + Box3D + Skia + SDL3 + Vulkan 1.3 Core (dynamic rendering, timeline semaphores). Vulkan is the only graphics API (MoltenVK on macOS): Skia (Ganesh-Vulkan), WebGL2 and the 3D scene all render on one device, every GPU program of the engine and its apps is brokernel (`.bk`) compiled in process by brass to SPIR-V (scene shaders and hooks, the presenter, `bro.kernel`; only WebGL2, for web content, compiles GLSL with glslang), and headless renders offscreen with no X server.

The engine is one shared library, `libbro` (`src/runtime/`; C entry points in `runtime/bro_entry.h`, the full C++ surface exported on ELF/Mach-O, only the C functions on Windows), so every bro process maps one copy of its code; each installed app gets its own executable stamped from `bro-app-stub` (`engine/app_exe.h`, docs/apps.md "The app's executable", BUILDING.md "The engine library"). Three stock executables over it, one `Engine` (via `EngineConfig.displayMode`): `bro` (windowed), `bro-headless` (the same Vulkan pipeline, offscreen), and `bro-server` (`bro-server <appdir>`, a dedicated game server running with `bro.net`/`bro.dynamics`/`bro.mesh`, no window or renderer). Headless functions: `screenshot()`, `advanceTime(ms)` (virtual time, for deterministic tests), `flush()`, `sleep()`, `assert()`; all standard DOM APIs work. Full reference: [docs/headless.md](docs/headless.md).

Module layering (each names only layers left of it):
```
util → platform (SDL3, event loop) → render (Renderer iface) → dom (tree, cascade hookup, CSS transitions/animations, Web Animations) → terminal | video → layout (htmlayout adapters, DrawTraversal) → canvas | webgl | scene | tile | tilecache | dynamics | audio_inference | a11y | compositor | net | steam → engine (main loop) → eye → bronze_host | ctl → runtime (libbro + the bro / bro-headless / bro-server / bro-app-stub mains)
```
SVG has one renderer: `src/layout/svg_*`, a traversal emitting `Renderer` primitives with cascaded SVG paint (text through the HarfBuzz path, textPath, masks, clipPath, patterns, markers, `<use>`/`<symbol>`, `<image>`, and filter graphs as Skia image filters via `Renderer::saveLayerWithSvgFilter`), so SVG children have real `getBoundingClientRect` geometry. `<img src="*.svg">` and CSS SVG images parse into a detached `bro::dom` document and paint through the same traversal (`layout/svg_image.h`); render's rasterizer for SVG pixels (`render/svg_image.h`, createImageBitmap / `bro.image`) calls it through a painter hook layout installs at engine startup. Skia's SVG module is not built.

`src/bronze_host/` exposes the engine to the [bronze](https://github.com/wlejon/bronze) JavaScript runtime and AOT compiler (backed by [brass](https://github.com/wlejon/brass)). A folder app's `<script>` tags are compiled in process by bronze at boot; an installed app's page scripts and file-based Worker scripts are compiled ahead of time, by the engine, on what its first run did (`bronze_host/app_aot.h`, docs/apps.md "Ahead-of-time scripts"). `bro-server`'s script is compiled and built ahead of time the same way. bronze and brass resolve like every sibling: `../bronze` / `../brass` first, else the head of main fetched at configure. bro's own namespaces (scene, dynamics, net, time, window, settings, ...) are one `native_<ns>.cpp` each (split into `native_<ns>_*.cpp` helpers when large), bound straight onto `bro.<ns>` with bronze's `embed/embed_bind.h` (`bindNamespace(...).fn<&f>(...).prop<&get, &set>(...)`, `bindClass<T>()`; codecs deduced from the C++ signature, `rawFn`/`rawProp`/`rawMethod` for dynamic shapes), their `install<Ns>Api` declared in `host_bro_namespaces.h` and called from `installBroRoots` (`host_bro_root.cpp`), or, for the namespaces installed on first touch (scene, net, terrain, tile world, animation), from their module in `host_js_modules.cpp`; headless-only test hooks go on `__host` (`host_headless_test_hooks.cpp`). Every sibling library's JS API is the sibling's own `<name>_api` library, linked in `src/bronze_host/CMakeLists.txt` and installed once per realm by `installSiblingApis` (`host_sibling_apis.cpp`) — never call a sibling `install*()` anywhere else. Canonical `<sibling>_api` bindings use `bronze::embed::HostClass` / `ObjectBuilder` / `ArrayBuilder` (`embed/embed_host_class.h`, `embed/embed_object_builder.h`; each sibling's `src/api/host_class.h` only aliases them): every handle made via `HostClass::make` / `createInstance` carries its class's brand in the handle itself and gets exactly one destructor call (two handles on one pointer are two owners), verified by `unwrap()` / `isInstance()` across `inherit(base)` lineages (`base_`); a HostClass's constructor and prototype are per realm (installed into the current realm, dropped by `embed::addRealmDestroyHook` when it is destroyed), as are host globals, while the builtin intrinsics are shared and frozen by bronze on every thread before the first script (bronze `runtime/lockdown.h`); and async/callback state owned by a sibling is torn down via `shutdown<Name>Async()` hooks registered with `engine.addShutdownHook(...)` (and `ev::registerRealmShutdownHook` when per-realm `ev::Persistent` slots must release on realm teardown). See `src/bronze_host/README.md` and `tests/bronze_host/README.md`.

Key patterns:
- **Pipeline:** gumbo parses into a `bro::dom` tree; `htmlayout::css::Cascade` resolves style, `layoutTree()` lays out, `DrawTraversal` issues Skia calls. Mutations `markDirty()`; the loop re-layouts only when dirty. A geometry read lays the document out first — `Engine::flushLayoutForRead` — so an element appended and measured in one turn measures correctly rather than reporting the box it does not have yet. The flush re-arms the *paint* half of the dirty flag, because the frame still has to draw what was measured; `Document::layoutIsCurrent()` keeps a run of reads to one pass.
- **GPU rendering & presentation (Vulkan):** `VulkanContext` (device, queue), `VulkanSwapchain` (windowed) and `VulkanPresenter`, which composites every layer of a frame (UI, iframes, 2D canvases, WebGL, 3D scene) by sampling each layer's `VkImage` in place, placed/clipped by the typed layer handles `DrawTraversal` records. Skia draws on the GPU through `SkiaGpu` (Ganesh on the shared device, submissions routed through `VulkanQueue`). The 3D scene is a pass graph under `src/scene/vulkan/` (by area: `frame/`, `draw/`, `world/`, `lighting/`, `shadow/`, `post/`, and `shaders/` by area too, with `common/` for shared modules such as `wind.bk`; the node types' CPU halves are `src/scene/nodes/`, the world model `src/scene/world/`); WebGL2 is `src/webgl/` (`WebGLVkContext`); WebGL calls are encoded into a per-context command ring on the JS thread and replayed by the engine's WebGL thread, which owns the Vulkan backend (`src/webgl/client/`). Scene shaders (`src/scene/vulkan/shaders/**/*.bk`) and custom node/volume hooks are brokernel modules compiled to SPIR-V in process by brass (`BRO_SCENE_SHADER_SOURCE=1` reads `.bk` files from the source tree; `BRO_KERNEL_SPIRV_DUMP=<dir>` dumps compiled stage SPIR-V); the presenter's and frame-damage shaders are brokernel too (`src/render/shaders/*.bk`, `render/kernel_shader.h`); WebGL2's shaders alone are GLSL, compiled with glslang (`webgl/glsl_compiler.h`); pipelines persist in a `VkPipelineCache` under the user cache dir.
- **GPU frame core (`src/render`):** `VulkanQueue` is the single owner of the graphics/present queue — every `vkQueueSubmit`/`vkQueuePresentKHR` goes through it, each submission returns a timeline *ticket*, and waits are on tickets (never `vkQueueWaitIdle`/`vkDeviceWaitIdle` outside teardown, save the present-queue idle wait when a swapchain is retired on resize/recreate: with no present fence it is the only sign its present semaphores are free). `VulkanFrames` is the frames-in-flight ring (`context.frames()`): per-slot command buffers, upload arena, descriptor arena, `defer()` for destroying resources once the GPU is done, and frame-end hooks that submit work a consumer keeps open across calls; the engine calls `beginGpuFrame()` once per frame. The 3D scene and WebGL are built on it: anything the CPU writes per render (uniforms, instance data, descriptor sets) comes from the frame's arenas, uploads are copies recorded in the command stream (the scene's upload stream, WebGL's one command buffer), and only readbacks and client waits block — on their own ticket. `vulkan_util.h` has barrier/memory-type helpers; `pixel_convert.h` the RGBA/BGRA copies. Tests run with validation on where the layer exists, and an error fails the test unless its VUID is in `tests/vk_validation_known.txt`.
- **HiDPI:** CSS px are window coordinates everywhere (layout, hit testing, events). `DeviceScale` (`engine/device_scale.h`) carries the render scale (the window's pixel density: 2 on Retina, the display scale on Windows, where `SdlWindow` turns SDL's pixel window coordinates into CSS px, 1 on X11; `BRO_WINDOWS_DPI_SCALE=0` keeps Windows at 1) that sizes layer surfaces, the compositor framebuffer and 3D scene targets, while `SkiaRenderer::setDeviceScale` maps CSS-space commands onto them; `devicePixelRatio` / `@media (resolution)` follow it on Apple, Windows and in headless (`setDeviceScaleFactor`). Canvas/WebGL backing stays `canvas.width`.
- **Threading policy: data plane lock-free, control plane may lock.** Per-frame handoffs and RT-audio rings use atomics/snapshots, never a lock on an RT audio thread. Cold control paths (service command queues, canvas sync RPC) use mutex+condvar.
- **Renderer abstraction:** `bro::render::Renderer` is a CSS-shaped 2D interface implemented by `SkiaRenderer` (GPU surfaces), `RasterRenderer` (pure CPU: `bro-server` and layout-thread text metrics), and `RecordingRenderer`. Native font backends (DirectWrite on Windows, FreeType+fontconfig elsewhere). The 3D scene, WebGL, and compositing bypass it.
- **Text shaping:** all text goes through HarfBuzz behind a byte-domain `ShapedRun` (`render/shaped_run.h`), recorded as an `SkTextBlob`; bidi levels resolve via Skia's UAX#9 subset (`render/bidi.h`) and runs reorder into visual order. The shaper's cluster map is what answers htmlayout's caret/selection queries, so carets snap to clusters. HarfBuzz and the ICU bidi subset compile from the Skia source bundle (`third_party/skia/skia_modules.cmake`): there is one text path.
- **Events:** SDL feeds `EventLoop`, which calls `Engine::handle*`, which runs `hitTest()` and then `dom::dispatchEvent()`: full three-phase dispatch with shadow retargeting.
- **Settings:** three-layer (engine < app < user), persisted to `<bro.app.configDir>/bro_settings.json` for an app with an id, else `.bro_settings.json` beside the executable. See [docs/settings.md](docs/settings.md).

## Third-party dependencies (third_party/)

Every repo in the ecosystem (these, the desktop substrate libraries, the apps) is indexed in [docs/ecosystem.md](docs/ecosystem.md); `scripts/repos.txt` is the machine-readable list tooling reads. There are no git submodules anywhere: every repo with dependencies carries the identical `cmake/bro_deps.cmake`, whose `bro_dependency(<name> ...)` resolves an existing target, else `../<name>` (or `-DFETCHCONTENT_SOURCE_DIR_<NAME>`), else a GitHub tarball: wlejon repos track main (heads read with `git ls-remote` at every configure, all at once; offline reuses the last resolved commit), third-party code is pinned with `REF <sha>`. bro declares every one of these up front in `cmake/bro_pins.cmake`; Skia (`third_party/skia/skia.cmake`) and glslang (`cmake/glslang.cmake`) are pinned downloads of their own. There are no pins to bump: push siblings first, then bro. A release tag carries `cmake/bro_lock.cmake` (`scripts/lock-deps.sh`; never on main); `scripts/sync-deps.sh` copies `bro_deps.cmake` to every repo ([docs/multi-repo-workflow.md](docs/multi-repo-workflow.md)). ML siblings depend on brotensor (plus broimage for preprocessing). Every bro-* library below except `bromath`, `htmlayout`, `bropty`, `bromux`, `brolink`, `brovideo`, `brodmabuf` and `brodbus` also builds `<name>_api` from its `src/api/` (public header `include/<name>/api.h`; brokit and broflora differ), its bronze JS binding; those siblings depend on bronze + brass like any other dependency.

| Library | Target | What |
|---------|--------|------|
| bromath | `bromath` | header-only math: Vec/Quat/Mat, Color, AABB, easing |
| brokit | `brokit` | web/system APIs: fetch, streams, storage, fs, crypto, child_process |
| htmlayout | `htmlayout` | HTML5 parsing (gumbo), CSS cascade/selectors, layout |
| broaudio | `broaudio` | real-time audio engine (synthesis, effects, spatial, MIDI) |
| bromesh | `bromesh` | mesh generation/manipulation/analysis/IO |
| broflora | `broflora` | ecosystem simulation (plants, foliage, blooms) |
| brotensor | `brotensor` | unified Tensor + device-neutral ops including the full training surface; CPU always, CUDA JIT + Vulkan on Linux/Windows, Metal on macOS |
| brogameagent | `brogameagent` | game AI: navmesh, pathfinding, steering, perception |
| brolm | `brolm` | text-model inference: tokenizers, CLIP/T5 encoders, LLMs |
| brodiffusion | `brodiffusion` | diffusion text-to-image: U-Net/VAE, schedulers, LoRA |
| broimage | `broimage::broimage` | image decode/encode + CPU kernels + ML preprocessing (no WebGL; `bro.image.gpu` is bro-side JS) |
| brosoundml | `brosoundml` | audio-ML inference: TTS/STT/diarization/codec/wake |
| brovisionml | `brovisionml::brovisionml` | vision-ML inference: SAM, depth, normals, matting, ControlNet annotators |
| bropty | `bropty` | VT emulator + PTY/ConPTY behind `<terminal>` (`src/terminal/`) |
| brosearch | `brosearch` | fzf fuzzy matching, rg file walking, and linear-time regex grep (`bro.search`, plus bropty's scrollback search) |
| brothemes | `brothemes` | colour schemes + Oklab/Oklch + WCAG/APCA contrast (`bro.themes`, plus the terminal's minimum contrast) |
| bromux | `bromux` | terminal multiplexer: the server behind persistent `<terminal>` sessions |
| brolink | `brolink` | local IPC and ssh transport backing `bro-ctl` (`src/platform/control_socket.cpp`, `src/ctl/`), `bromux` and `broremote` |
| brovideo | `brovideo` | hardware video encode/decode (Linux VA-API, Windows Media Foundation, Raw) behind `broremote` and `VideoEncoder`'s `codec: 'av1'` (Linux/Windows) |
| broremote | `broremote` | remote sessions behind `bro.remote` and `<remoteview>`: frames to a viewer (VA-API / Media Foundation / Raw), its input back (Linux/Windows) |
| broseat · brodisplays · brocompositor · browl · broa11y · brodmabuf · brodbus | `<name>` / `<name>_api` | desktop substrate libraries built with bro (`bro.seat`, `bro.displays`, `bro.compositor`, `bro.wl`, `bro.a11y`; `broseat`/`browl`/`brodmabuf`/`brodbus` are Linux-only; additional desktop extensions such as `conf`/`apps`/`vfs`/`sys`/`clip` live in `helm`) |
| brotable | `brotable::brotable` / `brotable_api` | reactive SIMD-JIT columnar tables (COW snapshots, hash/range/spatial indexes, timeline, graph, CSV/Parquet/Arrow IPC); `brotable_api` is `bro.table`, packing chunks into brokernel `KernelBuffer`s; bro adds its tensor members (`bronze_host/host_table_tensor.cpp`) |
| brass | `brass` | JIT / AOT native code generator backend for bronze |
| brasslua | `brasslua::bronze` | Lua 5.4 on brass, sharing bronze's heap and realm: a page's `<script type="text/lua">` and `.lua` scripts (docs/apps.md "How a page loads") |
| brokernel | `brokernel` / `brokernel_api` | the kernel language for world code: one source through brass to SPIR-V and native code (`bro.kernel`) |
| bronze | `bronze` / `bronze-cli` / `bronze::runtime_shared` | JavaScript compiler + shared runtime (mandatory) |
| Box3D | `box3d` | wlejon's fork of Erin Catto's rigid-body engine, tracked like a sibling: the bodies and joints under `src/dynamics` (`bro.dynamics`) |
| SDL3 | `SDL3::SDL3` | windowing, input (static) |
| Skia | `skia` (imported) | pre-built 2D rasterization |
| Vulkan SDK | `Vulkan::Vulkan` | Vulkan 1.3 Core graphics & compute loader |
| stb_image / libjpeg-turbo | `stb_image` / `turbojpeg-static` | image IO / JPEG codec |

## JS API Documentation (docs/)

Annotated `.js` files with JSDoc + examples. Read the file before using or changing an API; don't invent shapes from this table. ML namespaces (`bro.lm/stt/tts/diar/rave/vision/diffusion/tensor/triposplat/motion`) are GPU-by-default (Vulkan, CUDA or Metal); gate big loads on `bro.gpu`.

| File | Surface |
|------|---------|
| `audio-api.js` | `AudioContext` Web-Audio half: nodes, params, buffers, listener, decoding, `getUserMedia`; how it maps onto broaudio; `OfflineAudioContext` (a real node graph rendered to a buffer, suspend/resume, ConstantSource/IIRFilter) |
| `audio-engine-api.js` | `AudioContext` engine half: clips, playbacks, streams, voices, buses + effects, presets; VoiceAllocator, ModMatrix, MidiInput, Sequence |
| `audio-synth-graph-api.js` | `SynthGraph`: procedural voices from a plain-object graph (osc/FM/noise/filter/env/sweep/shaper/resonator/comb/layers), seeded per-trigger jitter, `render()` offline to an AudioBuffer bit-identical to live, `ctx.playSynth` / `releaseSynth`; JIT kernel per shape |
| `ear-api.js` | `bro.ear`: judge a finished clip offline, deterministic: `measure` (timing, LUFS, centroid/flatness, tonality, ringing partials), `compare` to a reference, labelled `spectrogram` images/PNGs; `loadClap` prompt scorer in ML builds |
| `eye-api.js` | `bro.eye`: deterministic visual, DOM, and 3D spatial critic (`measure`, `compose`, `form`, `compare`, `audit`, `scene`, `visualize`, `fit`) grounded in Oklab/WCAG/APCA, saliency/Notan/rails/differential-geometry, 2D FFT tiling, banding, Vulkan depth/BVH geometry, and CMA-ES optimization |
| `mesh-api.js` | `bro.mesh`: the `Mesh` container, primitives, CSG, simplify/subdivide/smooth, analysis |
| `mesh-bvh-api.js` | `MeshBVH` (ray / closest-point queries over a mesh snapshot) and `ProgressiveMesh` (edge-collapse LOD) |
| `mesh-io-api.js` | `bro.mesh` IO half: loaders/savers, Draco, splat clouds, isosurface + voxel statics, `PolyMesh`, `SDFGraph` |
| `mesh-plants-api.js` | `bro.mesh` procedural half: sweeps, leaf/flower cards, branch trees, scattering, `CapsuleField`, `LSystem` |
| `rigging-api.js` | `bro.rigging`: skins, skeletons, poses, clips, IK, `Rig.autoRig`, glTF rigged assets |
| `flora-api.js` | `bro.flora` ecosystem sim: prototypes, step, mesh/foliage/bloom emit, the vegetation records bro.scene sways |
| `math-api.js` | `bro.math`, bromath types in JS (`SpatialHash3D`) |
| `kernel-api.js` | `bro.kernel`: brokernel source compiled (`compile(source, {file, modules})`, no disk reads), point kernels `eval`ed and grid kernels `run` over typed arrays on the CPU, `dispatch`ed over `KernelBuffer`s (`createBuffer`, `read`/`write`) on the engine's GPU (`render::VulkanCompute`, the graphics stream), or beside the frames on the async compute queue in a `background(fn)` job (`job.done`); a canvas's `getContext('kernel')` shows a KernelBuffer's pixels (`present(buffer, {format})`, its own layer, no readback); stores bounded (outside reads zero, writes nothing; a store accessed at the cells must cover the grid); `kernel.prove(opts)` (brass's value prover over the GPU build of any kernel or stage: each NaN / infinity / division-by-zero / float-to-int site proven, a checked counterexample, or unknown, inputs bounded by name; `brokernel-check --prove` over .bk files) |
| `tiles-api.js` | `bro.tiles.createCache`: GPU tile caches over a plane or cube-sphere quadtree forest (`tilecache::TileTree`): error-driven selection within a capacity, `produce(tile)` fills a tile's `KernelBuffer` views after its parent (refine from `tile.parent`), LRU eviction, a seamless draw set + GPU `drawList`, `layer(name)` pools bindable with `setShaderBuffer`, a GPU `lookup` that `bro.tiles.module` (tiles.bk) reads to find and filter the finest ready tile at any point, from a kernel or a hook |
| `table-api.js` | `bro.table`: off-heap 4096-row chunked columnar store (`Table`, `TableSnapshot`), zero-copy `TypedArray` chunk views (`chunkColumnView`), Worker `postMessage` O(1) snapshot sharing, hash/range/spatial indexes, `brass`-JIT compiled builder-object query/join/aggregate/update engine, reactive queries, window functions, streaming ingest + ring-buffer tables, CSV/Parquet/Arrow IPC/mmap, tick timelines (scrub, diff), CSR graphs (BFS, paths, components, dominators), dirty-chunk packing into `KernelBuffer`s |
| `image-api.js` | `bro.image` typed-array kernels (CPU, broimage): decode/EXIF, encode/KTX2, geometry, color, preproc, presets |
| `image-gpu-api.js` | `bro.image.gpu.*` brokernel kernels on a 'kernel' canvas (bro-side JS): `colormap`, `fbm2D`, ranging, `viewRect` |
| `imagebitmap-api.js` | `ImageBitmap` / `createImageBitmap`: drawImage + texImage2D source, Blob decode, Worker transfer |
| `file-api.js` | `Blob`/`File`, `FileReader`, `URL.createObjectURL` (resolves in `<img>` and `fetch`), dropped-file `dataTransfer` |
| `clipboard-api.js` | `navigator.clipboard` readText/writeText/read/write + `ClipboardItem` (text/plain, image/png; text + image in one write), what other apps see per platform (Windows PNG + CF_DIB/CF_DIBV5), pasted images as `clipboardData.files`, headless's in-process clipboard |
| `abort-api.js` | `AbortController` & `AbortSignal` (`timeout`, `any`, `abort`): cancellation primitives for `fetch`, streams, and async tasks |
| `canvas-api.js` | `HTMLCanvasElement` & `CanvasRenderingContext2D`, `CanvasGradient`, `CanvasPattern`, `ImageData`, `Path2D` |
| `webgl2-api.js` | `WebGL2RenderingContext`: OpenGL ES 3.0 hardware-accelerated rendering over Vulkan |
| `custom_elements-api.js` | `customElements` & `HTMLElement`: Web Components custom element registry, lifecycle callbacks, and DOM upgrading; shadow roots as event targets and `slotchange` |
| `cssom-api.js` | CSSOM: `document.styleSheets`, `element.sheet`, `CSSStyleSheet` (insertRule/deleteRule/disabled, constructable `replaceSync` + `adoptedStyleSheets` on documents and shadow roots), the `CSSRule` family; every change restyles |
| `geometry-api.js` | `DOMRect`/`DOMRectList`, `DOMPoint`, `DOMMatrix` (2D/3D, CSS transform strings, every op + `*Self`; `WebKitCSSMatrix`), `DOMQuad`; canvas `getTransform`/`setTransform(matrix)`; SVG `getBBox`/`getCTM`/`getScreenCTM`, `transform.baseVal`, `createSVGPoint`/`SVGMatrix`, Chromium's values |
| `domparser-api.js` | `DOMParser`: HTML / SVG string parsing into a detached DOM `Document` tree |
| `events-api.js` | `Event`, `CustomEvent`, `UIEvent`, `MouseEvent`, `PointerEvent`, `TouchEvent`, `GestureEvent`: DOM event dispatch |
| `intl-api.js` | `Intl` (ECMA-402): `NumberFormat`, `DateTimeFormat`, `PluralRules`, `Collator`, `ListFormat`, `RelativeTimeFormat`, `DisplayNames`, `Locale` |
| `text-api.js` | `bro.text`: render-layer text shaping (`shape`, `byteOffsetToX`, `xToByteOffset`, `clusterRange`, `cacheStats`) and UAX #9 bidi diagnostics |
| `scene-api.js` | `bro.scene`: `SceneGraph` + `SceneNode` core: hierarchy, transforms, cameras, render settings, raycast/project, capture, `attachTo`, wind, the settle state (`pendingWork`) |
| `scene-nodes-api.js` | `bro.scene` node types: create* options (mesh/skinned/instanced, splats, shapes, sprites, HTML, lights, particles, decals, probes), per-type SceneNode members (shaders, LOD, instances, skeletal playback) |
| `vegetation-api.js` | `bro.scene` vegetation records and their wind sway (`setVegetation`) |
| `animation-api.js` | `scene.createAnimationPlayer()`: data-driven keyframe clips for node properties, plus skeletal blend spaces, layered blending, and an authored state machine |
| `lighting-api.js` | PBR lighting: materials, tonemap, ambient, shadows (sun, spot and point penumbrae), bounce light |
| `net-api.js` | `bro.net`: game networking (host/connect/send) via GNS |
| `net-sync-api.js` | `bro.net.sync`: high-level replication + RPCs (pure JS module, host-star) |
| `server-api.js` | `bro.server`: dedicated game server and worker host runtime control (`tickrate`, `uptime`, `stop`) |
| `steam-api.js` | `bro.steam`: Steamworks integration (identity, overlay, friends, rich presence, lobbies, voice chat) |
| `gamepad-api.js` | Gamepad API: W3C snapshots, rumble, settings action bindings, headless injection |
| `pointer-api.js` | Pointer + Touch Events: capture, compat mouse synthesis, headless touch injection |
| `web-animations-api.js` | `element.animate()`, a WAAPI subset on the CSS-transition interpolator |
| `matchmedia-api.js` | `window.matchMedia()`: MediaQueryList, live matches + change events, per-realm |
| `window-api.js` | `bro.window`: borderless, always-on-top, size limits, position, minimize/maximize/restore, displays; plus `window.screen`, `window.open`, `navigator.getBattery` |
| `wake-api.js` | `bro.wake`: streaming wake-word detection |
| `kws-api.js` | `bro.kws`: open-vocabulary streaming keyword spotting |
| `mic-api.js` | `bro.mic`: live mic chunks, peak/RMS, resample + AGC |
| `sense-api.js` | `bro.sense`: model-free acoustic sensors (VAD/onset/tonality), poll-only |
| `gesture-api.js` | `bro.gesture`: non-speech gesture matching (rhythm/tone); needs `bro.sense` |
| `listen-api.js` | `bro.listen`: N concurrent unmixed streams (mic / system loopback / per-app) with sense/kws/wake/gesture attach |
| `worker-api.js` | `Worker`, web worker threads |
| `ai-api.js` | `bro.ai`: index of the game-AI surface — which of the files below covers what |
| `ai-game-api.js` | `bro.ai.game` navigation: NavGrid, HexNav, NavMesh bake/load, pathfinding |
| `ai-game-planning.js` | `bro.ai.game`: Agent, World, Unit, steering, perception, AgentBinding |
| `ai-game-learning.js` | `bro.ai.game`: MCTS family, layered planners, team belief, simulation, replay |
| `ai-nn-api.js` | `bro.ai.game.nn`: circuits, nets, ops, `WeightsHandle` (forward/backward/sgdStep/adamStep) |
| `ai-learn-api.js` | `bro.ai.game.learn`: replay buffers, trainers, inference |
| `ai-game-tools.js` | `bro.ai.game.grid`: observation windows, tapes, `GridTrainer` |
| `gpu-api.js` | `bro.gpu`: runtime backend probe (`available`/`backend`/`devices`/`compiledBackends`) |
| `paths-api.js` | `bro.appDir` / `bro.resolvePath`: real filesystem paths, for sidecar binaries and external tools |
| `models-api.js` | `bro.models`: where model weights live: `find(name)` → a directory or null, searching `dirs` (BRO_MODELS, the `models.dirs` setting, `<bro user data>/models`); `fetch(name, {onProgress, signal})` installs a missing folder from the `models.sources` HF datasets (verified, resumable, renamed into place), `available(name)`; main realm only |
| `app-api.js` | `bro.app`: the running folder app's id/name/version, argv + cwd, per-app config/data/cache dirs and log, single-instance `instance` events, granted permissions, `spawn`, scheduled launches (`schedule`: Task Scheduler / systemd timer / launchd); manifest + install in `docs/apps.md` |
| `permissions-api.js` | `bro.permissions` (shell only): every app's capabilities from the grant store: `list`, `set`, `capabilities`, `devMode`; the capability model is docs/apps.md "Permissions" |
| `tensor-api.js` | `bro.tensor` core: `GpuTensor`, RNG, safetensors, dense/elementwise, norms, matmul, RoPE, reductions, optimisers |
| `tensor-nn-api.js` | `bro.tensor` part 2: the attention family, conv2d/3d + NCHW spatial, diffusion sampler steps, INT8/k-quant, audio/codec ops |
| `diffusion-api.js` | `bro.diffusion`: `loadModel`, `generate`, the step-wise `PipelineState` API, LoRA, schedulers |
| `diffusion-control-api.js` | `bro.diffusion` steering: ControlNet, control vectors, Sana identity anchor, krea2 hooks, `VAE`, attention trace |
| `lm-api.js` | `bro.lm` text generation: Qwen3/Mistral (GGUF), Qwen3.5 (safetensors); streaming `generate` + cancel |
| `laya-api.js` | `bro.lm.loadLaya`: Laya decision model (choice/score/noul, calibrated), request scheduler across GPUs, `predictAsync`, stats; what it is good and bad at |
| `stt-api.js` | `bro.stt` speech-to-text: Whisper, Parakeet-TDT (timestamps), Qwen3-ASR (+streaming encoder) |
| `diar-api.js` | `bro.diar` diarization: streaming Sortformer (4 speakers) + ClusterDiarizer (similar voices, discovers count) |
| `tts-api.js` | `bro.tts` text-to-speech: Kokoro (phoneme), Qwen3-TTS (text), OmniVoice (masked-diffusion, prompt clone / instruct, codes seam), to 24 kHz PCM |
| `rave-api.js` | `bro.rave` RAVE neural audio autoencoder: encode, edit latents, decode |
| `music-api.js` | `bro.music`: YuE2-3B song generation (lyrics + style → ABC plan → semantic tokens → NAR latents), stage-by-stage seams, residual steer/capture, and the YuE2 VAE (exact tiled + streaming decode to 48 kHz stereo, encode) |
| `music-separate-api.js` | `bro.music.loadSeparator`: HTDemucs htdemucs_ft source separation (drums / bass / other / vocals, one network per stem, so vocals-only loads and runs one); async `separate(audio, {stems, sampleRate, onProgress, onDone})` → planar stems at the input rate |
| `music-endless-api.js` | `yue.endless`: one never-ending YuE2 stream in 10 s chunks (endless.js bit for bit unpaced), instrumental (no lyrics), steered by targets set now or on a timed path (style, score, knobs; 'planned' says when it is heard), memory-drop / measured-bridge style changes, branches committed or discarded, paced playhead + gap stats; `bro.music.beat` / `bro.ear.beat` spectral/energy-flux comb beat phase |
| `vision-api.js` | `bro.vision`: SAM, SAM 2.1 (image prompts + one-object tracking across frames), Depth-Anything-V2, DSINE normals, BiRefNet matting, ControlNet annotators, OWLv2 detection; `bro.vision.wildlife` (every animal of a photo, zero-shot species named at the narrowest sure rank, per-taxon burst labels + keeper) |
| `triposplat-api.js` | `bro.triposplat`: single image to a 3D Gaussian splat for `createGaussianSplat` |
| `motion-api.js` | `bro.motion` text-to-motion (G1 skeleton, 25 fps); sync/blocking, so run it in a Worker |
| `brokit-api.js` | brokit runtime: Node modules (fs, path, os, child_process) + web globals |
| `dynamics-api.js` | `bro.dynamics`: worlds of rigid bodies over Box3D stepped by the caller (CPU; main realm, Workers, bro-server), the same bit for bit on Windows, Linux and macOS: boxes, spheres, capsules, cylinders, hulls, compound bodies of boxes, heightfields and fixed meshes; kinematic bodies sent to a pose (`moveTo`), bullets, bodies held to a plane, layers and masks; weld/hinge/ball/slider/wheel/distance joints with stops, motors and servos (a distance spring with `maxPush: 0` is a rope), the force and torque through a joint, joints that break past what they take; the bodies a step moved, the pairs that began to touch (`touched`) and met at speed (`hits`); `raycast`; `addStructure`: members and ties cut into cells that stand with no bodies, break where they are struck with enough, crush and let go as the weight is sent to the ground again, and fall as loose bodies (`cells`, `moved`, `crushed`, `bared`, `pieces`, `drop`, `raycast`), and have openings cut through their members (`open`: a pane broken out, the wall about it whole). Nav bakes (`fromDynamics`) and an agent's ground follow read a world. `createSolid`: a world on bro's own XPBD solver (`src/dynamics/solid*`), boxes held by joints with compression/tension/shear/torque strengths that give, stay given and break; sleeping boxes hold as fixed until struck |
| `terrain-api.js` | `scene.createTerrain`: chunked height-field terrain (one height per column, not voxels): noise, chunk streaming, edits, raycast |
| `tile-api.js` | `scene.createTileWorld`: tile-grid meshing, square + hex, elevation/cliffs/AO |
| `voxeldag-api.js` | `bro.voxeldag.createWorld`: sparse voxel DAG regions raymarched for dense mid/far geometry: archetypes (mesh/SDF/.vox/box, pinned) placed by reference, dithered `minDist`/`maxDist` rings, rays clipped to each region's content bounds, `collect()` reuses unreached slots, `buffers()` for `import voxeldag;` kernels |
| `dialogs-api.js` | native file/folder dialogs + alert/confirm/prompt; headless answers them from `setPickedFiles` / `setDialogAnswer` |
| `menu-api.js` | `bro.menu`: native menu bar |
| `time-api.js` | `bro.time`: global pause + timescale over one engine-owned scaled clock |
| `profiler-api.js` | `bro.profiler`: bronze's sampling profiler from script: `start({hz, threads})` / `stop({callers, report})` → per-function self/total + tier (interpreter / tier 1 / tier 2 / aot / native), caller edges, text; zero cost while stopped; `heapSnapshot()`: the JS heap as bro.table node/edge tables |
| `solve-api.js` | `bro.solve` / `solveAll` / `solveWithCert` (int32 argument tuples satisfying a JS function), `bro.prove` (hazards, replay determinism, equivalence / round trip with counterexamples), `bro.fuzz` (path-covering inputs + hazard witnesses), `bro.optimize` / `superoptimize` / `rewriteSource` (cheaper code proven equal on a domain), `bro.layout.solve` (integer box layouts); what is in scope over int32 and what is rejected or unsound |
| `gizmo-api.js` | `bro.gizmo`: 3D transform handles |
| `video-api.js` | `<video>` playback (HTMLMediaElement subset, WebM/VP9+Opus) incl. `stepFrame`/`frameRate`, `bro.media` waveform + filmstrip analysis + `tags` (ID3/Vorbis/FLAC/WAV/MP4/Matroska-WebM tags, cover, length; worker-callable), `VideoEncoder` (WebM/VP9) / `GifEncoder`: RGBA in, file out |
| `media-api.js` | `VideoEncoder` (WebM/VP9 + Opus), `GifEncoder` (GIF89a), and `bro.media` (`peaks`, `thumbnails`, `tags` (metadata, duration, rate, codec, container), `canDecode`) class & method signatures |
| `iframe-api.js` | `<iframe src=dir>`: isolated sub-document (own realm/DOM/timers), input routed in; the page's own app, reached as a same-origin frame |
| `appview-api.js` | `<appview src=dir>`: another app running inline as a compartment of its own: its own `bro.app` identity and grants, `permissionrequest` prompts answered by the page, `expose(name, fn)` → `bro.app.host[name]` across the membrane, postMessage only, `start`/`stop`/`running` |
| `terminal-api.js` | `<terminal>` (HTMLTerminalElement) + `bro.terminal`: native terminal element over bropty; spawn/write/feed/kill, screen/scrollback/frame text, key/IME/paste routing; mouse selection + reporting, scrollback view, search, links, OSC events (title/cwd/bell/notification/progress/OSC 52/OSC 133 commands), options + theme (CSS `--terminal-*`), own compositor layer |
| `search-api.js` | `bro.search`: fzf-compatible fuzzy matching, ripgrep-style directory walk and regex grep |
| `themes-api.js` | `bro.themes`: colour schemes (import/export across VS Code, Windows Terminal, iTerm2, Kitty, Alacritty, Ghostty, Base16/24), colour spaces (Oklab/Oklch, Lab, HSL, ...) with gamut fitting, WCAG/APCA contrast and automatic contrast adjustment |
| `seat-api.js` | `bro.seat`: session state, VT switching, lock screen events, and idle inhibition |
| `displays-api.js` | `bro.displays`: display snapshot, test-then-revert configuration, night light, and backlight brightness |
| `compositor-api.js` | `bro.compositor`: window-management policy, workspace switching, tiling/floating layout modes, and event hooks |
| `wl-api.js` | `bro.wl`: Wayland client protocols: wlr-layer-shell panels/docks, foreign-toplevel, session lock, and screencopy |
| `a11y-api.js` | `bro.a11y`: accessibility tree inspection, node query/mutation, live-region announcements, and custom widget roles |
| `remote-api.js` | `bro.remote`: host this screen for a remote viewer (local or over ssh): `host({socket, codecs, bitrateKbps, fps})` / `stop` / `status` (incl. audio status: PipeWire restarts are reconnected) / attach + detach events; frames from the presenter (KMS dmabuf under DRM), viewer input routed as local input; the viewer side: `connect({ssh, socket, audio})` sessions (status/stats/probes/sendInput) shown by `<remoteview>` (own layer, D3D11→Vulkan zero-copy on Windows, raw key capture + release chord, pointer/relative motion) |

> Desktop shell extension docs (`apps-api.js`, `clip-api.js`, `conf-api.js`, `cred-api.js`, `decor-api.js`, `ime-api.js`, `keys-api.js`, `mpris-api.js`, `portal-api.js`, `pulse-api.js`, `sys-api.js`, `thumb-api.js`, `vfs-api.js`) correspond to namespaces provided by a desktop host (`helm`), not compiled into standalone `bro`.

Built-in engine globals on `bro` also include the symbolic solver & verification helpers (`bro.solve`, `bro.solveAll`, `bro.solveWithCert`, `bro.prove`, `bro.fuzz`, `bro.optimize`, `bro.superoptimize`, `bro.rewriteSource`, `bro.layout.solve`; bronze's checkers over brass's bitvector solver, documented in `solve-api.js`) and the voice pipeline helper (`bro.createVoiceAgent`).

Other docs: `docs/headless.md` (headless reference including input/IME injection and the WebGL2 support matrix), `docs/settings.md`, `docs/inspect.md` (DOM inspector, great in headless), `docs/agent-control.md` (`bro-ctl`: the local control socket — screenshots, vblank-stamped recordings, input, eval, DOM, the frame-pacing flight recorder, perf profiles; on by default under `--drm`), `docs/agent-view.md` (how an agent operates a bro desktop or app through text: what it sees, how it acts, locally or over a remote session), `docs/agent-inbox.md` (agents in a session register by name and take requests from other agents, here or over `--remote`: `bro-ctl inbox serve` / `ask` / `bro.inbox` in `docs/inbox-api.js`, sender identity, the audit log), `docs/screen-capture.md` (`bro.window.captureScreen({display, rect, path})`: the desktop on Windows (DXGI/GDI), macOS (ScreenCaptureKit), Wayland (wlr-screencopy), behind the `screen` capability; the KMS scanout under `bro --drm`, also via `SIGUSR2`), `docs/system-panels.md`, `docs/embedding.md` (linking bro_engine into your own executable: media backends, the headless driver), `docs/hot-reload.md` (the edit loop: source watcher, F5), `docs/code-cache.md` (on-disk compiled-IL cache: key, location, `BRO_CODE_CACHE*`), `docs/compile-progress.md` (window stays live during a compile; `bro-compiling` / `--bro-compile-progress` on `<html>`), `docs/multi-repo-workflow.md`, `docs/coverage.md` (Windows-only line coverage), `docs/perf-ratchet.md` (end-to-end perf ratchet: `bench/ratchet.sh`, CPU/GC/page-compile/tats-startup goldens, load guard, `--update`).

## Namespace

All code under `bro::` with sub-namespaces matching module directories: `bro::render`, `bro::dom`, `bro::platform`, `bro::engine`, `bro::layout`, `bro::canvas`, `bro::webgl`, `bro::scene`, `bro::dynamics`, `bro::svg`.
