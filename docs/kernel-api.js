/**
 * @file docs/kernel-api.js
 * @summary Documentation and examples for the `bro.kernel` JavaScript API.
 *
 * `bro.kernel` compiles brokernel source (../brokernel, a WGSL-like kernel
 * language for world code: grids, stencils and typed stores as constructs,
 * FastNoise2's nodes as `std::noise`) and runs its kernels on the CPU: a
 * point kernel per call (a height for physics, the camera, placement), a
 * grid kernel over a grid of cells into typed arrays; and on the GPU: a grid
 * kernel dispatched on the engine's own Vulkan device over KernelBuffers
 * (section 6), its pixels shown in the page by a 'kernel' canvas (section
 * 8). One source compiles for the CPU and the GPU together. brokernel is the
 * one way an app programs the GPU; WebGL2 is there for web content.
 *
 * GPU code is f32. f64 is the CPU's: a kernel marked `@cpu` has no GPU build
 * and may use it (absolute positions on an Earth-radius world, a noise
 * lattice's cell); every other kernel is compiled for the GPU too, and f64 in
 * one is a compile error at the f64. Work about a large world is done in f64
 * on the CPU at an anchor near the work (a tile's centre, the camera) and
 * handed to the GPU as f32 offsets from it (tiles-api.js's batch table).
 *
 * Math is the hardware's fast path: on the GPU the driver may fuse and
 * reorder float arithmetic and the f32 transcendentals (sin, exp, pow,
 * inverse square root, ...) are the device's own; on the CPU multiply-adds
 * fuse into FMAs. So a kernel's two builds agree to a few f32 ulps, not to
 * the bit (brokernel README.md).
 *
 * Always built into `bro` and mounted in every realm (the page's and a
 * Worker's; `bro.kernel.available === true`). The GPU half is the main
 * thread's only: a Worker has `bro.kernel.gpu === false`.
 */

console.log('brokernel', bro.kernel.version);

// ============================================================================
// 1. Compiling: bro.kernel.compile(source, { file, modules, knobs, enableProbes }) -> KernelModule
// ============================================================================
//
// Every kernel of the source is compiled, synchronously. An import resolves
// against the standard library (`std::math`, `std::noise`, `std::filter`,
// `std::sphere`, `std::color`, `std::quat`, `std::hash`), the `modules` map given (`{ name: source }`),
// any modules registered via `bro.kernel.registerModule(name, source)`, and
// the app's module resolver installed via `bro.kernel.resolve(fn)` (which is
// also shared with scene shader hooks in `createMesh` / `createVolume` /
// `setShaderModule`). `file` names the source in diagnostics.
//
// `knobs` (`{ NAME: number }`) overrides `@knob const NAME: T = default;`
// constants at compile time; `kernel.knobs(overrides)` recompiles a kernel
// with new knob values in place, `mod.withKnobs(overrides)` makes a new
// module with them.
//
// `pub const` values declared in the module are exposed on `mod.consts`
// (`mod.consts.SEA_LEVEL`), `mod.knobs` the `@knob` ones as compiled, and
// `mod.fn(name)` gives a `pub fn` as a KernelFn (`eval` / `run` / `dispatch`
// / `probe` / `knobs`, batching the arguments passed as stores).
//
// `mod.file` is the file it was compiled as, `mod.imports` the modules it
// imported, directly or not (sorted names).
//
// bro.kernel.reload({ name: source }) -> [{ file, kernels }]
//   New sources for modules already compiled: every live module whose file
//   is one of the names, or that imported a module of one, recompiles with
//   them (every other module keeps the source it was compiled with), all of
//   them or none (the first compile error throws and nothing changes). Its
//   Kernels and KernelFns follow in place at their next use, a kernel's own
//   `knobs` kept; a registered module of a name takes the new source too, so
//   later compiles and scene hooks see it. Returns each module recompiled,
//   `kernels` the names whose code changed (their SPIR-V, or for a @cpu
//   kernel its lowered code), so a caller redoes only what those produced:
//
//     const text = readApp('relief.bk');
//     for (const { file, kernels } of bro.kernel.reload({ 'planet::relief': text }))
//         if (file === 'planet.bk' && kernels.length) cache.refresh();
//     scene.reloadShaders({ 'planet::relief': text });   // the hooks importing it
//
// A compile error throws an Error whose message is the formatted diagnostics
// and whose `diagnostics` is [{ severity, file, line, column, message }]
// (f64 reached from a kernel that is not @cpu is one, at the f64).
//
// On the main thread a compile runs on a thread of its own while the window
// keeps answering. The script still waits for it. A module the compile needs
// from `bro.kernel.resolve` is asked of the resolver on the main thread. The
// same applies to `withKnobs`, `knobs`, `fn` and `reload`. A Worker compiles
// inline.
//
// bro.kernel.compileAsync(source, opts) -> Promise<KernelModule>
//   `compile` without the wait: it takes the same options and resolves to
//   the same module. It rejects with the same Error `compile` would throw,
//   bad arguments included. It starts at once, so any number compile in
//   parallel, and settles in a frame. Headless settles every pending one in
//   the frame after it was asked for. Start a world's kernels together and
//   await them:
//
//     const [relief, climate] = await Promise.all(
//         ['relief.bk', 'climate.bk'].map((f) => bro.kernel.compileAsync(read(f), { file: f, modules })));
//
// Compiles are cached on disk (docs/code-cache.md "Kernel cache"). A launch
// with unchanged sources takes each from the cache, with the same result.
//
// A @cpu kernel's CPU build (lowered and compiled to machine code, which the
// cache holds after the first launch that made it) starts on a thread of its own as its compile ends, on
// the page thread and with compileAsync alike: the module comes back without
// waiting for it. Its first eval or run (or cpuLanes read) waits for it as a
// compile waits, the window answering; a large kernel takes a second or more.
// That wait blocks the page's frame: a page that would go on drawing while
// it is made awaits the module's cpuReady() first.
//
// module.cpuReady() -> Promise<void>
//   Settles once every @cpu kernel of the module has its CPU build (at once
//   when it has none, or they are built); the frames go on meanwhile.
//   Headless settles it in the frame after it was asked for.
//
//     const m = await bro.kernel.compileAsync(source, { file, modules });
//     await m.cpuReady();          // m's evals and runs no longer wait
//
// kernel.cpuReady() -> Promise<void>
//   The same for one kernel, whichever it was built for: a kernel built for
//   the GPU has no CPU build until it is run or eval'd on the CPU, and this
//   makes it on a thread of its own, the frames going on meanwhile.
//
//     await m.step.cpuReady();     // step.run(...) on host arrays no longer waits

