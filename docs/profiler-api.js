/**
 * =============================================================================
 * bro.profiler - script-driven sampling profiler
 * =============================================================================
 *
 * WHERE DOES THE TIME GO? Three ways to the same report, over JavaScript, the
 * engine's own C++ and the GPU:
 *
 *   bro-headless --profile out.json <app> script.js   a whole run (docs/headless.md)
 *   bro-ctl profile 5                                 a running app (docs/agent-control.md)
 *   bro.profiler.hotspots(() => step(600)).text       a function
 *
 * The report names the hottest functions by own and by total time, the hottest
 * JavaScript lines with their text, the heaviest call paths, what each part of
 * the frame took and which functions ran in it, what the thread was blocked in,
 * the other threads' work, and the GPU's: the 3D scene's renders and passes and
 * the kernels. Kept as JSON it can be compared with a later one, which says
 * what got slower. hotspots() and compare() below describe the object.
 *
 * start(), stop() and profile() give the raw rows instead: samples counted per
 * function and tier, for a script that does its own sums.
 *
 * bronze's sampling profiler (the one BRONZE_SAMPLE=1 arms for a whole run,
 * reporting at exit) started and stopped from script, over a window of the
 * app's own choosing, with the result handed back as data.
 *
 * A sampler thread wakes `hz` times a second, suspends each selected thread,
 * walks its native stack (module unwind data, and brass's own copy of the JIT
 * unwind tables) together with the fast interpreter's frames on it, resumes
 * it, and names every frame while its code is still installed. stop() joins
 * the sampler and aggregates.
 *
 * Every function row carries the TIER the samples found it running in; one
 * JS function that ran interpreted and then tiered up shows as two rows:
 *
 *   'interpreter'  run by brass's fast interpreter (Tier 0)
 *   'tier 1'       brass baseline JIT code
 *   'tier 2'       brass optimizing JIT code ('tier 2 osr': entered mid-loop)
 *   'aot'          compiled ahead of time (an installed app's modules, bro's own JS)
 *   'stub'         JIT trampolines and lazy-link stubs
 *   'native'       everything else: bronze runtime helpers, bro, the OS
 *
 * A JS function the baseline JIT (tier 1) does not compile carries
 * `tier1Rejected`, the construct it rejected (or the function whose
 * rejection it inherits). It never shows a 'tier 1' row: it runs in the
 * interpreter until it is as hot as tier-1 code is when it tiers up, then
 * moves straight to 'tier 2', and back to the interpreter if its optimized
 * code is dropped. The text report lists the rejected rows and why.
 *
 * SELF goes to the innermost frame that is not the interpreter's own dispatch
 * loop: a function the interpreter runs is billed for its bytecode, a runtime
 * helper it calls (a property store, an allocation) is billed to the helper.
 * TOTAL counts each sample once for every distinct row on its stack.
 *
 * Cost: while stopped, nothing - no sampler thread exists and nothing on any
 * call path checks for one. While running, each sample suspends a thread for
 * the length of one stack walk (a few microseconds). stop() symbolizes native
 * frames (`PDB` on Windows, `dladdr` + ELF `.symtab`/`.dynsym` on Linux,
 * `dladdr` on macOS), which is slow the first time on Windows (up to a second
 * or two) and fast after.
 *
 * Threads: 'main' samples the page's thread, 'workers' every Worker thread,
 * 'js' both, 'all' those plus every other thread of the process (compile
 * workers, audio, the raster thread) reported as kind 'other'. A Worker
 * started while a profile runs is sampled from its start.
 *
 * Main realm only: a Worker has no bro.profiler (profile it from the page
 * with threads: 'workers'). One profile at a time per process.
 *
 * Windows x64 (SuspendThread and the x64 unwind tables), Linux x64
 * (`syscall(SYS_tgkill, ..., SIGPROF)` walking the `%rbp` frame-pointer chain),
 * and arm64 macOS (mach thread_suspend and the frame-pointer chain; a
 * frameless leaf's caller is read from its link register); elsewhere start()
 * throws.
 *
 * @example
 *   bro.profiler.start({ hz: 2000 });
 *   rebuildWorld();
 *   const p = bro.profiler.stop({ callers: true, report: true });
 *   console.log(p.report);
 *   for (const f of p.functions.slice(0, 10)) console.log(f.self, f.tier, f.name);
 *
 * @example
 *   // Who calls the hot helper?
 *   const p = bro.profiler.profile(() => step(600), { callers: true });
 *   const hot = p.functions.findIndex((f) => f.name === 'bronze_prop_set');
 *   const who = p.callers.filter((e) => e.callee === hot)
 *     .map((e) => `${p.functions[e.caller].name} x${e.count}`);
 *
 * @example
 *   // A worker's startup, sampled from the page
 *   bro.profiler.start({ threads: 'workers' });
 *   const w = new Worker('gen.js');
 *   w.onmessage = () => { const p = bro.profiler.stop(); ... };
 */

