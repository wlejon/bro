# Embedding bro in your own executable

Link `bro::libbro` (Linux/macOS shared engine) or bro's static engine libraries
(`bro_engine`, `bro_bronze_host`, `bro_bronze_js`, and `bro_bronze_stage_runtime`),
add your own subsystems, media backends and UI controllers, and ship your
binary. [ffmpeg-bro](https://github.com/wlejon/ffmpeg-bro) is the worked
example: it links GPL libav\* without ffmpeg entering bro's MIT tree.

## The CMake side

Copy bro's `cmake/bro_deps.cmake` into your repo and resolve bro like any
ecosystem dependency (`../bro` when checked out beside you, else bro's main;
[multi-repo-workflow.md](multi-repo-workflow.md)):

```cmake
include(cmake/bro_deps.cmake)
bro_dependency(bro GITHUB wlejon/bro TARGET bro_engine)

add_executable(myapp WIN32 src/main.cpp)
target_link_libraries(myapp PRIVATE bro_engine bro_bronze_host bro_bronze_js)
target_include_directories(myapp PRIVATE "${bro_SOURCE_DIR}/src")
bro_bronze_stage_runtime(myapp)

if(MSVC)
    # Set stack size to 8 MB. Same reason bro.exe needs it.
    target_link_options(myapp PRIVATE /STACK:8388608 /ENTRY:mainCRTStartup)
endif()
```

That is the static route: one self-contained binary, the engine linked into
it. On Linux and macOS you can link the engine library instead, `libbro`
(BUILDING.md, "The engine library"), so your process maps the same engine
code as every other bro process on the machine. In-tree, link `bro::libbro`
(the library plus the engine's headers and feature definitions); against a
bro build tree built separately, `find_package(bro CONFIG)` with
`-Dbro_DIR=<that build>` gives the same `bro::libbro` target alongside
companion alias targets (`bro_video`, `broimage`, `brotensor`, `brosoundml`,
`brolm`, `brodbus`) and `BRO_VCPKG_INSTALLED_DIR`, and your process then maps
that tree's `libbro.so`, the one its installed apps run on. Both `helm` and
`ffmpeg-bro` use `-Dbro_DIR=<bro build>`. On Windows libbro.dll exports only
bro's C entry points (`src/runtime/bro_entry.h`), so a C++ embedder links the
static libraries. One that also runs apps by bro's own command line
(`bro::runtime::runWindowed`, `src/runtime/runtime_mains.h`) links
`bro_windowed` with them, as `helm` does.

`BRO_BUILD_EXECUTABLES` defaults OFF when bro is not the top-level project, so
this does not also produce a `bro.exe` you did not ask for. Pass
`-DBRO_BUILD_EXECUTABLES=ON` if you want them anyway. `BRO_BUILD_TESTS` follows
the same rule for bro's own C++ unit tests and smoke tools (`bro_tile_test`,
the `bro_video*` and `bro_media*` executables): they test bro, not your
application, and stay out of your build unless you ask for them.

### Selecting capability packs (`BRO_PACKS` & `enabledPacks`)

Embedders only pay for the optional packs they use (`flora`, `lm`, `soundml`,
`vision`, `diffusion`, `net`, `remote`, `wl`; see
[build-options.md](build-options.md)):

- **Subproject / static builds**: pass `OPTIONS BRO_PACKS=soundml\;lm BRO_SHARED_PACKS=OFF`
  to `bro_dependency(bro ...)` so unused packs (and dependencies like
  `openssl` when `net` is omitted) are neither fetched nor compiled.
- **Prebuilt `libbro` (`-Dbro_DIR=<bro build>`)**: `bro-config.cmake` exports
  `bro::libbro` (lean core) plus sidecar targets (`brolm::brolm` → `bro::ext_lm`,
  `brosoundml::brosoundml` → `bro::ext_soundml`). Link only the packs your C++
  calls directly.
- **Runtime allowlist**: set `EngineConfig::enabledPacks = {"soundml", "lm"}`
  (and `HeadlessHooks::enabledPacks` in headless drivers, or `"packs"` in
  `bro.json`) so disabled packs are never `dlopen`ed even when their sidecars
  sit beside `libbro`, and their `bro.<ns>` entries mount as `{ available: false }`
  stubs. Pass `{"none"}` to disable all optional packs.

## Finding your UI and starting the engine

`engine/launcher.h` holds the launch plumbing all three bro binaries share, so
you resolve an app directory the same way they do:

```cpp
#include "engine/engine.h"
#include "engine/launcher.h"
#include "util/exe_dir.h"

bro::engine::EngineConfig config;
config.title = "myapp";
config.displayMode = bro::engine::DisplayMode::Windowed;
config.settingsPath = bro::util::executableDir() + "/.bro_settings.json";

// resolveLaunchTarget accepts an app directory, a project directory, or a
// bro.json of either kind, and returns false when the path is neither, so
// trying candidate locations in order actually works.
const std::string exe = bro::util::executableDir();
bool found = false;
for (const char* rel : { "/ui", "/../../ui" }) {      // packaged, then build tree
    if (bro::engine::resolveLaunchTarget(exe + rel, config)) { found = true; break; }
}
if (!found) return 1;

bro::engine::publishLaunchEnv(config);   // BRO_EXE_DIR / BRO_APP_DIR / BRO_PROJECT_ROOT

bro::engine::Engine engine(config);
engine.run();
```

`EngineConfig` (`engine/engine_config.h`) carries the rest: graphics and input
parameters, and `compiledApp = true` for an application whose JS was compiled
away or that is driven from C++.

## Building the page from C++

An app whose JS was compiled away (an AOT-compiled app has no `app.js` to run)
has to do from C++ what `ui/app.js` would have done. The DOM half is ordinary
public API:

```cpp
auto* doc = engine->document();
auto* canvas = doc->createElement("canvas");
canvas->setAttribute("width", "1280");
canvas->setAttribute("height", "720");
canvas->style().setProperty("width", "1280px");
doc->body()->appendChild(canvas);          // enters layout on its own
```

`dom::Node::appendChild` / `insertBefore` / `removeChild` invalidate layout
themselves, so nothing else is needed to make the element render. They do not
run script: custom-element `connectedCallback` and MutationObserver delivery
belong to the JS bindings, as does cross-document adoption. Host C++ inserting
nodes it created in the same document needs none of the three.

For a 3D scene, `canvas.getContext('scene')` has a C++ equivalent:

```cpp
bro::scene::SceneGraph* scene = engine->createSceneContext(canvas);
if (!scene) { /* no GPU: same null getContext returns */ }
```

It is idempotent per canvas: asking twice, or from both C++ and JS, yields the
one SceneGraph. Do not `make_unique` a `scene::SceneGraph` yourself: it is not
registered with the engine, so it never renders (a blank canvas).

## Listening for events from C++

The other half of a page `ui/app.js` would have built is the listeners on it.
`window.addEventListener` and `element.addEventListener` both have a C++ form
that reaches the *same* dispatch the JS ones reach: same event path, same
capture/bubble phases, same shadow retargeting, same cancellation.

```cpp
#include "dom/event_target.h"   // EventCallback, ListenerOptions, ListenerHandle
#include "dom/event.h"          // Event, MouseEvent, KeyboardEvent, …

// window
dom::ListenerHandle Engine::addWindowEventListener(const std::string& type,
                                                   dom::EventCallback cb,
                                                   dom::ListenerOptions opts = {});
bool Engine::removeWindowEventListener(dom::ListenerHandle handle);

// element
dom::ListenerHandle dom::Element::addEventListener(const std::string& type,
                                                   dom::EventCallback cb,
                                                   dom::ListenerOptions opts = {});
bool dom::Element::removeEventListener(dom::ListenerHandle handle);
```

where

```cpp
using dom::EventCallback = std::function<void(dom::Event&)>;
struct dom::ListenerOptions { bool capture = false; bool once = false; };
struct dom::ListenerHandle  { uint64_t id = 0; explicit operator bool() const; };
```

The compiled-away app's

```js
window.addEventListener('resize', () => {
    camera.aspect = window.innerWidth / window.innerHeight;
    camera.updateProjectionMatrix();
});
canvas.addEventListener('click', onClick);
```

becomes

```cpp
resizeListener_ = engine->addWindowEventListener("resize", [this](dom::Event&) {
    camera_->setAspect(float(engine_->contentWidth()) / engine_->contentHeight());
});
clickListener_ = canvas->addEventListener("click", [this](dom::Event& e) {
    auto& me = static_cast<dom::MouseEvent&>(e);
    onClick(me.clientX(), me.clientY());
});
```

**Keep the handle.** It is the only way to detach, and a listener attached
inside a function that runs more than once has to detach first or it stacks up.
`removeEventListener` returns whether the handle named a live listener, so a
double-remove is detectable rather than silent. A default-constructed handle is
falsy and safe to pass.

### Ordering against JS listeners

**Registration order, across both kinds.** Every registration on either side (
`el.addEventListener(...)` from script, `el->addEventListener(...)` from C++,
`window.addEventListener` either way) takes a number from one shared counter,
and dispatch merges the two lists on it. A C++ listener registered between two
JS ones runs between them:

```js
el.addEventListener('click', first);   // 1
```
```cpp
el->addEventListener("click", middle); // 2
```
```js
el.addEventListener('click', last);    // 3   →  first, middle, last
```

The DOM's own ordering rules still apply on top of that, unchanged: capture
listeners on the way down, bubble listeners on the way up, both at the target,
and inline `on*` attributes / `el.onclick` properties last on their element.

### The event object

The callback gets a real `dom::Event&`, the same object the JS listeners' event
mirrors, so:

- `type()`, `timeStamp()`, `bubbles()`, `cancelable()`, `isTrusted()`,
  `eventPhase()`, `defaultPrevented()` all read what you would expect.
- `target()` is retargeted per scope exactly as `event.target` is in JS: a
  listener outside a shadow tree sees the host, not the node that was hit.
  `currentTarget()` is the element the listener is on.
- `preventDefault()`, `stopPropagation()` and `stopImmediatePropagation()`
  affect the rest of dispatch identically to the JS calls: JS listeners
  later in the same dispatch see `event.defaultPrevented === true`, the walk
  up the tree stops, and the engine's default actions (form submission,
  `<details>` toggling, label activation) are suppressed.