const mod = bro.kernel.compile(`
    import std::noise::*;
    from world::shape import ridge;

    @knob const AMP: f32 = 1.0;
    pub const SEA_LEVEL: f32 = 0.0;

    // A point kernel: no grid; called once per position. f64 positions far
    // from the origin: a @cpu kernel, with no GPU build.
    @kernel @cpu
    fn k_height(x: f64, y: f64, z: f64, seed: i32) -> f32 {
        let p = vec3<f64>(x, y, z) * 0.0005;
        return AMP * ridge(fbm_simplex<f64, 3>(p, 6, 2.0, 0.5, 0.0, seed) as f32);
    }

    // A grid kernel: one invocation per cell of a 2D grid.
    @kernel @grid(2)
    fn k_smooth(g: grid<2>, src: stencil<f32, 2>, out: write_store<f32, 2>) {
        let x = g.x();
        let y = g.y();
        out[x, y] = (src[-1, 0] + src[1, 0] + src[0, -1] + src[0, 1]) * 0.25;
    }

    // A grid kernel returning a value per cell.
    @kernel @grid(1)
    fn k_lookup(g: grid<1>, table: read_store<f32, 1>, idx: read_store<i32, 1>) -> f32 {
        return table[idx[g.x()]];
    }
`, {
    file: 'terrain.bk',
    modules: {
        'world::shape': `
            module world::shape;
            pub fn ridge(v: f32) -> f32 { return 1.0 - abs(v); }
        `,
    },
    knobs: { AMP: 1.5 },
});

mod.kernels;                    // ['k_height', 'k_smooth', 'k_lookup']
mod.consts;                     // { SEA_LEVEL: 0 }
const height = mod.kernel('k_height');   // a Kernel; throws for an unknown name

// ============================================================================
// 2. A Kernel's description, knobs, probes, and stats
// ============================================================================

height.name;        // 'k_height'
height.gridDim;     // 0 for a point kernel, 1 to 3 for a grid kernel
height.returns;     // 'f32', or null for a kernel that returns nothing
height.cpuLanes;    // cells a grid kernel's CPU build computes at once (8 or 4 with AVX2, else 1);
                    // a kernel built for the GPU makes its CPU build when first run, eval'd or read here
height.params;      // what a call passes, in order (the grid parameter is not passed):
// [{ name: 'x', kind: 'scalar', type: 'f64' }, ..., { name: 'seed', kind: 'scalar', type: 'i32' }]
// A store's entry also has `access` ('read' | 'write' | 'read_write'), `dimension`,
// and `cells`: the grid axes the kernel accesses it at (below), 0 for none.

// kernel.stats() -> { spirvBytes, instructions, arithmetic, samples, loads,
//                     stores, branches, loops, functions: [{ name, self, total, share }],
//                     executables: [{ name, description, stats }] }
//   Static SPIR-V instruction breakdown, plus the stage by source function:
//   every call is inlined, so each function's `self` counts the instructions
//   its own body built, `total` adds its callees', `share` is total over the
//   whole stage; largest total first, the kernel itself (everything) first of
//   all. Plus hardware
//   pipeline executable statistics (registers, spills, etc.) when VK_KHR_pipeline_executable_properties
//   is supported by the GPU.
//
// kernel.knobs(overrides)
//   Recompiles the kernel in place with updated `@knob const` values (kept
//   across bro.kernel.reload).
//
// kernel.probe(coord, grid, ...args) -> { [probeName]: number | number[] }
//   Runs the kernel with `probe("name", expr)` instrumentation active and
//   returns the probed values at `coord` (x, [x, y], or [x, y, z]).

// ============================================================================
// 3. kernel.eval(...args): a point kernel at one point, on the CPU
// ============================================================================
//
// Arguments are positional, one per parameter: a number for a scalar (a
// BigInt also works for i64 / u64), an array of numbers for a vector
// (or a typed array of its bytes), a typed array of its bytes for a struct.
// The return is a number (a bool for bool), or an array of numbers for a
// vector or struct return.

const h = height.eval(2293560.0, 3058080.0, 5096800.0, 1337);

// ============================================================================
// 4. kernel.run(grid, ...args): a grid kernel over a grid, on the CPU
// ============================================================================
//
// `grid` is a width, or [width, height] / [width, height, depth] (no more
// axes than the kernel's grid). A store argument is a typed array of the
// store's element type (Float32Array for f32, Float64Array for f64,
// Int32Array for i32 and bool, Uint32Array for u32, BigInt64Array /
// BigUint64Array for i64 / u64; any typed array, read as bytes, for a vector
// or struct element). A store is shaped like the grid: [x, y] is element
// y * width + x. Stores are read and written in place; a kernel that returns
// a value returns a new typed array with one value per cell (one per leaf
// for a vector return, a Uint8Array of bytes for a mixed struct).

const W = 256, H = 256;
const field = new Float32Array(W * H);
const smoothed = new Float32Array(W * H);
mod.kernel('k_smooth').run([W, H], field, smoothed);

