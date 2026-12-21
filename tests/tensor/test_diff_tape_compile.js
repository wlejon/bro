// Test: Whole-Tape Verified Graph Compiler (`tape.compile(stepFn, opts)`)
// 1. Automatic partitioning of contiguous elementwise subgraphs into formally
//    verified Brass MIR forward+backward GPU/CPU kernels (`mirEquivProven`,
//    `spirvPtxEquivProven`, `nanSafeProven`).
// 2. Exact numerical agreement between eager DiffTape and `tape.compile()`
//    after Adam parameter updates.
// 3. Zero-JS multi-step C++ training (`plan.runSteps(N, x, y)`) + dynamic batch
//    swapping (`plan.step(x2, y2)`).

const T = bro.tensor;
T.init();
const dev = String(T.defaultDevice()).toLowerCase();

function toDev(arr, r, c) {
    const t = T.createTensor(r, c);
    t.upload(new Float32Array(arr));
    return t;
}

function makeWeights(seed) {
    let s = seed >>> 0;
    const rng = () => { s = (s * 1664525 + 1013904223) >>> 0; return (s / 4294967296 - 0.5) * 0.6; };
    const fill = (n) => Array.from({ length: n }, rng);
    return {
        W1: fill(16 * 16), b1: fill(16),
        g:  fill(8 * 16),
        W2: fill(4 * 16),  b2: fill(4),
    };
}

const xArr = Array.from({ length: 8 * 16 }, (_, i) => Math.sin(i * 0.37) * 0.8);
const yArr = Array.from({ length: 8 * 4 },  (_, i) => Math.cos(i * 0.51) * 0.5);
const xT = toDev(xArr, 8, 16);
const yT = toDev(yArr, 8, 4);

const initW = makeWeights(12345);

// 1. Eager reference tape (5 Adam steps)
const eagerTape = T.createTape();
const eW1 = eagerTape.param(toDev(initW.W1, 16, 16));
const eb1 = eagerTape.param(toDev(initW.b1, 16, 1));
const eg  = eagerTape.param(toDev(initW.g, 8, 16));
const eW2 = eagerTape.param(toDev(initW.W2, 4, 16));
const eb2 = eagerTape.param(toDev(initW.b2, 4, 1));

let eagerLoss = 0;
for (let s = 0; s < 5; ++s) {
    eagerTape.begin();
    const h0 = eagerTape.linear(eW1, eb1, xT);
    const h1 = eagerTape.tanh(eagerTape.scale(eagerTape.mul(eagerTape.silu(eagerTape.add(h0, xT)), eg), 0.75));
    const pred = eagerTape.linear(eW2, eb2, h1);
    eagerLoss = eagerTape.mseLoss(pred, yT);
    eagerTape.backward();
    eagerTape.adamStep({ lr: 0.02 });
}

// 2. Compiled + verified fused tape (same 5 Adam steps)
const compTape = T.createTape();
const cW1 = compTape.param(toDev(initW.W1, 16, 16));
const cb1 = compTape.param(toDev(initW.b1, 16, 1));
const cg  = compTape.param(toDev(initW.g, 8, 16));
const cW2 = compTape.param(toDev(initW.W2, 4, 16));
const cb2 = compTape.param(toDev(initW.b2, 4, 1));

const plan = compTape.compile((tp, x, y) => {
    const h0 = tp.linear(cW1, cb1, x);
    // 5 contiguous elementwise ops -> automatically fused into 1 verified Brass MIR kernel!
    const h1 = tp.tanh(tp.scale(tp.mul(tp.silu(tp.add(h0, x)), cg), 0.75));
    const pred = tp.linear(cW2, cb2, h1);
    return tp.mseLoss(pred, y);
}, { exampleInputs: [xT, yT], optimizer: 'adam', lr: 0.02, fuse: true });

const rep = plan.report();
assert(rep.fusedSubgraphs === 1 && rep.opsFused === 5 && rep.launchesSaved === 8,
    `expected 1 fused subgraph of 5 ops (8 launches saved), got ${JSON.stringify(rep)}`);
assert(rep.mirEquivProven === true && rep.nanSafeProven === true,
    `expected formal Brass MIR & NaN-safety proofs, got ${JSON.stringify(rep)}`);

let compLoss = 0;
for (let s = 0; s < 5; ++s) {
    compLoss = plan.step(xT, yT);
}

assert(Math.abs(compLoss - eagerLoss) < 1e-4,
    `compiled vs eager loss mismatch: compiled=${compLoss} vs eager=${eagerLoss}`);

const eW1H = eW1.download(), cW1H = cW1.download();
let maxDiff = 0;
for (let i = 0; i < eW1H.length; ++i) maxDiff = Math.max(maxDiff, Math.abs(eW1H[i] - cW1H[i]));
assert(maxDiff < 1e-4, `compiled vs eager W1 drift too large: maxDiff=${maxDiff}`);

// 3. Zero-JS multi-step training via plan.runSteps() + dynamic batch input
const run = plan.runSteps(90, xT, yT);
assert(run.finalLoss < run.initialLoss * 0.02,
    `runSteps failed to converge: ${run.initialLoss.toFixed(5)} -> ${run.finalLoss.toFixed(5)}`);

const x2T = toDev(xArr.map(v => -v), 8, 16);
const y2T = toDev(yArr.map(v => v * 0.5), 8, 4);
const lBatch2 = plan.step(x2T, y2T);
assert(Number.isFinite(lBatch2) && lBatch2 >= 0, 'dynamic batch swap failed');

console.log(
    `PASS test_diff_tape_compile (${dev}): rawOps=${rep.rawOps}->planSteps=${rep.planSteps}, ` +
    `fused=${rep.opsFused} (saved ${rep.launchesSaved} launches, allProven=${rep.allProven}, spirvWords=${rep.totalSpirvWords}), ` +
    `eagerDiff=${maxDiff.toExponential(2)}, runSteps ${run.initialLoss.toFixed(5)}->${run.finalLoss.toFixed(5)} in ${run.totalMs.toFixed(1)}ms`
);