- `dynamic_cast` to `MouseEvent` / `KeyboardEvent` / `WheelEvent` / `DragEvent`
  / … for the typed payload, the same way `dom/event_dispatch.cpp` does. Cast
  defensively: `click` is a `MouseEvent`, but a `CustomEvent` dispatched from
  script arrives as a plain `Event`.

Window events are the one place with a caveat. `window` is not an `Element`, so
for an event fired *at* the window (`resize`, `gamepadconnected`, `message`)
`target()` and `currentTarget()` are null; an event that reaches the window by
*bubbling out of the tree* keeps the target it had. And `resize` carries no
dimensions on either side of the boundary: read the new size from the engine
(`contentWidth()` / `contentHeight()` / `viewportWidth()`), which is what
`window.innerWidth` is reporting to the JS listener beside you.

Payload a *script* hung on an event object does not cross into C++.
`window.dispatchEvent(new CustomEvent('x', { detail }))` reaches a C++ window
listener with the right `type` and cancellation wired up in both directions,
but `detail` is a JS value with no C++ representation and is not on the
`dom::Event`. If the host needs structured data, dispatch the event from the
host (`dom::dispatchWindowEvent`) with an `Event` subclass of your own, or handle
it with direct C++ callbacks.

### Which realm

`Engine::addWindowEventListener` is the **app realm**. `<iframe>`
sub-documents, `bro.window.open()` secondary windows and system panels are
separate realms with separate window listeners; reach those through their own
document:

```cpp
doc->windowListeners().add("resize", cb, opts);   // dom::Document
doc->windowListeners().remove(handle);
```

Listeners are owned by the DOM object they are on and die with it. A
location reload builds a new `Document`, so window listeners registered on
the old one are gone; re-register when a new Document is loaded.

## Playing formats bro doesn't ship

`video/media_backend.h` is the seam. Register a demuxer and its decoders and
every path that plays media picks them up, `<video>` included:

```cpp
#include "video/media_backend.h"

bro::video::MediaBackend backend;
backend.name = "mine";
backend.priority = 100;          // bro's built-in WebM and MP4 backends are 0
backend.open = [](const std::string& path) -> std::unique_ptr<bro::video::MediaSource> {
    auto src = std::make_unique<MySource>();
    if (!src->open(path)) return nullptr;   // not our format; stay quiet
    return src;
};
backend.makeVideoDecoder = [](const bro::video::TrackInfo& t) { ... };
backend.makeAudioDecoder = [](const bro::video::TrackInfo& t) { ... };
bro::video::registerMediaBackend(std::move(backend));
```

Register **before** constructing the Engine, so the first document's first
`<video>` already sees it.

Rules worth knowing:

- Backends are tried highest priority first, and one wins only if it both opens
  the container *and* can decode something in it. A backend that opens an `.mkv`
  it cannot decode falls through to the next instead of failing the load.