const values = mod.kernel('k_lookup').run(4, new Float32Array([5, 6, 7]), new Int32Array([2, 0, 9, -1]));
// Float32Array [7, 5, 0, 0]

// ============================================================================
// 5. Stores never leave their bounds
// ============================================================================
//
// A kernel cannot read or write outside the typed arrays it is given:
// - An access at the grid's cells (a stencil read, or an index of the cell's
//   own coordinates: g.x(), g.y(), g.z() in their places, g.linear_index()
//   into a 1D store) needs the store to hold the grid's cells over those axes
//   (the param's `cells`); a smaller one makes run() throw, naming it.
// - Any other index is bounded where it is used: outside the store a read is
//   zero and a write does nothing (k_lookup's 9 and -1 above). An element of
//   a `buffer<T>` / `read_buffer<T>` at a binding is the same.
// - An index into an array or a vector (local, `shared`, or a field of an
//   element) is held to its elements: below them is the first, past them the
//   last.
//
// Arguments by name: wherever a kernel takes its arguments (eval, run,
// dispatch, dispatchCounted, bind, probe, check, probeIf, compareCpuGpu, and
// a KernelFn's), one plain object of them by parameter name may stand for
// them all, in any order:
//
//   k_fill.dispatch([n], { src, dst, gain: 2, bias: 1 });
//   k_fill.compareCpuGpu([n], { src, dst, gain: 2, bias: 1 }, { absTol: 1e-6 });
//   const floor = kFloorPt.bind({ radius: R, seed, shaping });  // the rest are holes,
//   floor(x, y, z);                                             // filled in order
//
// A name the kernel does not take, a parameter left out (except in bind),
// and the grid's own parameter named are TypeErrors naming the parameters
// the kernel takes. The object is names when every key is a parameter's
// name; when its keys are instead the fields of the kernel's first
// parameter, a struct, it is that struct (`kStep.bind({ gain, bias })`
// pins `p: Params`); `{ p: {...} }` names it.
//
// Errors: a wrong argument count, a non-number for a scalar, a fraction (or
// NaN or infinity) for an integer scalar ("'n' is i32 and takes an integer,
// got 1.7"; it is never truncated) or a typed array of the wrong element type
// for a store throws a TypeError; eval() of a grid kernel or run() of a point
// kernel throws a TypeError naming the other; a store too small for the grid
// throws an Error.

// ============================================================================
// 6. The GPU: bro.kernel.createBuffer() and kernel.dispatch(grid, ...args)
// ============================================================================
//
// `bro.kernel.gpu` is true once the engine's Vulkan device is up (it can
// reach buffers by address and compute in 64-bit integers). The work runs in
// the engine's graphics stream, in the order it is asked for, before any
// later frame's draws. A @cpu kernel has no GPU build: its dispatch throws.
//
// bro.kernel.createBuffer(byteLength | typedArray) -> KernelBuffer: GPU
// memory, reading zero, or holding the typed array's bytes. A KernelBuffer is
// untyped bytes; a store's elements are its byteLength / the element size.
//   buffer.byteLength
//   buffer.write(typedArray, byteOffset = 0)   // copied now, lands before later dispatches
//   buffer.read(typedArray, byteOffset = 0)    // fills it after every dispatch so far
//                                              // (blocks until they are done); returns it
//   buffer.readLater(byteOffset = 0, byteLength = rest) -> KernelReadback
//                                              // the same bytes, copied without waiting:
//     readback.ready                           // true once the GPU has made the copy
//     readback.byteLength
//     readback.read(typedArray)                // fills it from the copy's start; null until ready
//     readback.release()                       // drops its host memory now (else at collection)
//   buffer.destroy()                           // releases its GPU memory once in-flight work finishes;
//                                              // any later use of the buffer throws
//
// kernel.dispatch(grid, ...args) takes run()'s arguments with a KernelBuffer
// for each store. A kernel that returns a value returns a new KernelBuffer of
// one value per cell, laid out as run()'s typed array; one that returns
// nothing returns undefined. Stores are bounded as on the CPU (section 5).
// Each dispatch sees every earlier one's writes, and dispatches that touch
// no common bytes (neither writes what the other reads or writes) run side
// by side on the GPU: a stream waits only where a store's range, or a
// buffer's write or read, meets one written (or, for a write, read) since
// its last wait. Many small independent dispatches therefore cost about
// their longest, not their sum; a kernel with image, sampler, uniform or
// bound-buffer parameters waits for everything before it, and everything
// after waits for it.
//
// A scene draws from a KernelBuffer in place, with no read back: a node's
// custom shader declares `@binding(4, 14) var heights: read_buffer<f32>;`
// and the node binds the buffer with setShaderBuffer('heights', buffer)
// (scene-nodes-api.js).
// What is dispatched before a frame is what that frame draws.

if (bro.kernel.gpu) {
    const fieldBuf = bro.kernel.createBuffer(field);          // its bytes, on the GPU
    const smoothBuf = bro.kernel.createBuffer(W * H * 4);     // reads zero
    const smooth = mod.kernel('k_smooth');
    smooth.dispatch([W, H], fieldBuf, smoothBuf);
    smooth.dispatch([W, H], smoothBuf, fieldBuf);             // runs after the first
    fieldBuf.read(smoothed);                                  // both done

    const looked = mod.kernel('k_lookup').dispatch(4,
        bro.kernel.createBuffer(new Float32Array([5, 6, 7])),
        bro.kernel.createBuffer(new Int32Array([2, 0, 9, -1])));
    looked.read(new Float32Array(4));                         // [7, 5, 0, 0]
}

