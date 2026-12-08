// Vulkan headless test for bro.kernel.record (KernelGraph), bro.kernel.background(graph),
// and SIMD multi-lane @cpu point batching via bound.evalBatch & bro.dynamics.sampleBatch.
const mod = bro.kernel.compile(`
    @kernel @grid(1) fn k_select(g: grid<1>, src: read_store<f32, 1>, idx: write_store<i32, 1>, cnt: rw_store<i32, 1>, n: i32) {
        let i = g.x();
        if (i >= n) { return; }
        if (src[i] > 0.0) {
            idx[cnt.atomic_add(0, 1)] = i;
        }
    }
    @kernel @grid(1) fn k_groups(g: grid<1>, cnt: read_store<i32, 1>, grp: write_store<i32, 1>, ls: i32) {
        grp[0] = (cnt[0] + ls - 1) / ls;
        grp[1] = 1;
        grp[2] = 1;
    }
    @kernel @grid(1) fn k_apply(g: grid<1>, idx: read_store<i32, 1>, cnt: read_store<i32, 1>,
                                dst: rw_store<f32, 1>, gain: f32, bias: f32) {
        let k = g.x();
        if (k >= cnt[0]) { return; }
        let i = idx[k];
        dst[i] = dst[i] * gain + bias;
    }
    @kernel @cpu fn k_height(x: f32, z: f32, amp: f32) -> f32 {
        return sin(x * 0.1) * amp + cos(z * 0.07) * amp * 0.5 + 1.5;
    }
`);

const kSelect = mod.kernel('k_select');
const kGroups = mod.kernel('k_groups');
const kApply = mod.kernel('k_apply');
const kHeight = mod.kernel('k_height');

// 1. Real Vulkan KernelGraph test: write + dispatch + dispatchCounted + scalar patching + background(graph).
const N = 256;
const initData = new Float32Array(N);
for (let i = 0; i < N; i++) initData[i] = (i % 2 === 0) ? (i + 1) : -(i + 1);

const srcBuf = bro.kernel.createBuffer(initData);
const dstBuf = bro.kernel.createBuffer(initData);
const idxBuf = bro.kernel.createBuffer(N * 4);
const cntBuf = bro.kernel.createBuffer(16);
const grpBuf = bro.kernel.createBuffer(16);
const zero4 = new Int32Array([0]);

const graph = bro.kernel.record((rec) => {
    const gain = rec.scalar('gain', 2.0);
    const bias = rec.scalar('bias', 1.0);
    cntBuf.write(zero4);
    kSelect.dispatch([N], srcBuf, idxBuf, cntBuf, N);
    kGroups.dispatch([1], cntBuf, grpBuf, kApply.localSize);
    kApply.dispatchCounted(grpBuf, 0, [N], idxBuf, cntBuf, dstBuf, gain, bias);
});

assert(graph.commandCount === 4, 'expected 4 recorded commands, got ' + graph.commandCount);
assert(graph.scalars.length === 2, 'expected 2 scalars');

// Run #1 on main stream with initial scalars (gain=2, bias=1).
graph.run();
const out1 = new Float32Array(N);
dstBuf.read(out1);
for (let i = 0; i < N; i++) {
    const want = (i % 2 === 0) ? ((i + 1) * 2.0 + 1.0) : -(i + 1);
    assert(Math.abs(out1[i] - want) < 1e-4, `run1 mismatch at ${i}: got ${out1[i]} want ${want}`);
}

// Run #2 via zero-alloc graph.set() + bro.kernel.background(graph).
graph.set('gain', 3.0).set('bias', -2.0);
const job = bro.kernel.background(graph);
while (!job.done) await sleep(1);
const out2 = new Float32Array(N);
dstBuf.read(out2);
for (let i = 0; i < N; i++) {
    const prev = (i % 2 === 0) ? ((i + 1) * 2.0 + 1.0) : -(i + 1);
    const want = (i % 2 === 0) ? (prev * 3.0 - 2.0) : prev;
    assert(Math.abs(out2[i] - want) < 1e-3, `bg mismatch at ${i}: got ${out2[i]} want ${want}`);
}

// Run #3 via bro.kernel.background(graph, { gain, bias }) params object.
const job2 = bro.kernel.background(graph, { gain: 0.5, bias: 10.0 });
while (!job2.done) await sleep(1);
const out3 = new Float32Array(N);
dstBuf.read(out3);
for (let i = 0; i < N; i++) {
    const prev = out2[i];
    const want = (i % 2 === 0) ? (prev * 0.5 + 10.0) : prev;
    assert(Math.abs(out3[i] - want) < 1e-3, `bg2 mismatch at ${i}: got ${out3[i]} want ${want}`);
}

// Destroyed buffer detection.
srcBuf.destroy();
let threw = false;
try { graph.run(); } catch (e) { threw = true; }
assert(threw, 'expected KernelGraph.run() to throw after a captured KernelBuffer is destroyed');
graph.destroy();
dstBuf.destroy();
idxBuf.destroy();
cntBuf.destroy();
grpBuf.destroy();

// 2. SIMD point batching parity: bound.evalBatch vs bro.dynamics sampleFieldBatch vs sampleField.
const boundH = kHeight.bind(undefined, undefined, 4.0);
const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
const fieldBody = world.addKernelField({ kernel: boundH, domain: 'plane', cell: 2.0, patchCells: 16 });

const M = 1003; // non-multiple of 8 to exercise both AVX2 8-lane loop and scalar tail
const coords = new Float64Array(M * 2);
for (let i = 0; i < M; i++) {
    coords[2 * i] = -80.0 + 0.17 * i;
    coords[2 * i + 1] = 45.0 - 0.11 * i;
}
const batchJs = boundH.evalBatch(coords);
const batchDyn = new Float64Array(M);
world.sampleFieldBatch(fieldBody, coords, batchDyn);
for (let i = 0; i < M; i++) {
    const ref = world.sampleField(fieldBody, coords[2 * i], coords[2 * i + 1]);
    assert(Math.abs(batchJs[i] - ref) < 1e-5, `evalBatch mismatch at ${i}: ${batchJs[i]} vs ${ref}`);
    assert(Math.abs(batchDyn[i] - ref) < 1e-5, `sampleBatch mismatch at ${i}: ${batchDyn[i]} vs ${ref}`);
}

world.destroy();
console.log('test_kernel_graph_bridge: PASS');