- `open` returns `nullptr` **without logging** when the format simply isn't
  yours. Reserve logging for a file you recognised but could not read.
- A source is adopted if **either** its picture or its sound can be decoded. A
  file with no video track plays as sound with no picture (`videoWidth` and
  `videoHeight` read 0), and a file whose audio codec you do not handle plays
  silently. Only a source where neither works is handed on to the next
  backend.
- Decoders come from the same backend that opened the source: `codecPrivate` is
  written by that demuxer and packets carry its framing.
- Implement `VideoDecoder::drain()` if your codec reorders. The pipeline calls
  it once the demuxer runs out of packets, and then keeps pulling `nextFrame()`
  until the buffer is empty. H.264 and HEVC hold their whole DPB back (sixteen
  pictures) waiting for a packet that decides the order, so a decoder that
  ignores `drain()` never shows the last second of any file it plays. For
  libavcodec it is `avcodec_send_packet(ctx, nullptr)`. `flush()` must clear
  the drained state too, or a seek away from the end will not decode.
- `TrackInfo::rotationDegrees` is how far the decoded picture has to be turned
  **clockwise** to be the right way up: 0, 90, 180 or 270, and 0 (the default)
  when the container says nothing. Fill it in if you can read one; a phone
  records landscape frames and writes the correction into the container, and
  without this a portrait clip plays on its side. `width`/`height` stay the size
  of the frames you decode: the swap is presentation, and `<video>` does it
  (`videoWidth`/`videoHeight` report the shown size, and the picture is turned
  by a transform on the quad rather than by a pass over the pixels). Anything
  that is not a quarter turn is refused and read as 0, because a size can be
  swapped or not and there is no third answer.
- `TrackInfo::backendPrivate` is a `shared_ptr<void>` your source can hang
  anything on for your decoder to read back. `codecPrivate` is a flat blob,
  which is all WebM needs; a richer decoder usually wants a whole parameter
  struct, and flattening it loses the details that make the stream decodable.
- An `AudioDecoder` gives the stream's own rate and channels. `AudioReader`
  (`video/audio_reader.h`) makes the engine's of them as it plays, and puts
  silence where packets are missing.
- Implement `MediaSource::setActiveTracks()` if your demuxer can skip streams.
  A player opens the file twice (once for video, once for audio) and without it
  each instance reads and discards the other's packets.

## Scripting it headlessly

`engine/headless_driver.h` is bro-headless itself, callable. You get the same
`screenshot()` / `advanceTime()` / `flush()` / `assert()` globals and the same
exit-code behaviour, with your bindings and backends installed:

```cpp
#include "engine/headless_driver.h"

int main(int argc, char* argv[]) {
    bro::engine::HeadlessHooks hooks;
    hooks.programName = "myapp-headless";
    hooks.beforeEngine = [] { registerMyBackend(); };
    hooks.afterEngine = [](bro::engine::Engine& engine) { setupMyApplication(engine); };
    return bro::engine::runHeadless(argc, argv, hooks);
}
```

## Pitfalls

- **`CMAKE_SOURCE_DIR` is the top-level project, not yours.** In an embedded
  build it points at the *host* application. bro uses `bro_SOURCE_DIR`
  throughout for this reason; if you vendor other libraries, check theirs.
- **`process.cwd()` is where the user ran the binary**, not where the app lives,
  and `__dirname` is undefined in app scripts. Use `bro.appDir` and
  `bro.resolvePath()`.
- **One Engine at a time**: making a second while one lives throws
  `std::logic_error`. Destroy the first and the next has a realm, a page and
  timers of its own. A scratch profile (`BRO_APP_HOME`) is the process's, for
  all of them. Several apps on screen together are `<appview>`s in one Engine.
- **Teardown**: Let `~Engine()` do the teardown; don't destroy subsystems early.
  It waits for every Worker's thread, however long the native call one is in. A
  host whose process ends with the engine sets `EngineConfig::endsWithProcess`:
  `shutdown()` then waits a second at most, and when `workerLeftRunning()` says
  one still runs, the host leaves the engine undestroyed and ends the process
  with `util::leaveProcess(code)`.