// kernel.dispatchCounted(counts, byteOffset, grid, ...args) is dispatch(grid,
// ...args) run over as many thread groups as the GPU finds in `counts` when
// the dispatch runs: three u32 (x, y, z groups) at byteOffset of that
// KernelBuffer, which an earlier dispatch may have written. So a pass over a
// list a kernel built costs what the list holds, with no read back to script
// for its length. A group is kernel.localSize threads along x; the kernel is
// told it has `grid` (the most it could be), so it bounds its own work by the
// count it reads. Not on zero-copy bro.tensor buffers.
{
    const listed = bro.kernel.compile(`
        @kernel @grid(1)
        fn k_list(g: grid<1>, IN: read_store<f32, 1>, N: rw_store<i32, 1>, L: write_store<i32, 1>) {
            if (IN[g.x()] > 0.0) { L[N.atomic_add(0, 1)] = g.x(); }
        }
        // (The groups a pass over the list takes, of ls threads.)
        @kernel @grid(1)
        fn k_groups(g: grid<1>, N: read_store<i32, 1>, G: write_store<i32, 1>, ls: i32) {
            G[0] = (N[0] + ls - 1) / ls; G[1] = 1; G[2] = 1;
        }
        @kernel @grid(1)
        fn k_double(g: grid<1>, N: read_store<i32, 1>, L: read_store<i32, 1>, IN: rw_store<f32, 1>) {
            if (g.x() >= N[0]) { return; }
            IN[L[g.x()]] = IN[L[g.x()]] * 2.0;
        }`);
    const M = 4096, values = bro.kernel.createBuffer(new Float32Array(M).fill(1));
    const count = bro.kernel.createBuffer(4), list = bro.kernel.createBuffer(4 * M), groups = bro.kernel.createBuffer(12);
    const double = listed.kernel('k_double');
    listed.kernel('k_list').dispatch(M, values, count, list);
    listed.kernel('k_groups').dispatch(1, count, groups, double.localSize);
    double.dispatchCounted(groups, 0, M, count, list, values);   // over the listed ones only
}

// Errors: a typed array where a KernelBuffer goes, dispatch() of a point
// kernel, or a read / write outside the buffer (RangeError) throws; a kernel
// the device cannot run (a capability it lacks) throws an Error naming it.

// ============================================================================
// 7. bro.kernel.background(fn) -> BackgroundJob: work between the frames
// ============================================================================
//
// fn() is called at once, and every dispatch, write and createBuffer it makes
// goes to the background stream (render::VulkanCompute::beginBackground):
// held until the frame's GPU work is all submitted (its present, or at the
// latest the next frame's start), then run on the GPU's async compute queue
// (in order on the graphics queue where the device has none) after
// everything submitted before it, in order with earlier background jobs: in
// the time the frame leaves before the next one, not beside its draws. For
// work whose results are wanted frames later, not this frame: a world's
// field rebuilt into the half of a double buffer it does not draw from. A
// few small dependent dispatches are far from filling the GPU, so in the
// frame's own stream they lengthen the frame by all of their latency. (A
// tile cache's production runs here already, tiles-api.js.) A job may take
// many frames (a world's rivers built at start, thousands of dispatches):
// on an async queue the frames go on beside it, wait for it nowhere, and the
// page polls `done` each frame. Its work goes to the GPU 64 dispatches a
// submission, in order, as the frame's own stream does: one submission of
// thousands would run past the OS's GPU watchdog (about 2 s on Windows) and
// lose the device.
//
//   job.done   true once the GPU has done the job's work; from the read that
//              finds it true, the frames read what it wrote (the graphics
//              queue waits for it, a wait already passed)
//
// Until done, nothing may rewrite a buffer the job's kernels read (write it,
// or dispatch into it outside the job), nor read what they write: the GPU
// may still be at it a frame later. A buffer read() inside fn waits for the
// job's work so far. fn's throw is rethrown (what it recorded still runs); a
// job inside a job, and TileCache.update inside one, throw a TypeError.
// perf.kernelTimes lists its kernels as "<kernel> (background)".

if (bro.kernel.gpu) {
    const source = bro.kernel.createBuffer(field);
    const fields = [bro.kernel.createBuffer(W * H * 4), bro.kernel.createBuffer(W * H * 4)];
    let front = 0, job = null;
    // A frame: start a rebuild into the back half when wanted, and swap once
    // it is done; the scene draws fields[front] meanwhile.
    function frame(wanted) {
        if (!job && wanted) {
            const back = fields[1 - front];
            job = bro.kernel.background(() => mod.kernel('k_smooth').dispatch([W, H], source, back));
        }
        if (job && job.done) {
            front = 1 - front;   // node.setShaderBuffer('u_field', fields[front])
            job = null;
        }
    }
}

// ============================================================================
// 8. canvas.getContext('kernel'): a KernelBuffer shown in the page
// ============================================================================
//
// A <canvas> whose context is 'kernel' shows the pixels of a KernelBuffer: an
// app's own 2D GPU drawing (bro.image.gpu's colormap and fbm2D are made this
// way, image-gpu-api.js). Nothing is read back: present() records a store of
// the buffer's texels into the image the canvas's compositor layer samples
// (a compute pass, at the GPU's bandwidth), in the graphics stream after
// every dispatch so far, and the next frame shows it.
// The canvas keeps showing it until the next present.
//
//   ctx.canvas
//   ctx.present(bufferOrTensor, { format = 'rgba8', byteOffset = 0 })
//
// `bufferOrTensor` accepts a KernelBuffer, KernelBufferView, or GpuTensor
// (`[w*h, 4]` FP32 auto-selects `'rgba32f'`, `[w*h, 4]` INT8/u8 selects `'rgba8'`).
// GPU-resident GpuTensors copy via external-memory D2D (Vulkan/CUDA) or UMA
// without a CPU round-trip when supported.
//
// The buffer holds canvas.width × canvas.height texels from byteOffset (a
// multiple of the texel's size), rows top to bottom, packed tight (a grid
// kernel's [x, y] store over the canvas's size): 'rgba8' is one u32 a pixel,
// `r | g << 8 | b << 16 | a << 24`; 'rgba32f' a vec4<f32>. Colour is
// premultiplied by alpha. The texels are taken at present(), so the buffer
// may be dispatched into again at once.
//
// Zero-copy Worker integration: any TypedArray view passed to `write` /
// `createBuffer` / `dispatch` may be backed by a `SharedArrayBuffer`, allowing
// a Worker to populate vertex/field data directly without structured-clone
// copies; guard concurrent Worker writes with double-buffering + `Atomics`.
//
// Main thread only, like the GPU half; null in an <appview> and on a canvas
// that has another context (and the other contexts are null on it).
// Errors: a non-KernelBuffer or an unknown format throws a TypeError; texels
// past the buffer's end or a bad byteOffset (negative, fractional, not a
// whole texel) a RangeError; present() inside
// bro.kernel.background a TypeError (the copy belongs to the frame).

