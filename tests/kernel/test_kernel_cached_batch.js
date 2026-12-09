// A compile taken from the kernel cache builds the same SIMD point-batch
// evaluators as a fresh one: bound kernels' simdLanes() and evalBatch agree.
// (The second compile of the same source is a cache hit; so is the first,
// on every run after one that stored it.)
assert(typeof bro.kernel === 'object', 'bro.kernel namespace exists');
if (!bro.kernel.available) {
    skipTest('bro.kernel is compiled out of this build');
} else {
    const src = `
        @kernel @cpu fn k_cached_batch(x: f32, y: f32, z: f32, gain: f32) -> f32 {
            return sin(x * 0.37) * gain + cos(z * 0.21) * 2.0 + y * 0.5;
        }
    `;
    const n = 37;
    const coords = new Float64Array(n * 3);
    for (let i = 0; i < coords.length; i++) coords[i] = (i * 0.731) % 11 - 5;
    const lanes = [], outs = [];
    for (let pass = 0; pass < 2; pass++) {
        const mod = bro.kernel.compile(src, { file: 'cached_batch.bk' });
        const bound = mod.kernel('k_cached_batch').bind(undefined, undefined, undefined, 3.0);
        lanes.push(bound.simdLanes());
        outs.push(bound.evalBatch(coords));
    }
    assert(lanes[0] >= 1, `a batch evaluator was built: ${lanes[0]} lanes`);
    assert(lanes[1] === lanes[0], `the cached compile's evaluator has the same lanes: ${lanes[1]} vs ${lanes[0]}`);
    for (let i = 0; i < n; i++) {
        assert(Math.abs(outs[0][i] - outs[1][i]) < 1e-5, `batch [${i}]: ${outs[1][i]} vs ${outs[0][i]}`);
    }
}
