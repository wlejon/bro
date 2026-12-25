# bronze_host

The engine's JavaScript surface for [bronze](https://github.com/wlejon/bronze):
the browser-shaped host globals (`document`, `window`, rAF, timers, `Image`,
`fetch`, observers, WebGL2, ...), bro's own namespaces (`bro.*`), every
sibling library's `<name>_api`, and the per-frame seam that runs JS. Page
scripts are compiled in-process at boot (`eval_jit.cpp`); an installed app's
page and Worker scripts are compiled ahead of time on its first run's profile
(`app_aot.h`, docs/apps.md "Ahead-of-time scripts").

## The frame seam

`Engine::onFrame` (`dom_globals.cpp`: `hostFrame`, plus `js/observers.js`), at the point the engine fires rAF (windowed frame, each
`advanceTime` step headless, the server tick), in this order:

0. dead-compartment reaping and `<appview>` fiber slices
1. leftover microtask and local-fetch drain
2. clock advance
3. host tasks (image loads, `webkitGetAsEntry` / settings callbacks), `brokit` ticks (XHR/fetch, WebSocket, sockets, `fs`), Worker messages, `bro.net`, Steam, and window messages
4. timers, then the animation update: a microtask checkpoint, and the animations' events
5. rAF callbacks
6. microtask checkpoint (promise continuations and `MutationObserver` records)
7. `ResizeObserver` / `IntersectionObserver` pass and Web Animation finish events, followed by their microtask checkpoint
8. detached-DOM sweep (`host_node_sweep.cpp`), idle/pressure GC check, and storage flush

So polled I/O and input-turn microtasks resolve at frame boundaries: an abort
of an in-flight remote fetch rejects on the next frame's tick, and a mutation
in an input event handler outside `hostFrame` delivers at step 1 of the next
frame, whereas one made in a timer delivers before the same frame's rAF
callbacks, and one made in an rAF callback at step 6, before `ResizeObserver`
measures layout.

## Collecting between frames

`hostCollectBetweenFrames` (`host_gc.cpp`) runs once a frame is presented,
before the pacing wait: the JS heap is collected there, ahead of its own
triggers, so a pause falls in the time the frame has left rather than inside a
frame (the flight recorder's `gc` phase, with `gcWork` naming what ran:
`minor`, `full`, `start`, `mark`, `finish`, `sweep`). Each frame:

- a request from `hostNotifyIdleFrame` (idle, periodic, memory pressure on a
  quiet page) is a stop-the-world full collection: these come only on a
  quiescent page, whose next frame is not waiting. Memory pressure on a busy
  page starts a marking cycle instead, and so does the boot: the first slot
  starts a cycle (once a sweep the boot left is swept), paced like any other,
  where a stop-the-world full of a page that built a large heap in its boot
  turn was all of its marking in the first frame (94 ms at 1 GB);
- a minor collection once eden is half its adaptive limit;
- the old generation incrementally (bronze `embed_gc.h`), by paced marking
  cycles. A cycle starts as late as lets it finish by 80% of the old
  generation's full-collection threshold at the frame's GC budget (0.5 ms):
  the growth left to 80%, at the promotion rate
  (old growth a frame, a running average), against the marking the last
  cycle took per MB of its threshold (times 1.5, plus four frames for the
  finish); never below 20% of the threshold, always by 75%. So cycles run
  about as rarely as stop-the-world fulls at 75% would, and a minor collection inside one, which costs
  more (it shades what it promotes), is rare. Each frame then gets a mark
  slice of what is left of the budget after a minor collection, never less
  than 0.25 ms, and more (up to twice the budget) when the estimate says the
  marking left would not be done by 80% at it. When a slice has drained the
  grey work, the next frame runs a minor collection if eden is a tenth full
  and a slice after it to drain what it promoted, and the one after finishes
  the cycle on its own (it marks the live young generation in place, so eden
  is kept to one frame's allocation); then sweep slices from the same
  budget until swept. Only then can the next cycle start.
- A cycle still marking at 90% of the threshold is finished at once, one
  longer pause between frames, before the heap's own trigger would finish it
  at an allocation inside a frame. While a cycle marks, the threshold is the
  heap's plus a quarter of it (brass's headroom for an open cycle), the
  growth at which the heap
  itself would finish it, so a cycle that falls behind (the boot's, on a
  threshold left from a heap built in one turn) still finishes at its slices
  rather than in one pause of the marking left (32 ms at 1 GB). A host that
  never slices still gets the heap's own collections.
- A slice marks on brass's parked marker threads. The same threads copy a parallel minor
  collection. `hostStartGcHelpers` creates them once, in the first
  between-frames slot (headless: after the page's first frame, before the
  test script), through bronze `embed::startGcHelperThreads`, rather than in
  the first collection that wants them, where creating seven took 0.7 ms of
  its pause. Workers' heaps never start theirs ahead: most never collect in
  parallel.

