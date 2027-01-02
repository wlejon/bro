# Code cache

Every script bro compiles in-process (page scripts, headless driver scripts, workers) goes through bronze's on-disk code cache. A launch of an unchanged app loads the compiled IL (`<key>.bzc`), and for persistent page/worker units the companion native shared module (`<key>.mod.{so,dylib,dll}`) compiled in the background on a prior run, skipping parsing, type inference, lowering, and JIT compilation. The native module is built only once a unit comes back unchanged (a cache hit): a large app's takes minutes, and an edit to any of its files or a rebuilt bro throws it away. So an unchanged app runs from IL on its second launch, which builds the module behind it, and from native code once that build is finished.

It need not be finished in one launch. It begins five seconds after the start, on up to a quarter of the machine's threads (at most eight), which the system gives only what nothing else wants. A large script's module is built by a process of its own, the app's executable run again as `<executable> --bro-build-native-module`: the build takes gigabytes, which the app never holds. That process opens no window, ends with the app however the app ends, and is the first to go if the machine runs out of memory (Linux); if it fails or is killed, the log says so and the app runs on with the code it has. Where less memory is free than the build would take (about 350 times the program's size and 2 GB), it is left out, and the log says that too. Scripts of up to 64 functions are built in the app, in milliseconds. Closing the app calls the build off, and the next launch goes on from there: the program as it was optimized is kept beside its entry (`<key>.bzo`, removed when the module is there), and each function that was compiled is kept in bronze's function cache. Of an app opened for half a minute at a time, a large program's module (18,000 functions) is there after about four such launches, a Worker's after its page's.

## When an entry misses

Any of these differs from the stored entry:

- the bro/bronze executable: any rebuild starts a new key space. On Windows it is known by its image (size and headers), wherever it lies; elsewhere by path, size and mtime;
- the entry script, its resolution path, the asset mounts, the host globals and natives manifest;
- any `BRONZE_*` environment variable except `BRONZE_TIMINGS`;
- any source file the module graph read, the file list of an `import()` glob directory, or a bare specifier's resolution.

On a reload each script unit is looked up separately: the classic scripts of a page are one unit, each `<script type="module">` is its own. An edit to any file of a unit recompiles that whole unit.

The log (`bro.log`, or stderr headless) says per compile whether it hit and why not: `compiled D:/app/index.html in 212 ms (code cache hit)`.

An installed app's unit on its first run (no ahead-of-time module yet; [apps.md](apps.md), "Ahead-of-time scripts") compiles to be harvested: lowered as its module build lowers, with counters in its code. That compile is neither served from the cache nor stored in it, so it never takes another compile's IL and no other compile takes its.

## Code that comes with an app

An app's folder may hold `.code/`: entries of a code cache with their native modules (`<key>.bzc`, `<key>.mod.dll`), which are looked at first and never written. They match where the engine is the same build and the app lies at the path it was compiled at, so they are made with the app in the folder it will be installed to (`bro.app.sharedDir` is the same on every Windows computer). Any other entry, or one without its module, is passed over and the app compiles as it would without. Where the system refuses the modules themselves (Windows, unsigned files on a computer that wants them signed), the app compiles as it runs and its log has one warning naming the first of them: sign `.code/*.mod.dll` before giving an app away.

To populate `.code/` without running the app, opening a window, or initializing the GPU:

```bash
bro-headless <app-dir> --build-code-cache <app-dir>/.code \
  [--code-cache-import <referrer>:<specifier>]... \
  [--code-cache-worker <script>]... \
  [--code-cache-classic-worker <script>]... \
  [--code-cache-units <file>] \
  [--code-cache-jobs <n>]
```

`bro <app-dir> --build-code-cache ...` accepts the same flags and runs in headless compile-only mode. Static `new Worker(...)` calls across all loaded JS files are auto-discovered (including nested workers). Runtime-path `import()` calls and dynamically created workers observed during normal runs are recorded under `<code-cache>/units/<hash>.txt` (or `BRO_CODE_CACHE_RECORD_UNITS=<file>`) and picked up automatically, along with `<app-dir>/.code-units` if present. Each line in a units file is tab-separated: `import\t<referrer>\t<specifier>[\t<type>[\t<runningCsv>]]` or `worker\t<script>[\t<1|0>[\t<base>]]`.

## Location and knobs

