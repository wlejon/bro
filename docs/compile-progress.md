# A responsive window while scripts compile

In a windowed run, a page script is compiled on a background thread while the
main thread keeps the window alive: events are pumped (the window can be
moved, resized and closed), and the page's own **static markup** (its HTML
and CSS, parsed and laid out before any script compiles) is drawn about 60
times a second, its CSS animations and transitions running. When the engine's
splash panel is up it covers the window and animates.

So an app's loading screen is ordinary markup and CSS in `index.html`. While a
compile runs, bro publishes its state on the document element:

| On `<html>` | Meaning |
|---|---|
| `bro-compiling` attribute | present while a page script compiles |
| `--bro-compile-progress` custom property | 0 to 1, an estimate weighted by what each compile phase typically costs |

Both are removed when the compile finishes, before the script runs.

```html
<style>
  #boot { display: none; }
  html[bro-compiling] #boot { display: flex; }
  #boot .bar { width: calc(var(--bro-compile-progress, 0) * 100%); }
</style>
<div id="boot"><div class="bar"></div></div>
<script type="module" src="js/app.js"></script>
```

The app's own boot code decides when the rest of its UI replaces the static
markup; the attribute only covers the compile. A warm launch served from the
code cache (docs/code-cache.md) skips most of the compile, so the loading
state may show for only a frame or two.

When the splash is up, it shows the same estimate itself (`compiling main.js
42%`, with a bar), then what the boot is doing (`running main.js`, `running
scripts`, `building graphics`) and what is building (`building pipelines
N`, ...; "What is building" below). It goes once the app's frames come
steadily and that work is done. Work left after it, or started later, shows
in the corner status panel until it is done. See docs/system-panels.md
"Background work".

No script of the page runs from these frames: no timers, no
`requestAnimationFrame`, no input dispatch at boot. Headless compiles on the
same background thread with the same wait, but its pump runs nothing, so tests
stay deterministic. It never sets the attribute.

## While the page's script runs

The same pump (`util/page_pump.h`) keeps the window answering after the
compile, while the script's top level runs:

- **Blocking natives** do their work on another thread, or wait, and pump
  each time 16 ms have passed since the last pump (counted across waits, so
  a run of short waits, one pipeline build after another, pumps too). These
  are kernel and hook compiles (`bro.kernel.compile`, `setShader`), the
  scene's built-in stages and its first frame's setup, GPU pipeline builds
  and GPU waits (`VulkanQueue::wait`). A compile's wait may draw the page's
  markup. A script's own GPU wait (a kernel's dispatch, `KernelBuffer.read`
  and `write`, a graph's run; `util::ScriptGpuWait`) may draw the splash. The
  engine's own GPU waits, inside a present or a frame slot's turn, only let
  the OS process the window's messages.
- **A long stretch of script** is interrupted at its next loop backedge or
  call, through bronze's host interrupt (`bronze_host/script_pump.h`), once it
  has gone 16 ms without a pump. The interrupt lets the OS process the
  window's messages, draws the splash if it is up, and returns. Messages are
  not dispatched to the page: they stay queued for the next frame's poll.

The watchdog runs as long as the app does. While the splash is up it
interrupts after 16 ms. Once the splash is gone, each frame lets the OS in
itself, so script is interrupted only when a frame of it has run for 250 ms:
an app that builds its world over its first frames, or stops to work
something out, is never called hung for it. Without the splash it stands
still meanwhile, since nothing else is drawn mid-script: work that takes long
belongs in a `Worker`, or in steps with a frame between them. Headless takes
the same paths, with a pump that only notes it ran.

### The splash during a busy stretch

A busy stretch draws the splash (`Engine::presentBusySplash`) inside the
frame it interrupted, at most every 15 ms. That nested present runs no script
and dispatches no events. It does not begin a frame slot, because the
interrupted frame's recording holds that slot's arenas. It reads the
window's size first, so a window resized mid-script gets a splash laid out
at the new size; the page itself is resized at the next frame. It is skipped
while the page's layout runs on its worker.