`BRO_GC_LOG=1` logs
a line per frame that collected (`gc: between frames 0.61 ms: minor 0.35
mark 0.26`) and one per cycle with its frames, the fills it started and finished at, its
slices against the estimate, finish and sweep, and the promotion rate;
`BRASS_GC_LOG=1` adds brass's line per collection. `perf.stats().bronze`
carries `gcCycles`, `gcCycleFrames` and `gcCycleOpen`.

## Adding a native or a namespace

- bro's own namespaces are one `native_<ns>.cpp` each (a big one splits into
  `native_<ns>_*.cpp` helpers, e.g. the scene's `installScene*Methods`),
  binding straight onto the namespace object with bronze's `embed_bind.h`:
  `bindNamespace(obj, "bro.<ns>").fn<&f>("name").prop<&get, &set>("name")`,
  and `bindClass<T>()` / `ClassBinding` (`ctor`, `method`, `prop`, `field`,
  `inherit`) for classes. Parameter and return codecs are deduced from the
  C++ signature (`std::optional` for optional arguments, `Borrowed<T>` /
  `std::unique_ptr<T>` for class results); `rawFn` / `rawProp` /
  `rawMethod` take a hand-marshalled `(Value self, std::span<const Value>)`
  where the shape is dynamic. Declare the `install<Ns>Api` in
  `host_bro_namespaces.h` and call it from `installBroRoots` (or a
  `host_js_modules.cpp` installer when the namespace defers until first use).
  `bro_bind_test` (`../../tests/test_embed_bind.cpp`) covers the binder.
- A namespace written in JavaScript (`js/vision_wildlife.js`) calls public
  `bro.*` members like any app; a new bare root such a module reads goes in
  `js/module.globals`. Headless-only test hooks go on `__host`
  (`host_headless_test_hooks.cpp`, e.g. `__host.window`).
- Sibling libraries & modular packs: core siblings install **once per realm**
  through `installCoreApis` (`host_extensions.cpp`, delegating to
  `packs/core_{media,compute,world,desktop}.cpp`). The 8 optional capability
  packs (`flora`, `lm`, `soundml`, `vision`, `diffusion`, `net`, `remote`,
  `wl`) live in `packs/pack_*.cpp` (`packs/packs.cmake`) and register
  via `PackExtension` (`host_extensions.h`): on Linux/macOS they build as
  lazy-loaded sidecar shared libraries (`libbro_ext_<pack>.{so,dylib}`) probed
  via `stat()` and `dlopen`ed on first JS touch; on Windows and static
  embedders they compile as static archives controlled by `BRO_PACKS`. A second
  install `fatal()`s (brotensor) or makes classes that fail `instanceof`
  against the first. Workers use `installWorkerCoreAndPackApis`.
- Install order (`installBroRoots`, `host_bro_root.cpp`): roots → core sibling
  APIs (`kernel`, `table`, `image`, ...) → bro's hand-built values (`math`,
  `text`, `gpu`, `menu`, `media`, `eye`, `app`, `solve`, `terminal`) →
  platform/pack-unavailable stubs and permission gates → the `embed_bind`
  namespaces and deferred JS/pack modules (`host_js_modules.cpp`).
- A class an app can `instanceof` goes through canonical `bronze::embed::HostClass`
  (`host_class.h` / `host_builder.h`).
- **Register a host global in every build.** Reading an unregistered manifest
  name throws `ReferenceError` at the read (`bronze_global_get`). A
  platform-gated top-level global registers its name bound to `undefined` on
  unsupported platforms, so feature detection sees `undefined` without throwing,
  while unavailable `bro.<ns>` namespaces mount `makeUnavailableNamespace` stubs
  (`available: false`, `reason`).

## WebGL bindings

The `webgl_*.cpp` bindings talk to the context's `webgl::WebGLClient`
(`src/webgl/client/webgl_client.h`), never to the backend: the backend
(`WebGLVkContext`) lives on the engine's WebGL thread. A call that answers
nothing encodes a record (the generated client method, or a hand-written
one); its data is copied into the record or a pooled blob at the call, or,
for a decoded image, held by reference. A call that answers from the
backend's state is `client->sync(fn)`: `fn` runs on the WebGL thread after
every earlier record has replayed, while the JS thread waits, so it is the
only place a pointer into the JS heap (`typedArrayInfo`) may reach the
backend. An error the binding decides goes down the ring
(`syntheticError`), so `getError` keeps call order.

## WebGPU bindings

The core is `src/webgpu/gpu` (one class for each `GPU*` interface, on the
frame thread) and `src/webgpu/spirv` (WGSL to SPIR-V). The binding is a lazy
module that the first touch of `navigator.gpu`, a `GPU*` global or
`getContext('webgpu')` installs:

- `webgpu_convert` and `webgpu_descriptors` turn dictionaries into the core's
  descriptors by WebIDL's rules. A `GpuPath` on the stack says where a value
  is, and is written out only for an error.