/**
 * @typedef {Object} ProfilerStartOptions
 * @property {number} [hz=1000]  Samples per second per thread, clamped to [50, 4000].
 * @property {'main'|'workers'|'js'|'all'} [threads='main']  Which threads to sample.
 */

/**
 * @typedef {Object} ProfilerStopOptions
 * @property {boolean} [callers=false]  Include caller -> callee edges (`callers`).
 * @property {boolean} [report=false]   Include a text table (`report`), the shape BRONZE_SAMPLE prints.
 * @property {number} [top=40]          Rows per text table.
 */

/**
 * @typedef {Object} ProfileFunction
 * @property {string} name    JS function name (its IL name: `Class.method`, `main.seg3`), or the native symbol.
 * @property {string} tier    'interpreter' | 'tier 1' | 'tier 2' | 'tier 2 osr' | 'aot' | 'stub' | 'native'.
 * @property {string} module  The image a native or aot frame is in; 'jit' or 'interpreter' otherwise.
 * @property {string} [file]  A JS function's source file, when known.
 * @property {number} [line]  Its definition line, when known.
 * @property {string} [tier1Rejected]  Why tier 1 rejected this JS function, when it did.
 * @property {number} self    Samples with this function innermost.
 * @property {number} total   Samples with this function anywhere on the stack.
 */

/**
 * @typedef {Object} ProfileEdge
 * @property {number} caller  Index into `functions`.
 * @property {number} callee  Index into `functions`.
 * @property {number} count   Samples in which `caller` called `callee` directly
 *                            (interpreter dispatch frames skipped).
 */

/**
 * @typedef {Object} ProfileThread
 * @property {number} id       OS thread id.
 * @property {string} kind     'main' | 'worker' | 'other'.
 * @property {string} name     'main', a Worker's script path, or '' for 'other'.
 * @property {number} samples  Samples taken on it.
 */

/**
 * @typedef {Object} ProfileResult
 * @property {number} hz
 * @property {number} durationMs      Wall time from start() to stop().
 * @property {number} samples         Samples with at least one frame, all threads.
 * @property {boolean} truncated      The 256 MB sample log filled; sampling stopped early.
 * @property {ProfileThread[]} threads
 * @property {ProfileFunction[]} functions  By self, then total, descending.
 * @property {ProfileEdge[]} [callers]      With `callers: true`, by count descending.
 * @property {string} [report]              With `report: true`.
 */

/**
 * @typedef {Object} HotspotOptions
 * @property {number} [hz=1000]  Samples per second of each thread that runs JavaScript, 50 to 4000.
 * @property {'main'|'workers'|'js'|'all'} [threads='all']  Which threads to sample; those that run no
 *                              JavaScript a hundred times a second at most.
 * @property {number} [top=15]  Rows per table of `text`.
 * @property {string} [label]   What was profiled, for the report's first line.
 * @property {string} [json]    Also write the report's JSON to this path, for compare() or `against`.
 * @property {string} [trace]   Also write a Chrome trace to this path (ui.perfetto.dev, chrome://tracing):
 *                              every thread's calls over time and the frame's parts as a track of their own.
 * @property {string} [against] The path of an earlier profile's JSON to compare with (`comparison`).
 */