if (bro.kernel.gpu) {
    const draw = bro.kernel.compile(`
        @kernel @grid(2)
        fn k_rings(g: grid<2>, out: write_store<u32, 2>, t: f32) {
            let d = length(vec2<f32>(g.x() as f32 - 160.0, g.y() as f32 - 120.0));
            let v = (sin(d * 0.1 - t) * 0.5 + 0.5) * 255.0;
            out[g.x(), g.y()] = (v as u32) | ((v as u32) << 8u) | (255u << 16u) | (255u << 24u);
        }
    `).kernel('k_rings');
    const canvas = document.querySelector('canvas');   // width 320, height 240
    const ctx = canvas.getContext('kernel');
    const pixels = bro.kernel.createBuffer(320 * 240 * 4);
    function tick(ms) {
        draw.dispatch([320, 240], pixels, ms * 0.004);
        ctx.present(pixels);
        requestAnimationFrame(tick);
    }
    requestAnimationFrame(tick);
}

// ============================================================================
// 9. Structured Stores, mod.structView(), Dual-Residency Buffers & Native Export
// ============================================================================
//
// Kernels can read and write sub-fields/components/slices of store elements
// directly (e.g. `particles[i].pos += particles[i].vel * dt`, `particles[i].pos.xy`),
// respecting std430-compatible struct layout.
//
//   const view = mod.structView('StructName', typedArrayOrKernelBuffer);
//     view.byteStride / view.count / view.fields / view.bytes
//     view.get(index, fieldName)
//     view.set(index, fieldName, value)
//     view.getStruct(index) / view.setStruct(index, obj)
//     view.exportFieldNative(fieldName, 'bro.getPos')  // fast per-element getter/accessor native
//   const layout = mod.structLayout('Particle');        // { bytes, align, fields: [...] }
//
// Dual-residency KernelBuffers allow running on both CPU (`kernel.run`) and GPU
// (`kernel.dispatch`) with automatic coherence tracking:
//   bro.kernel.createBuffer(sizeOrTypedArray, { residency: 'gpu' | 'host' | 'shared' })
//   buffer.residency   // 'gpu' | 'host' | 'shared'
//   await buffer.readAsync(Float32Array)                // async GPU->host readback without stalling
//
// Batched GPU dispatches into a single GPU command submission:
//   bro.kernel.batch(() => { k1.dispatch(...); k2.dispatch(...); });
//
// Point/store/helper kernels can also be exported as direct Bronze native
// functions via JIT trampolines (callable from subsequent scripts / eval / new Function):
//   kernel.exportNative('bro.myFastFn')
// Written out like that it is the native itself. The object it is named on (here `bro`)
// also gets a function of that name, for a program that comes to it another way.
//
// `.bk` files can also be imported directly as ES modules (registering transitive
// dependencies and exporting `__source`, entry kernels via `.kernel()`, and `pub fn` via `.fn()`):
//   import mod, { k, fn, __source } from './sim.bk';
//
// Sandbox verification and hardening options:
//   const mod = bro.kernel.compile(src, { hardenSandbox: true, sandboxMaxLoopIterations: 100000 });
//   const sb = kernel.verifySandbox(); // { passed, proofTier, hardeningTier, globalBoundsProven }