- `webgpu_device`, `webgpu_queue`, `webgpu_resources`, `webgpu_encoders`,
  `webgpu_external` and `webgpu_canvas` are the `bindClass` classes over cells
  that hold the core's `shared_ptr`.
- `js/webgpu.js` has what is not called often: `GPU`, `GPUAdapter`,
  `GPUDevice` (over a native handle), the errors and the constants.

`engine::GpuCanvases` owns the canvas contexts, ends their frames when it
composites them, and calls the binding's hooks: `turn` (every turn: the
devices' `tick()`, uncaptured errors, loss, external textures that have
expired), `waiting` (something is outstanding, so the loop does not idle) and
`end` (the page is going). With no device each is one test of an empty list.

An `ArrayBuffer` from `getMappedRange` is over the mapped memory itself, so
`unmap`, `destroy` and the loss of the device detach it before the core lets
the memory go.

## Workers

A `Worker` is its own thread and realm with brokit, `ImageBitmap`,
`VideoEncoder` / `GifEncoder`, WebCodecs, geometry globals (`DOMRect`, `DOMPoint`,
`DOMMatrix`, `DOMQuad`), `SharedArrayBuffer` (plus `Atomics.wait` / `notify` /
`waitAsync` shared across main and Worker threads), and a cut-down `bro`
(`installWorkerBroRoot`): `bro.net` +
`bro.net.sync`, `bro.server`, `bro.math`, `bro.gpu`,
`bro.media`, `bro.dynamics`, `bro.eye` (non-DOM mode), `bro.solve*`,
`bro.kernel` (+ tensor interop), `bro.table` (+ tensor extension), and the
sibling compute APIs (ear, `SynthGraph`, gameagent, mesh, rigging, tensor,
lm, soundml compute (`stt`, `tts`, `diar`, `rave`, `music`), diffusion +
`triposplat` + `motion`, vision + `vision.wildlife`, flora, image,
themes, search). No
`bro.time`, `bro.window`, `bro.settings`, scene, `AudioContext` or
`bro.mic`, and `document` is a `ReferenceError`.

A `SharedWorker` and a running service worker are the same thread
(`host_worker_thread.cpp`) under a `WorkerRole` (`host_worker_role.h`), which
gives it its global and is told how its script went. No page has an object of
one, so `reapRoleWorkers` joins those that ended, once a frame.

What crosses threads is in `host_realm_link.h`: a `Mailbox` per JS thread, a
`RealmLink` naming one realm, and `postToRealm`, which runs a closure there or
drops it when the realm has gone. A `MessagePort` listed in a transfer list
goes as a `PortEnd` (`host_message_ports.h`). `endRealmSharing` ends what a
realm holds with others: ports, locks, shared workers, being a client, open
`BroadcastChannel`s, wake locks, and what it listens to of the cookies
(`host_cookies.h`, one jar an origin) and the grants
(`host_permission_status.h`).

Service workers are one broker (`host_service_worker_broker.h`) under a mutex:
registrations and lifecycle in `host_service_worker_broker.cpp`, threads,
events and clients in `host_service_worker_events.cpp`. No JS value is touched
under that mutex. A page's `fetch` and `XMLHttpRequest` reach the worker
through brokit's `Request._fetch.__intercept`, and its own loads (page,
scripts, sheets, images, fonts, media) through `util/resource_interceptor.h`;
without a worker that listens for `fetch`, each load costs one atomic read.

## Differences from the web

- Mouse `offsetX` / `offsetY` are relative to the target's content box
  (`dom::absoluteContentOrigin`) rather than its padding box.
- `dispatchEvent` also takes a plain `{type, bubbles, cancelable, detail}`
  descriptor. It is the event every listener receives, `detail` untouched, and
  its `preventDefault()` etc. throw once the listener has returned. An engine-raised `CustomEvent` carries a string `detail`,
  parsed as JSON when it starts with `{` or `[`.
- `MutationObserver` adds `unobserve(target)`; replace-all mutations
  (`innerHTML`, `textContent`, `replaceChildren`) batch `addedNodes` /
  `removedNodes` into one record while `DocumentFragment` and multi-arg
  `append`/`prepend`/`before`/`after` emit one record per child; comment
  `data` changes are not observed.
- `ResizeObserver` (and `IntersectionObserver`) run from the per-frame
  observer pass after rAF.
- `DOMParser` documents are tracked in `host_parser.cpp` (`s_parsedDocs`,
  scoped by `compartmentId`) and freed by the detached-DOM sweep
  (`host_node_sweep.cpp`) once neither their document wrapper nor any parsed
  node in the tree remains reachable from JS. Appending a parsed node into the
  main document adopts it out of the parsed document first.
- `VideoEncoder` with a `path` (bro's file writer; with an `output` callback it
  is WebCodecs') and `GifEncoder`: `addCanvasFrame` takes a 2D canvas only
  (use `addViewportFrame` for WebGL/scene); call `finish()` or the file has no
  trailer.
- `settings.get` types values by content, so a string that reads as a number
  comes back as a number.