While the splash is up, the scene's graphics pipelines are built off the
frame thread even for an app that has not asked for that
(`pipeline_async::setCovered`): a draw whose pipeline is not ready yet is
skipped, which nobody sees behind the splash. The ones still built inline
(compute pipelines, a scene's first setup) pump as they build.

A Worker loads an optional pack (`bro.lm`, `bro.vision`, `bro.net`, ...) on
its first touch of one of the pack's names, as the page does. A worker that
loaded every pack at its start would hold the dynamic loader's lock through
the page's boot, and every throw and symbol lookup on the page thread waits
on that lock.

## Timing the boot

`BRO_BOOT_TRACE=<file>` records a windowed boot as JSON lines: each present
(`splash`, `boot`, `frame`, `held`), each pump and why (`os`, `wait`,
`in frame`, `interrupt`, `compile`, `frame`), and marks (`window`,
`gpu ready`, `compile` / `run` / `ran` per page script, `first frame`, the
splash's phases, `long frame` with its phase breakdown, `busy resize`,
`splash dismiss`, `splash gone`). It stops after `BRO_BOOT_TRACE_SECS`
(default 60). At its end it adds the longest stretches without a present and
without a pump, with the marks inside each, and logs them.

`BRO_BOOT_TRACE_STACKS=<ms>` logs the page thread's stack to `bro.log` when it
goes that long without a pump, and again every 40 ms while the stretch lasts
(up to 8 times). With `BRO_BOOT_TRACE_STACKS_ALL=1` (macOS) every other
thread's stack is logged as well, to find what holds a lock the page thread
waits on.

`scripts/boot-trace.sh [--cold] [--secs N] [--bro PATH] [-v] <appdir>` runs an
app windowed with the trace on and prints the phases, the longest gaps, and
the log's compile and first-frame lines. `--cold` uses empty code, kernel and
pipeline caches. It closes the window when the time is up.

The log's first-frame line gives the boot's longest stretch without pumping,
the stretch a window system judges (Windows calls a window hung after 5 s):

```
first frame 3120 ms after start (page loaded at 2950 ms); longest stretch without pumping events 41 ms, ending 1880 ms after the window
```

## What is building

Once the script runs, what the process still builds off the page thread is
`bro.building()`: one line a kind of work, with how many are under way, and
`[]` when nothing is.

| Line | What |
|---|---|
| `compiling shaders N` | scene shader stages: the scene's own and nodes' hooks (`setShader`, `setShaderAsync`) |
| `building pipelines N` | graphics and compute pipelines built off the frame thread |
| `compiling kernels N` | `bro.kernel.compile` / `compileAsync` modules |
| `building CPU kernels N` | kernels' CPU builds (a module's `@cpu` kernels, `cpuReady`) |
| `building native code N` | the code cache's native modules of the page's scripts, for the next launch (docs/code-cache.md) |

A page's loading screen shows these and holds its view back until the list
is empty and its own loading is done:

```js
const tick = () => {
  const lines = bro.building();
  work.textContent = lines.join('\n');
  if (lines.length || !loaded) requestAnimationFrame(tick); else loading.hidden = true;
};
requestAnimationFrame(tick);
```

How far the page's own loading is, it says with `bro.loading(done)`, 0 to 1:
the splash shows it from its next draw, also in the middle of a long stretch of
script, and its page has it as `--bro-progress` (docs/system-panels.md). Without
a number, the splash is back to not knowing.

```js
const land = buildLand(); bro.loading(0.3);
const town = buildTown(); bro.loading(0.8);
requestAnimationFrame(() => bro.loading(1));
```

A splash that is up stays while the number is under 1, for up to 20 s after the
last one. `bro.loading(0, { show: true })` puts the splash up again over a page
that runs: an app opens with a small start page, and loads the rest behind its
loading scene once something is chosen there:

```js
play.onclick = () => {
  bro.loading(0, { show: true });
  setTimeout(async () => { await import(GAME); bro.loading(1); });
};
```

It is nothing in a headless run and in an app with `"splash": false`.

The splash's work line and the corner status panel show the same lines but the
last, which nothing of this launch waits for
(docs/system-panels.md "Background work").