// ============================================================================
// 10. Runtime @knobs & Differentiable Knobs (mod.knobGrad)
// ============================================================================
//
// Compile with `{ runtimeKnobs: true }` to update `@knob` values without
// recompiling SPIR-V or CPU machine code (`kernel.codeHash` stays unchanged):
//   mod.setKnobs({ KNOB: value, ... })      // mutates all kernels in module in place; returns mod
//   kernel.setKnobs({ KNOB: value, ... })   // mutates in place; returns kernel
//   kernel.knobs({ KNOB: value, ... })      // updates in place when runtimeKnobs is true
//
// Values set this way stay through `bro.kernel.reload()` (each knob the new
// code keeps, by name and type; a new knob starts at its default), and reach
// what was made from the kernel: recorded KernelGraphs at their next run,
// bro.dynamics kernel fields at the world's next use from script.
//
// Differentiate scalar outputs w.r.t. scalar/vector `@knob`s at compile time or
// runtime:
//   const gradFn = mod.knobGrad('fnName', 'KNOB_NAME');
//   const gradMap = mod.knobGrad('fnName', ['KNOB_A', 'KNOB_B']);
//
// Accumulate scalar/vector `@knob` gradients across a 1D/2D/3D grid into an f32
// `rw_store<f32, 1>` via `atomic_add` (compiled with `{ runtimeKnobs: true }`):
//   const gradGrid = mod.knobGradGrid('cellLossFn', ['A', 'B'], 1);
//   gradGrid.setKnobs({ A: 0.5, B: [1, 0, 0] });
//   gradGrid.run(N, targetArr, gradOut); // or .dispatch(...) on GPU
// Ask for every knob at once: from three values on it is one reverse sweep, whose cost hardly
// grows with their number. (A function `vjp` refuses gets a forward pass for each value.)
//
// Reverse-mode VJP (buffer & `@knob` adjoints in one backward sweep):
//   const vjpLoss = mod.vjp('cellLossFn', { stores: ['u'], knobs: ['W'], gridDim: 1 });
//   // Grid-to-scalar (`-> f32`): takes original params, seed (f32), _d_store(s), [gradKnobs]
//   vjpLoss.dispatch(N, bufU, 1.0, bufDU, bufGradKnobs);
//
//   const vjpStep = mod.vjp('stepPde', { stores: ['u_in'], knobs: ['DIFF'], gridDim: 1 });
//   // Store-to-store (`write_store` outputs replaced by `_d_out: read_store` cotangents):
//   vjpStep.dispatch(N, bufU0, N, bufDU1, bufDU0, bufGradKnobs);
// It throws, naming the line, for what it cannot follow: `break`, `continue` or `return` inside
// a loop, and a struct or an `&mut` argument that carries the gradient.
//
// Formal AD verification, second-order MIR HVP, and cross-boundary fusion:
//   const cert = mod.verifyAd('fnName', { domainMin: -10, domainMax: 10, emitSmt2: true });
//   // { ok, dualityProven, nanSafe, raceFree, raceStatus, queriesProven, dualityMethod,
//   //   nanMethod, raceDetail, domainMin, domainMax, smt2 (with emitSmt2), diagnostic }
//   // dualityProven and nanSafe hold for active inputs in [domainMin, domainMax] (default [-4, 4]).
//   // Hessian-vector product of a scalar function f(x, y): [x, y, vx, vy] in, [Hv_x, Hv_y] out.
//   const hv = mod.mirHvp('fnName', [x, y, vx, vy]);
//   // The ops run on what is read from prologueStore and on what is written to epilogueStore.
//   const fusedMod = mod.fuse('fnName', {
//     fusedName: 'fnNameFused',
//     prologueStore: 'src', prologueOps: ['silu'],
//     epilogueStore: 'dst', epilogueOps: [{ op: 'mul', scalar: 2.0 }, { op: 'add', scalar: 0.5 }],
//   });
// vjp, verifyAd, fuse, prove and repairKnobs throw a TypeError on an option they do not take.

// ============================================================================
// 11. Formal SPIR-V Verification & Multi-Target Emission (MSL / PTX)
// ============================================================================
//
//   const report = kernel.verify();
//     // { spirvParsed, memorySafe, barrierUniform,
//     //   globalBoundsProven, proofTier,
//     //   sharedAccessesProven, globalAccessesProven, barriersProven,
//     //   violations, diagnostic }
//
//   const mod = bro.kernel.compile(src, { emitMsl: true, emitPtx: true, emitSpirvDisassembly: true });
//   kernel.msl / kernel.mslEntry / kernel.ptx / kernel.spirvDisassembly
//
// Value proofs: kernel.prove(options) (and a KernelFn's, mod.fn(name).prove)
// runs the kernel symbolically (loops
// unrolled to `unroll`) over every input inside its domain. Each place it can
// make a NaN or an infinity from finite operands, divide by zero, or convert a
// float that does not fit an integer is then a site: proven (no input reaches
// it), a counterexample (an input that does, checked by evaluating the kernel
// there), or unknown (neither within the budget). A site is checked where the
// bad value is made: its operands are assumed finite. The ranges of the floats
// it returns and stores come back too. Point, grid and GPU kernels and vertex /
// fragment stages all prove; a fragment's dpdx / dpdy are bounded by
// `derivative`, frag_coord is a screen position. A stage's @location inputs
// are named `in<location>.<lane>` ('in0.x'; bound 'in0' for every lane) and
// take `floats` / `ints`; vertex_index / instance_index are [0, 2^24]. A
// compute stage with a declared @workgroup_size has local_id.<axis> in
// [0, size), workgroup_id.<axis> in [0, 65535] and global_id.x below 65536
// workgroups; a value only one arm of a select takes (`x > 0.0 ? log2(x) :
// -1.0`) is checked where that arm is. Stage
// outputs, frag depth and buffer / image / shared stores are where values
// leave: a later read of what was stored takes `loaded`, not the value
// stored (listed in unmodelledCalls).
//
//   const r = kernel.prove({
//     floats: [-4000, 4000],       // every float parameter (default [-1e6, 1e6])
//     ints: [0, 1000],             // every integer parameter
//     loaded: [-4000, 4000],       // floats read from stores, buffers, textures
//     derivative: [-1, 1],         // dpdx / dpdy
//     gridExtent: [1, 4096],       // a grid kernel's width / height / depth
//     bounds: {                    // by name, [lo, hi]
//       'cell': [0, 255],          // a parameter's leaf, or a whole parameter ('v')
//       'params.city.w': [8, 8],   // a uniform's field
//       'segs.z': [0, 1],          // a buffer's field, every element ('segs[3].z' one)
//       'dpdx': [-0.1, 0.1],
//       'in0': [0, 1],             // a stage input (@location(0)), every lane
//     },
//     unroll: 4, budgetMs: 10000, queryMs: 200, maxBoxes: 256,
//   });
//   // { supported, diagnostic, loopsTruncated, sites, proven, counterexamples,
//   //   unknown, ms, unmodelledCalls,
//   //   findings: [{ kind,          // 'nan' | 'div-zero' | 'overflow' | 'int-div-zero' | 'float-to-int'
//   //                status,        // 'counterexample' | 'unknown' (proven sites are only counted)
//   //                op, file, line, column,
//   //                inlined,       // ['sstep (terrain_produce.bk:66)', ...], innermost first
//   //                counterexample: [{ name, value }], operands, result, detail }],
//   //   outputs: [{ name, file, line, lo, hi, mayBeNaN }] }
//
// A counterexample in a helper proved on its own is a precondition its callers
// must keep (divide by a width that is never 0); `brokernel-check --prove`
// runs the same proof over .bk files and prints helpers that way.
// When compiled with `{ runtimeKnobs: true }`, `kernel.prove()` reads the live
// runtime `@knob` values updated via `mod.setKnobs(...)` without recompiling.
//
// CEGIS proof-guided knob repair: `mod.repairKnobs(fnName, opts)` alternates
// `kernel.prove()` (finding counterexamples where a hazard or `outputBounds`
// fails) with Brass AD gradient updates over the named scalar `f32` `@knob`s
// (eliminating hazards lexicographically before optimizing `outputBounds`
// across poles), keeping a minimal perturbation from the initial knobs until
// every counterexample is eliminated and the prover returns PROVEN (0 findings,
// outputs inside bounds).
// All `kernel.prove()` options (`floats`, `ints`, `loaded`, `bounds`, `unroll`,
// `budgetMs`, `queryMs`, `maxBoxes`) are accepted at the top level of `opts`:
//
//   const rep = mod.repairKnobs('safe_step', {
//     floats: [-10, 10],              // prove() options live at the top level
//     bounds: { x: [-5, 5] },
//     knobs: ['SCALE', 'EPS'],        // @knob names to repair (default: all scalar f32 knobs)
//     knobBounds: { SCALE: [0.1, 10], EPS: [0.0, 1.0] },
//     outputBounds: { return: [-1.0, 1.0] }, // map of output name -> [lo, hi]
//     maxIters: 8, innerSteps: 24, lr: 0.25, margin: 0.05,
//     regularization: 1e-3, requireNoHazards: true, apply: true,
//   });
//   // { proven, ok, supported, iterations, counterexamplesSeen,
//   //   initialKnobs, knobs, proof, diagnostic }

