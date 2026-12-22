// An option a kernel verb does not take is an error that names it, never a call that quietly
// does less than it was asked to; and docs/kernel-api.js's fuse and mirHvp calls do what it says.

const mod = bro.kernel.compile(`
@kernel @grid(1)
pub fn scale_shift(g: grid<1>, src: read_store<f32, 1>, dst: write_store<f32, 1>) {
    let i: i32 = g.x();
    dst[i] = src[i] * 3.0;
}
pub fn quartic(x: f32, y: f32) -> f32 { return x * x * x * x + x * y * y; }
`, { compileAllFunctions: true });

function typeErrorOf(fn) {
    try { fn(); } catch (e) { return e instanceof TypeError ? e.message : `not a TypeError: ${e}`; }
    return 'did not throw';
}
function refuses(what, key, fn) {
    const msg = typeErrorOf(fn);
    assert(msg.includes(`no option '${key}'`), `${what}: ${msg}`);
}

refuses('verifyAd', 'domain', () => mod.verifyAd('quartic', { domain: [-10, 10] }));
refuses('vjp', 'store', () => mod.vjp('scale_shift', { store: ['src'], gridDim: 1 }));
refuses('fuse', 'prologue', () => mod.fuse('scale_shift', { prologue: [{ op: 'silu' }] }));
refuses('prove', 'bound', () => mod.fn('quartic').prove({ bound: { x: [0, 1] } }));
refuses('repairKnobs', 'maxIter', () => mod.repairKnobs('quartic', { maxIter: 3 }));
const noStore = typeErrorOf(() => mod.fuse('scale_shift', { prologueOps: ['silu'] }));
assert(noStore.includes('prologueStore'), `fuse without a store: ${noStore}`);

// Every option each verb takes is let through.
const near = mod.verifyAd('quartic', { domainMin: -1, domainMax: 1, emitSmt2: false, checkpointSlots: 4 });
assert(near.domainMin === -1 && near.domainMax === 1, `verifyAd: ${JSON.stringify(near)}`);
const proof = mod.fn('quartic').prove({
    floats: [-4, 4], ints: [0, 7], loaded: [-4, 4], derivative: [-1, 1], gridExtent: [1, 64],
    bounds: { x: [-1, 1] }, unroll: 4, budgetMs: 2000, queryMs: 100, maxBoxes: 64,
});
assert(proof.supported, `prove: ${proof.diagnostic}`);

const fused = mod.fuse('scale_shift', {
    fusedName: 'scale_shift_fused',
    prologueStore: 'src', prologueOps: ['silu'],
    epilogueStore: 'dst', epilogueOps: [{ op: 'mul', scalar: 2.0 }, { op: 'add', scalar: 0.5 }],
});
const src = Float32Array.from({ length: 16 }, (_, i) => -1.2 + 0.17 * i);
const srcBuf = bro.kernel.createBuffer(16 * 4), dstBuf = bro.kernel.createBuffer(16 * 4);
srcBuf.write(src, 0);
fused.kernel('scale_shift_fused').dispatch(16, srcBuf, dstBuf);
const dst = dstBuf.read(new Float32Array(16));
for (let i = 0; i < 16; i++) {
    const want = 2 * (3 * src[i] / (1 + Math.exp(-src[i]))) + 0.5;
    assert(Math.abs(dst[i] - want) < 1e-4, `fused[${i}] = ${dst[i]}, want ${want}`);
}

// H of x^4 + x y^2 is [[12 x^2, 2y], [2y, 2x]].
const [x, y, vx, vy] = [1.5, -0.5, 1, 2];
const hv = mod.mirHvp('quartic', [x, y, vx, vy]);
assert(Math.abs(hv[0] - (12 * x * x * vx + 2 * y * vy)) < 1e-3 && Math.abs(hv[1] - (2 * y * vx + 2 * x * vy)) < 1e-3,
    `mirHvp: ${Array.from(hv)}`);

console.log('PASS test_kernel_option_names');