/**
 * THE REPORT. Times are milliseconds over the whole profile; a sample stands
 * for `sampleMs`, so a time of a few of those is a rough one. `functions`,
 * `lines`, `paths` and `waits` are about the main thread (`about`: 'main'), or
 * where it was not sampled the workers ('workers') or every thread ('all').
 *
 * A thread is running (`busyMs`), blocked in the middle of work (`waitMs`: a
 * lock, a read back from the GPU, a sleep) or idle (`idleMs`: the wait for the
 * next frame's time, a worker without a job). Idle time is left out of
 * `functions`, `lines`, `paths` and `waits`.
 *
 * @typedef {Object} HotspotReport
 * @property {number} broProfile   1, the format.
 * @property {string} label
 * @property {number} durationMs
 * @property {number} hz
 * @property {number} sampleMs     What one sample stands for.
 * @property {number} samples      Of the threads the report is about.
 * @property {boolean} truncated   The sample log filled; the report covers the time before.
 * @property {string} about        'main' | 'workers' | 'all'.
 * @property {number} busyMs
 * @property {number} waitMs
 * @property {number} idleMs
 * @property {{count: number, meanMs: number, p95Ms: number, maxMs: number}} frames
 *           The frames in the profile, each without its wait for the next. Headless, a frame is an
 *           advanceTime() step.
 * @property {HotspotPhase[]} phases        By ms; none when all of it was outside a frame.
 * @property {HotspotFunction[]} functions  By own time, then total.
 * @property {HotspotLine[]} lines          By ms.
 * @property {HotspotPath[]} paths          The call tree's heaviest branches, callers before callees.
 * @property {{name: string, ms: number}[]} waits  What it was blocked in: the function that waits.
 * @property {HotspotThread[]} threads      Every thread sampled, by busyMs.
 * @property {HotspotGpu} [gpu]             When the GPU did anything timed.
 * @property {string} text                  The report to read.
 * @property {HotspotComparison} [comparison]  With `against`.
 */

/**
 * @typedef {Object} HotspotPhase
 * @property {string} name    'events', 'control', 'misc', 'input', 'tick', 'script', 'scene' (the 3D
 *                            scenes, the CPU side), 'style', 'layout', 'record', 'composite', 'present',
 *                            'pacing' (the wait for the next frame), 'gc', 'capture' (a screenshot or a
 *                            pixel read), 'outside a frame'. Layout a script's read forced is 'style'
 *                            and 'layout', not 'script'.
 * @property {number} ms
 * @property {number} waitMs  Of ms, not running.
 * @property {{name: string, ms: number}[]} top  The functions running most in it.
 */

/**
 * One row a function, whatever tiers it ran in.
 * @typedef {Object} HotspotFunction
 * @property {string} name
 * @property {'js'|'native'} kind
 * @property {string} [file]    A JS function's source file.
 * @property {number} [line]    The line it is defined at.
 * @property {string} [tiers]   A JS function's, most time first: 'tier 2 81%, interpreter 19%'.
 * @property {string} [module]  A native one's image.
 * @property {string} [note]    Why the baseline JIT does not compile it, when it does not.
 * @property {number} selfMs    Running, in it itself.
 * @property {number} totalMs   In it and what it called, running or blocked.
 */

/**
 * @typedef {Object} HotspotLine
 * @property {string} file
 * @property {number} line
 * @property {string} function
 * @property {string} source    The line's text, '' where its file cannot be read.
 * @property {number} ms        With this the innermost JavaScript line, what it called in the engine included.
 * @property {number} engineMs  Of ms, in the engine.
 */

/**
 * @typedef {Object} HotspotPath
 * @property {number} depth     Its place in the tree: under the last path one less deep.
 * @property {string[]} frames  Functions called one by the next, outermost first.
 * @property {number} totalMs
 * @property {number} selfMs    In the last of them itself.
 */

/**
 * @typedef {Object} HotspotThread
 * @property {number} id
 * @property {string} kind  'main' | 'worker' | 'other'.
 * @property {string} name
 * @property {number} busyMs
 * @property {number} waitMs
 * @property {{name: string, ms: number}[]} top
 */

/**
 * @typedef {Object} HotspotGpu
 * @property {number} renders    3D scene renders whose time was read, at most one a frame.
 * @property {number} meanMs     Of a render.
 * @property {number} maxMs
 * @property {number} presentMs  The newest present's; -1 not known.
 * @property {{name: string, ms: number}[]} passes   The last render's passes.
 * @property {{name: string, ms: number}[]} compute  Its async compute stream's.
 * @property {{name: string, ms: number, dispatches: number}[]} kernels  bro.kernel's and the engine's own,
 *           over the profile. Empty when kernels were already being timed (perf.kernelTimes) as it began.
 */