`<user cache dir>/code-cache/`: `%LOCALAPPDATA%\bro\code-cache`, `~/Library/Caches/bro/code-cache`, `$XDG_CACHE_HOME/bro/code-cache`. Held to 2 GB of disk space (whole 4 KiB units, warm lists `.bzw`, optimized programs `.bzo` and native modules `.mod.{so,dylib,dll}` included): a store that takes it past the limit has a background thread delete the least recently used entries, each with what belongs to it, down to 7/8 of the limit. The page thread never walks the directory; engine shutdown waits for a trim in progress. Deleting it is always safe.

| Variable | Effect |
|---|---|
| `BRO_CODE_CACHE=0` | no cache |
| `BRO_CODE_CACHE_DIR=<dir>` | another directory |
| `BRONZE_CODE_CACHE_NATIVE=0` | disable native `.mod` caching (IL `.bzc` only) |
| `BRONZE_CODE_CACHE_NATIVE_WAIT=1` | build `.mod` synchronously, on the unit's first cache hit (deterministic for tests) |

## Kernel cache

Every brokernel compile goes through a second on-disk cache, brokernel's
(`brokernel/compile_cache.h`). That covers `bro.kernel.compile` /
`compileAsync`, scene hooks (`setShader` / `setShaderAsync`, volume hooks) and
the scene's built-in stages. An entry stores everything the compile produced: SPIR-V, reflection, types,
constants, probes, costs, hashes and diagnostics. A hit returns the same
result a compile would. A kernel's CPU build is made the first time it runs
on the CPU (`eval`, `run`) and stored as native code, which later launches
load; a `@cpu` kernel's begins on a thread of its own as its compile ends, and
`kernel.cpuReady()` makes any kernel's off the page's thread
(docs/kernel-api.js). Only successful compiles are stored.

An entry misses when any of these differs:

- the compilers' code: a hash of brokernel's sources and of brass's, taken
  when they are built, the version and the host's AVX2/FMA. Not the binary
  they are linked into: relinking `bro` (or rebuilding it with no compiler
  source changed) keeps every entry, native CPU builds included;
- the source and its file name;
- any module the compile read (one of a hook's `modules`, one registered with
  `registerModule`, one a resolver or search path finds), each resolved again
  as the compiler would now resolve it and compared by a hash of its source,
  so a built-in stage keeps an entry beside each hook it is compiled with. A
  module the compile does not read is no part of it: registering constants
  for one shader leaves every other entry a hit;
- every compile option, knob overrides included.

It lives in `<user cache dir>/kernel-cache/` and has a 512 MB limit
and least-recently-used trim as the code cache. Besides, each compiler build
lists what it stored (`builds/`), and starting `bro` deletes the entries of
every build but the two run last. Deleting it is always safe.

| Variable | Effect |
|---|---|
| `BRO_KERNEL_CACHE=0` | no cache |
| `BRO_KERNEL_CACHE_DIR=<dir>` | another directory |

`BRO_SCENE_SHADER_SOURCE=1` reads the built-in stages from the source tree.
Their compiles still go through the cache, keyed by the text read.

## Pipelines built off the frame thread

The scene's graphics pipelines (the mesh drawer's, the shadow casters') and its async compute pipelines are built on threads of their own, never on the frame thread: a draw is skipped until its pipeline is in, and `scene.pendingWork()` says `pipelines: 3 building` meanwhile. Whatever a frame skips for a pipeline still coming says so (`pipelines: 2 draws skipped last frame`), so `perf.settle` waits for a frame that skips nothing, and the shadow pages, which cache what was drawn into them, are all drawn again once a frame skips nothing. Every frame keeps that policy, a window's (`bro`, `bro --drm`, which so never stops answering) and headless's alike: headless runs the frames a window shows. What reads a frame's pixels back draws what it skipped: before a headless capture (`screenshot`, `getPixel`, `frameImage`), a page's `captureFrame` or `toImageData`, every scene whose last render skipped a draw renders once more, waiting for those pipelines, in creation order (so a scene drawing another's output through `asTexture` samples the redrawn one), and `captureFrame`'s own render waits for them, in a window as in headless. A reflection probe's capture, kept until asked again, waits for its pipelines too. `perf.asyncShaders(false)` makes every frame wait instead.

## Vulkan pipeline cache

`<user cache dir>/pipeline-cache/`, one file per GPU and driver, dropped past 128 MB. `BRO_PIPELINE_CACHE=0` keeps it in memory only, `BRO_PIPELINE_CACHE_DIR=<dir>` moves it. Deleting it is always safe.

## Table query kernel cache

`bro.table` persists compiled JIT query/aggregate/UDF-fusion kernels on disk under `<user cache dir>/table-cache/` (held to a 64 MB cap). `BRO_TABLE_CACHE=0` disables it and `BRO_TABLE_CACHE_DIR=<dir>` overrides the cache directory.