// ============================================================================
// 12. Runtime Telemetry (`telemetry(slot, val)`) & Domain Stdlibs
// ============================================================================
//
// Compile with `{ telemetrySlots: N }` (N > 0) to record per-invocation f32 values:
//   kernel.telemetrySlots
//   kernel.setTelemetry(float32ArrayOrKernelBufferOrNull)
//
// Additional built-in domain stdlib modules:
//   import std::quat;    // DualQuat, q_id, q_conj, q_mul, q_rot, q_slerp, q_from_axis_angle, q_from_mat3_rows, dq_from_pose, dq_transform
//   import std::hash;    // pcg, mix32, hash11, hash21, hash31, hash33, hash34
//   import std::dsp;     // db_to_lin, lin_to_db, one_pole, soft_clip, tanh_sat, phasor_step, biquad_*, adsr_envelope
//   import std::image;   // srgb_to_linear[3], linear_to_srgb[3], luma709, premultiply, unpremultiply, aces_tonemap, box_blur_3x3, sobel_mag_3x3
//   import std::sim;     // body_state, symplectic_euler_step, verlet_step, spring_force, sdf_circle, sdf_aabb, collide_circle_boundary
//   import std::fuzzy;   // truths in [0, 1]: gt, lt (logistic of the difference over a width; width 0 is the
//                        // hard comparison), gt_ratio, lt_ratio (in log units), between, both, either, invert,
//                        // pick (soft if), sigmoid, logit, bce. A rule written with them has knob gradients
//                        // everywhere, so its thresholds and widths fit to labels through knobGradGrid:
//
// Helper function references & vector ergonomics:
//   - Pass-by-reference on helper functions (zero-copy `alloca` aliasing for large structs/arrays):
//       fn update(p: &mut Pose, k: &Key) { p.q[k.idx] = k.val; }
//       update(&mut pose, &key);
//   - Dynamic vector indexing (`v[i]` read and `v[i] = x` write) and vector cast constructors (`vec3<f32>(vi)`).
//
//     @knob const PUSH: f32 = 1.0;
//     @knob const W: f32 = 0.0;           // 0: the exact hard rule
//     pub fn tips(push: f32, heavy: f32) -> f32 {
//         return fuzzy::pick(fuzzy::gt(heavy, 0.5, W), 0.0, fuzzy::gt_ratio(push, PUSH, W));
//     }
//     pub fn cell_loss(g: grid<1>, xs: read_store<f32, 1>, ys: read_store<f32, 1>) -> f32 {
//         let i = g.x();
//         return fuzzy::bce(tips(xs[i * 2], xs[i * 2 + 1]), ys[i]);
//     }
//     // mod.knobGradGrid('cell_loss', ['PUSH', 'W'], 1).setKnobs({PUSH, W}).run(N, xs, ys, grads)

// ============================================================================
// 13. Tensor Interop (`bro.tensor` <-> `bro.kernel`)
// ============================================================================
//
//   const buf = bro.kernel.fromTensor(gpuTensor); // zero-copy Vulkan BDA / CPU host wrap (pass { copy: true } or { residency } to stage via D2D/UMA)
//   const ten = bro.kernel.toTensor(buf, [rows, cols], { dtype: 'f32', device: 'vulkan' }); // D2D external-memory or UMA copy from GPU KernelBuffer
//   bro.kernel.copyToTensor(buf, gpuTensor);      // in-place GPU-resident D2D / UMA copy
//   bro.kernel.copyFromTensor(gpuTensor, buf);    // in-place GPU-resident D2D / UMA copy
//
// Zero-copy dispatch directly over GpuTensor storage (no staging copies),
// including automatic parameter spilling past 128B into BDA parameter buffers:
//   bro.kernel.dispatchTensors(kernel, gridShape, ...args);
//   bro.kernel.dispatchTensorsVerified(kernel, gridShape, ...args); // runs sandbox verification before dispatch
//   // Runs on CPU, Vulkan (BDA push constants), CUDA, and Metal tensor backends.