/**
 * What changed, per frame when both profiles have frames, else per second of
 * the profile. A change has to be larger than the chance in the samples
 * (`noiseMs`) to be listed. Functions are matched by name and file, lines by
 * their text, so an edit elsewhere in the file moves nothing.
 *
 * @typedef {Object} HotspotComparison
 * @property {'frame'|'second'} per
 * @property {number} beforeMs  Running time.
 * @property {number} afterMs
 * @property {number} [beforeGpuMs]  A 3D scene render, where both have one.
 * @property {number} [afterGpuMs]
 * @property {HotspotChange[]} slower  By how much, most first.
 * @property {HotspotChange[]} faster
 * @property {string} text
 */

/**
 * @typedef {Object} HotspotChange
 * @property {string} what  'phase' | 'function' | 'line' | 'wait' | 'pass' | 'kernel'. A function's own
 *                          time is in its line's and its phase's too: one cause shows once in each.
 * @property {string} name
 * @property {number} beforeMs
 * @property {number} afterMs
 * @property {number} deltaMs
 * @property {number} noiseMs
 */

const profiler = {
  /**
   * Runs `body` under a profile and says where the time went: `.text` to read,
   * the rest as data. `body` runs to its end before this returns, so what a
   * promise it made does later is not in the profile: headless, step time
   * inside it (advanceTime, runFrames); in a window use `bro-ctl profile`.
   * If `body` throws, the profile is discarded and the error rethrown.
   *
   *   console.log(bro.profiler.hotspots(() => advanceTime(2000)).text);
   *
   *   // Before an edit, and after it:
   *   bro.profiler.hotspots(work, { json: 'before.json' });
   *   console.log(bro.profiler.hotspots(work, { against: 'before.json' }).comparison.text);
   *
   * @param {() => void} body
   * @param {HotspotOptions} [opts]
   * @returns {HotspotReport}
   */
  hotspots(body, opts) {},

  /**
   * What got slower, and faster, from one profile to a later one.
   * @param {HotspotReport|string} before  A report, or the path of a kept one's JSON.
   * @param {HotspotReport|string} after
   * @returns {HotspotComparison}
   */
  compare(before, after) {},

  /**
   * Starts a profile. Throws if one is running, if an option is invalid, or on
   * a platform without the sampler.
   * @param {ProfilerStartOptions} [opts]
   */
  start(opts) {},

  /**
   * Stops the running profile and returns it. Throws if none is running.
   * @param {ProfilerStopOptions} [opts]
   * @returns {ProfileResult}
   */
  stop(opts) {},

  /**
   * Starts, runs `body`, stops. The options are both start's and stop's. If
   * `body` throws, the profile is stopped and discarded and the error rethrown.
   * @param {() => void} body
   * @param {ProfilerStartOptions & ProfilerStopOptions} [opts]
   * @returns {ProfileResult}
   */
  profile(body, opts) {},

  /**
   * The main realm's JS heap as two bro.table Tables, after a collection
   * unless `{ collect: false }`. The DOM's unreachable node wrappers are swept
   * first so they are not counted as live (`sweepDom`, default: `collect`).
   *
   *   nodes: id, addr (u64), kind, kind_name, label, gen, self_bytes,
   *          external_bytes, total_bytes
   *   edges: src, dst, kind, weight
   *
   * Node 0 is the GC root (kind 0 'Root' nodes beneath it group the globals
   * and host roots). Retained sizes are its dominator tree:
   *
   *   const { nodes, edges } = bro.profiler.heapSnapshot();
   *   const retained = bro.table.createGraph(edges)
   *       .dominators(0, { nodes, selfWeightCol: 'self_bytes' });
   *
   * @param {{collect?: boolean, sweepDom?: boolean}} [opts]
   * @returns {{nodes: Table, edges: Table, stats: HeapSnapshotStats}}
   */
  heapSnapshot(opts) {},

  /**
   * Whether a profile is running: the script's, or the whole run's or bro-ctl's
   * (which stop() does not end). @type {boolean}
   */
  running: false,
};

/**
 * @typedef {Object} HeapSnapshotStats
 * @property {number} nodeCount
 * @property {number} edgeCount
 * @property {number} totalSelfBytes
 * @property {number} externalBytes
 * @property {number} youngUsedBytes
 * @property {number} oldUsedBytes
 * @property {number} committedBytes
 * @property {number} collectionCount
 * @property {number} captureMs        Time to sweep, collect and capture.
 */