// ============================================================================
// 14. Enums, Nominal Newtypes, sizeof/offsetof & registerConstants
// ============================================================================
//
// Typed enums, zero-cost nominal newtypes (`newtype Meters = f32;`), and
// compile-time byte layout queries (`sizeof(T)`, `offsetof(S, field[.sub])`,
// `std430_sizeof`, `std430_offsetof`, `std140_sizeof`, `std140_offsetof`):
//
//   enum Biome : i32 { Plains = 0, Forest, Highland = 10 }
//   newtype Meters = f32;
//   let m = Meters(42.0);        // construct
//   let raw = m.0;               // or `m as f32` unwrap; `Meters + f32` is a compile error
//
// Reflected on modules:
//   mod.enums                    // { Biome: { Plains: 0, Forest: 1, Highland: 10 } }
//
// Direct constant/enum module registration (without string templates):
//   bro.kernel.registerConstants('sim::cfg', {
//       TILE_N: ['i32', 64],
//       GRAV: 9.81,
//       Mode: { __enum: 'i32', Fast: 0, Accurate: 1 },
//   });

// ============================================================================
// 15. CPU/GPU Parity (compareCpuGpu)
// ============================================================================
//
//   const rep = kernel.compareCpuGpu([W, H], outBuf, { relTol: 1e-5, absTol: 1e-6, ulpTol: 16 });
//   // { ok, ranGpu, elementsCompared, maxAbsDiff, maxRelDiff, maxUlpDiff,
//   //   worstCoord: [x, y, z], cpuVal, gpuVal, message }

// ============================================================================
// 16. Runtime Assertions (check, trapNonFinite) & Conditional Probing (probeIf)
// ============================================================================
//
//   // In .bk:
//   check("positive_depth", depth >= 0.0);
//   let v = probe_if("steep_cell", slope > 1.0, vec2<f32>(depth, slope));
//
// Compile with `{ enableChecks: true, trapNonFinite: true }` or call
// `kernel.check(...)` directly (auto-compiles checked variant if needed):
//   const chk = kernel.check([W, H], outBuf, { gpu: false, trapNonFinite: true });
//   // { ok, kind: null | 'check' | 'non_finite', coord: [x, y, z], label, value, message }
//
// Gather the first `maxSamples` invocations where `cond` is true:
//   const hits = kernel.probeIf([W, H], outBuf, { gpu: false, maxSamples: 32 });
//   // [{ coord: [x, y, z], label, value }]
//
// ============================================================================
// 17. Recorded GPU Command Graphs (bro.kernel.record) & SIMD Point Batching
// ============================================================================
//
// Record a sequence of void GPU `dispatch()`, `dispatchCounted()`, and
// `KernelBuffer.write()` calls into a reusable `KernelGraph` with pre-validated
// buffers, pre-computed Vulkan hazard accesses, and pre-packed push constants:
//
//   const graph = bro.kernel.record((rec) => {
//     const dt = rec.scalar('dt', 1 / 240);      // named dynamic scalar parameter
//     const step = rec.scalar('step', 0);
//     countsBuf.write(zeroU32);
//     kList.dispatch([N], stateBuf, listBuf, countsBuf);
//     kWork.dispatchCounted(groupsBuf, 0, [N], stateBuf, listBuf, dt, step);
//   });
//   graph.commandCount                           // number of recorded commands
//   graph.scalars                                // ['dt', 'step']
//   graph.prepacked                              // true: replays pre-packed; false: step by step
//                                                // (a 'shared' buffer's write or counts, spilled
//                                                // params, a bro.tensor's memory)
//   graph.set('dt', 1 / 360).set('step', 1);     // zero-alloc scalar patch (chainable, sticky; any scalar type)
//   graph.run();                                 // replay on main compute stream
//   graph.run({ dt: 1 / 240, step: 2 });         // patch & replay in one call
//   const job = bro.kernel.background(graph);    // replay on async background queue (0 JS calls)
//   const job2 = bro.kernel.background(graph, { dt: 1 / 240 });
//   graph.destroy();
//
// Each run takes the recorded kernels' current runtime `@knob` values, and a
// kernel whose module `bro.kernel.reload()` replaced runs its new code; one
// reloaded with different parameters (or local size) makes `run()` throw:
// record the graph again.
//
// Bound @cpu point kernels (2 or 3 unbound scalar coordinates) automatically
// JIT-compile multi-lane SIMD batch evaluators (8-wide f32/df32 or 4-wide f64
// on AVX2; 4-wide on AArch64 NEON) used by `bro.dynamics` `addKernelField` /
// `sampleBatch` and directly from JS via `.evalBatch(coords, out?)`:
//
//   const bound = kHeight.bind(undefined, undefined, table, gain);
//   const out = bound.evalBatch(coordsF64OrF32, optionalOutF64OrF32);
//   bound.simdLanes();   // 8 or 4: the lanes the evaluator computes at once;
//                        // 1: it did not vectorize (a point at a time);
//                        // 0: no batch evaluator for this kernel or binding
//
// A compile taken from the kernel cache builds the same evaluators (its
// first batch compiles the source again for them, once).
//
// Runtime `@knob` updates via `mod.setKnobs(...)` propagate automatically to
// derived `mod.vjp(...)`, `mod.knobGrad(...)`, and `mod.knobGradGrid(...)`
// kernels. For unified end-to-end neural + `.bk` physical differentiation and
// zero-copy shared engine/tensor VRAM (`bro.kernel.createSharedTensor`,
// `bro.tensor.createSharedBuffer`, `bro.tensor.createTape()`), see
// `docs/tensor-tape-api.js`.
