// Test: whole-tape graph compiler (`tape.compile(stepFn, opts)` -> CompiledTapeStep)
// 1. Contiguous elementwise ops fuse into one verified trace; the report
//    certifies only subgraphs that were actually verified.
// 2. Compiled steps match the eager tape (loss and params after Adam) for
//    mseLoss and softmaxXentLoss graphs.
// 3. `plan.runSteps(N, x, y)` trains in C++; `plan.step(x2, y2)` swaps batches.
// 4. Params the plan never reaches are stepped as eager would (zero grad, not a
//    stale one); captured non-input targets are read live; mismatched inputs
//    throw; compile() leaves the tape's own recording intact and rejects
//    backward/optimizer calls inside stepFn.

const T = bro.tensor;
T.init();
const dev = String(T.defaultDevice()).toLowerCase();

function toDev(arr, r, c) {
    const t = T.createTensor(r, c);
    t.upload(new Float32Array(arr));
    return t;
}

function maxAbsDiff(a, b) {
    const ah = a.download(), bh = b.download();
    let m = 0;
    for (let i = 0; i < ah.length; ++i) m = Math.max(m, Math.abs(ah[i] - bh[i]));
    return m;
}

function makeRng(seed) {
    let s = seed >>> 0;
    return () => { s = (s * 1664525 + 1013904223) >>> 0; return (s / 4294967296 - 0.5) * 0.6; };
}
const fillArr = (rng, n) => Array.from({ length: n }, rng);

function makeWeights(seed) {
    const rng = makeRng(seed);
    return {
        W1: fillArr(rng, 16 * 16), b1: fillArr(rng, 16),
        g:  fillArr(rng, 8 * 16),
        W2: fillArr(rng, 4 * 16),  b2: fillArr(rng, 4),
    };
}

const failures = [];
function check(name, fn) {
    try { fn(); } catch (e) {
        const msg = `${name}: ${e && e.message ? e.message : e}`;
        failures.push(msg);
        assert(false, msg);
    }
}

const xArr = Array.from({ length: 8 * 16 }, (_, i) => Math.sin(i * 0.37) * 0.8);
const yArr = Array.from({ length: 8 * 4 },  (_, i) => Math.cos(i * 0.51) * 0.5);
const xT = toDev(xArr, 8, 16);
const yT = toDev(yArr, 8, 4);
const x2T = toDev(xArr.map(v => -v), 8, 16);
const y2T = toDev(yArr.map(v => v * 0.5), 8, 4);

const initW = makeWeights(12345);

// --- 1+2. Fused MLP: eager vs compiled (5 Adam steps) ----------------------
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

const compTape = T.createTape();
const cW1 = compTape.param(toDev(initW.W1, 16, 16));
const cb1 = compTape.param(toDev(initW.b1, 16, 1));
const cg  = compTape.param(toDev(initW.g, 8, 16));
const cW2 = compTape.param(toDev(initW.W2, 4, 16));
const cb2 = compTape.param(toDev(initW.b2, 4, 1));

const mlpStep = (tp, x, y) => {
    const h0 = tp.linear(cW1, cb1, x);
    // 5 contiguous elementwise ops -> one fused subgraph
    const h1 = tp.tanh(tp.scale(tp.mul(tp.silu(tp.add(h0, x)), cg), 0.75));
    const pred = tp.linear(cW2, cb2, h1);
    return tp.mseLoss(pred, y);
};
const plan = compTape.compile(mlpStep, { exampleInputs: [xT, yT], optimizer: 'adam', lr: 0.02, fuse: true });

const rep = plan.report();
assert(rep.fusedSubgraphs === 1 && rep.opsFused === 5 && rep.launchesSaved === 8,
    `expected 1 fused subgraph of 5 ops (8 launches saved), got ${JSON.stringify(rep)}`);
assert(rep.mirEquivProven === true && rep.nanSafeProven === true,
    `expected MIR-equivalence & NaN-safety proofs, got ${JSON.stringify(rep)}`);
assert(rep.allProven === (rep.provenSubgraphs === rep.fusedSubgraphs),
    `allProven must follow provenSubgraphs/fusedSubgraphs: ${JSON.stringify(rep)}`);
assert(rep.fusionFallbacks === 0 && Array.isArray(rep.fusionFallbackReasons),
    `unexpected fusion fallback: ${JSON.stringify(rep)}`);

let compLoss = 0;
for (let s = 0; s < 5; ++s) compLoss = plan.step(xT, yT);
assert(Math.abs(compLoss - eagerLoss) < 1e-4,
    `compiled vs eager loss mismatch: compiled=${compLoss} vs eager=${eagerLoss}`);
const maxDiff = maxAbsDiff(eW1, cW1);
assert(maxDiff < 1e-4, `compiled vs eager W1 drift too large: maxDiff=${maxDiff}`);

// --- 3. runSteps + batch swap ----------------------------------------------
const run = plan.runSteps(90, xT, yT);
assert(run.steps === 90 && run.totalMs >= 0, `runSteps result shape: ${JSON.stringify(run)}`);
assert(run.finalLoss < run.initialLoss * 0.02,
    `runSteps failed to converge: ${run.initialLoss.toFixed(5)} -> ${run.finalLoss.toFixed(5)}`);
const repAfterRun = plan.report();
assert(repAfterRun.bufferReallocs === 0,
    `expected zero buffer reallocations across 95 compiled steps, got ${repAfterRun.bufferReallocs}`);
const lBatch2 = plan.step(x2T, y2T);
assert(Number.isFinite(lBatch2) && lBatch2 >= 0, 'dynamic batch swap failed');

// --- softmaxXentLoss compiles and matches eager ----------------------------
check('softmaxXent compiled vs eager', () => {
    const rng = makeRng(777);
    const Wa = fillArr(rng, 5 * 16), ba = fillArr(rng, 5);
    const tgtArr = Array.from({ length: 8 * 5 }, (_, i) => ((i % 5) === (Math.floor(i / 5) % 5) ? 1 : 0));
    const tgt = toDev(tgtArr, 8, 5);

    const eT = T.createTape();
    const eW = eT.param(toDev(Wa, 5, 16)), eb = eT.param(toDev(ba, 5, 1));
    let eL = 0;
    for (let s = 0; s < 3; ++s) {
        eT.begin();
        eL = eT.softmaxXentLoss(eT.linear(eW, eb, xT), tgt);
        eT.backward();
        eT.adamStep({ lr: 0.05 });
    }

    const cT = T.createTape();
    const cW = cT.param(toDev(Wa, 5, 16)), cb = cT.param(toDev(ba, 5, 1));
    const p = cT.compile((tp, x, t) => tp.softmaxXentLoss(tp.linear(cW, cb, x), t),
        { exampleInputs: [xT, tgt], optimizer: 'adam', lr: 0.05 });
    let cL = 0;
    for (let s = 0; s < 3; ++s) cL = p.step(xT, tgt);
    assert(Math.abs(cL - eL) < 1e-4, `xent loss compiled=${cL} eager=${eL}`);
    const d = maxAbsDiff(eW, cW);
    assert(d < 1e-4, `xent W drift ${d}`);
});

// Builds a small linear+mse tape; `extra` is a param the compiled step never uses.
function makeLinearTape(seed) {
    const rng = makeRng(seed);
    const tp = T.createTape();
    return {
        tp,
        W: tp.param(toDev(fillArr(rng, 4 * 16), 4, 16)),
        b: tp.param(toDev(fillArr(rng, 4), 4, 1)),
        extra: tp.param(toDev(fillArr(rng, 4 * 4), 4, 4)),
    };
}

// --- Params the plan does not reach are stepped with a zero grad -----------
check('unreached param matches eager', () => {
    const zeros44 = toDev(new Array(16).fill(0), 4, 4);
    const prime = (m) => {  // one eager step that gives `extra` a real gradient
        m.tp.begin();
        m.tp.mseLoss(m.extra, zeros44);
        m.tp.backward();
        m.tp.adamStep({ lr: 0.05 });
    };
    const ref = makeLinearTape(99), cmp = makeLinearTape(99);
    prime(ref); prime(cmp);
    ref.tp.begin();
    ref.tp.mseLoss(ref.tp.linear(ref.W, ref.b, xT), yT);
    ref.tp.backward();
    ref.tp.adamStep({ lr: 0.05 });

    const p = cmp.tp.compile((tp, x, y) => tp.mseLoss(tp.linear(cmp.W, cmp.b, x), y),
        { exampleInputs: [xT, yT], optimizer: 'adam', lr: 0.05 });
    p.step(xT, yT);
    const dE = maxAbsDiff(ref.extra, cmp.extra), dW = maxAbsDiff(ref.W, cmp.W);
    assert(dE < 1e-6 && dW < 1e-5, `unreached param drift extra=${dE} W=${dW}`);
});

// --- A target captured by the closure (not an input) is read live ----------
check('captured target is live', () => {
    const m = makeLinearTape(5);
    const tgt = toDev(yArr, 8, 4);
    const p = m.tp.compile((tp, x) => tp.mseLoss(tp.linear(m.W, m.b, x), tgt),
        { exampleInputs: [xT], optimizer: 'none' });
    const l1 = p.step(xT);
    tgt.upload(new Float32Array(yArr.map(v => v * -2 + 0.3)));
    const l2 = p.step(xT);
    m.tp.begin();
    const eagerL2 = m.tp.mseLoss(m.tp.linear(m.W, m.b, xT), tgt);
    assert(Math.abs(l2 - l1) > 1e-3, `refilled target did not change the loss: ${l1} -> ${l2}`);
    assert(Math.abs(l2 - eagerL2) < 1e-5, `compiled loss ${l2} vs eager ${eagerL2} after refill`);
});

// --- fuse:false certifies nothing ------------------------------------------
check('unfused report', () => {
    const m = makeLinearTape(6);
    const p = m.tp.compile((tp, x, y) => tp.mseLoss(tp.tanh(tp.scale(tp.linear(m.W, m.b, x), 0.5)), y),
        { exampleInputs: [xT, yT], fuse: false });
    const r = p.report();
    assert(r.fusedSubgraphs === 0 && r.provenSubgraphs === 0 && r.fusionFallbacks === 0,
        `unfused counts: ${JSON.stringify(r)}`);
    assert(r.allProven === false && r.mirEquivProven === false && r.nanSafeProven === false &&
        r.spirvPtxEquivProven === false, `nothing was verified but report claims proofs: ${JSON.stringify(r)}`);
});

// --- Inputs that differ from the examples throw ----------------------------
check('input shape mismatch throws', () => {
    const m = makeLinearTape(7);
    const p = m.tp.compile((tp, x, y) => tp.mseLoss(tp.linear(m.W, m.b, x), y),
        { exampleInputs: [xT, yT], optimizer: 'none' });
    const bigX = toDev(new Array(16 * 16).fill(0.1), 16, 16);
    const bigY = toDev(new Array(16 * 4).fill(0.1), 16, 4);
    let msg = '';
    try { p.step(bigX, bigY); } catch (e) { msg = String(e && e.message ? e.message : e); }
    assert(/input 0 .*compiled for/.test(msg), `expected shape-mismatch error, got '${msg}'`);
    msg = '';
    try { p.runSteps(2, xT, bigY); } catch (e) { msg = String(e && e.message ? e.message : e); }
    assert(/input 1 .*compiled for/.test(msg), `expected runSteps shape-mismatch error, got '${msg}'`);
});

// --- compile() leaves the tape's own recording in place --------------------
check('compile keeps eager recording', () => {
    const ref = makeLinearTape(8), cmp = makeLinearTape(8);
    ref.tp.begin();
    ref.tp.mseLoss(ref.tp.linear(ref.W, ref.b, x2T), y2T);
    ref.tp.backward();

    cmp.tp.begin();
    cmp.tp.mseLoss(cmp.tp.linear(cmp.W, cmp.b, x2T), y2T);
    cmp.tp.compile((tp, x, y) => tp.mseLoss(tp.linear(cmp.W, cmp.b, x), y), { exampleInputs: [xT, yT] });
    cmp.tp.backward();
    const d = maxAbsDiff(ref.tp.gradOf(ref.W), cmp.tp.gradOf(cmp.W));
    assert(d < 1e-6, `backward after compile used the compile trace: grad diff ${d}`);
});

// --- backward/optimizer inside stepFn are rejected --------------------------
check('backward inside stepFn throws', () => {
    const m = makeLinearTape(9);
    const before = m.W.download();
    let msg = '';
    try {
        m.tp.compile((tp, x, y) => {
            const l = tp.mseLoss(tp.linear(m.W, m.b, x), y);
            tp.backward();
            tp.adamStep({ lr: 0.1 });
            return l;
        }, { exampleInputs: [xT, yT] });
    } catch (e) { msg = String(e && e.message ? e.message : e); }
    assert(/inside a DiffTape\.compile stepFn/.test(msg), `expected rejection, got '${msg}'`);
    const after = m.W.download();
    let moved = 0;
    for (let i = 0; i < before.length; ++i) moved = Math.max(moved, Math.abs(before[i] - after[i]));
    assert(moved === 0, `stepFn optimizer call mutated params during compile (${moved})`);
    // The tape still works eagerly afterwards.
    m.tp.begin();
    const l = m.tp.mseLoss(m.tp.linear(m.W, m.b, xT), yT);
    m.tp.backward();
    assert(Number.isFinite(l) && m.tp.gradOf(m.W) !== null, 'eager use after rejected compile failed');
});

// --- rmsnorm + layernorm + charbonnierLoss compiled vs eager ---------------
check('rmsnorm + layernorm + charbonnierLoss compiled vs eager', () => {
    const rng = makeRng(2026);
    const W1a = fillArr(rng, 16 * 16), b1a = fillArr(rng, 16);
    const g1a = fillArr(rng, 16).map(v => 1.0 + v * 0.2);
    const g2a = fillArr(rng, 16).map(v => 1.0 + v * 0.2);
    const b2a = fillArr(rng, 16);
    const W2a = fillArr(rng, 4 * 16), b2o = fillArr(rng, 4);

    const build = () => {
        const tp = T.createTape();
        return {
            tp,
            W1: tp.param(toDev(W1a, 16, 16)), b1: tp.param(toDev(b1a, 16, 1)),
            g1: tp.param(toDev(g1a, 16, 1)),
            g2: tp.param(toDev(g2a, 16, 1)), beta2: tp.param(toDev(b2a, 16, 1)),
            W2: tp.param(toDev(W2a, 4, 16)), b2: tp.param(toDev(b2o, 4, 1)),
        };
    };
    const e = build(), c = build();
    const fwd = (m, tp, x, y) => {
        const h0 = tp.rmsnorm(tp.linear(m.W1, m.b1, x), m.g1, { eps: 1e-5 });
        const h1 = tp.gelu(tp.add(h0, x));
        const h2 = tp.layernorm(h1, m.g2, m.beta2, { eps: 1e-5 });
        return tp.charbonnierLoss(tp.linear(m.W2, m.b2, h2), y, 1e-2);
    };

    let eL = 0;
    for (let s = 0; s < 5; ++s) {
        e.tp.begin();
        eL = fwd(e, e.tp, xT, yT);
        e.tp.backward();
        e.tp.adamStep({ lr: 0.02 });
    }
    const p = c.tp.compile((tp, x, y) => fwd(c, tp, x, y),
        { exampleInputs: [xT, yT], optimizer: 'adam', lr: 0.02, fuse: true });
    let cL = 0;
    for (let s = 0; s < 5; ++s) cL = p.step(xT, yT);
    const r = p.report();
    assert(r.bufferReallocs === 0, `norm+charbonnier bufferReallocs=${r.bufferReallocs}`);
    assert(Math.abs(cL - eL) < 1e-4, `norm+charbonnier loss compiled=${cL} eager=${eL}`);
    assert(maxAbsDiff(e.W1, c.W1) < 1e-4, `norm+charbonnier W1 diff=${maxAbsDiff(e.W1, c.W1)}`);
    assert(maxAbsDiff(e.g1, c.g1) < 1e-4, `norm+charbonnier g1 diff=${maxAbsDiff(e.g1, c.g1)}`);
    assert(maxAbsDiff(e.g2, c.g2) < 1e-4, `norm+charbonnier g2 diff=${maxAbsDiff(e.g2, c.g2)}`);
    assert(maxAbsDiff(e.beta2, c.beta2) < 1e-4, `norm+charbonnier beta2 diff=${maxAbsDiff(e.beta2, c.beta2)}`);
});

// --- loraLinear (frozen base) + maskedMseLoss compiled vs eager ------------
check('loraLinear + maskedMseLoss compiled vs eager', () => {
    const rng = makeRng(4242);
    const WbaseArr = fillArr(rng, 4 * 16);
    const biasArr = fillArr(rng, 4);
    const aArr = fillArr(rng, 4 * 16);
    const bArr = fillArr(rng, 4 * 4);
    const maskArr = Array.from({ length: 8 }, (_, i) => (i % 2 === 0 ? 1.0 : 0.0));
    const maskT = toDev(maskArr, 8, 1);

    const build = () => {
        const tp = T.createTape();
        return {
            tp,
            Wbase: toDev(WbaseArr, 4, 16), // intentionally NOT registered as param (frozen)
            bias: tp.param(toDev(biasArr, 4, 1)),
            loraA: tp.param(toDev(aArr, 4, 16)),
            loraB: tp.param(toDev(bArr, 4, 4)),
        };
    };
    const e = build(), c = build();
    const fwd = (m, tp, x, y, mk) => {
        const out = tp.loraLinear(m.Wbase, m.bias, m.loraA, m.loraB, x, { alpha: 8 });
        return tp.maskedMseLoss(out, y, mk);
    };

    let eL = 0;
    for (let s = 0; s < 5; ++s) {
        e.tp.begin();
        eL = fwd(e, e.tp, xT, yT, maskT);
        e.tp.backward();
        e.tp.adamStep({ lr: 0.03 });
    }
    const p = c.tp.compile((tp, x, y, mk) => fwd(c, tp, x, y, mk),
        { exampleInputs: [xT, yT, maskT], optimizer: 'adam', lr: 0.03 });
    let cL = 0;
    for (let s = 0; s < 5; ++s) cL = p.step(xT, yT, maskT);
    const r = p.report();
    assert(r.bufferReallocs === 0, `lora+maskedMse bufferReallocs=${r.bufferReallocs}`);
    assert(Math.abs(cL - eL) < 1e-4, `lora+maskedMse loss compiled=${cL} eager=${eL}`);
    assert(maxAbsDiff(e.loraA, c.loraA) < 1e-4, `loraA diff=${maxAbsDiff(e.loraA, c.loraA)}`);
    assert(maxAbsDiff(e.loraB, c.loraB) < 1e-4, `loraB diff=${maxAbsDiff(e.loraB, c.loraB)}`);
    assert(maxAbsDiff(e.bias, c.bias) < 1e-4, `lora bias diff=${maxAbsDiff(e.bias, c.bias)}`);
    assert(maxAbsDiff(e.Wbase, c.Wbase) === 0, 'frozen Wbase must remain untouched');
});

// --- Hybrid Neural + `.bk` kernel + `.bk` kernelLoss + `@knob` compiled vs eager ---
check('hybrid neural + .bk kernel + kernelLoss + @knob compiled vs eager', () => {
    const bkSrc = `
        @knob const GAIN: f32 = 1.25;
        @knob const BIAS: f32 = -0.15;
        @kernel @grid(1)
        pub fn sim_step(g: grid<1>, inp: read_store<f32, 1>, out: write_store<f32, 1>) {
            let i: i32 = g.x();
            let v: f32 = inp[i];
            out[i] = GAIN * v + BIAS * v * v;
        }
        @grid(1)
        pub fn sim_loss(g: grid<1>, pred: read_store<f32, 1>, tgt: read_store<f32, 1>) -> f32 {
            let i: i32 = g.x();
            let d: f32 = pred[i] - tgt[i];
            return d * d * (1.0 / 32.0);
        }
    `;
    const rng = makeRng(8080);
    const Winit = fillArr(rng, 4 * 16), binit = fillArr(rng, 4);

    const build = () => {
        const mod = bro.kernel.compile(bkSrc, { compileAllFunctions: true, runtimeKnobs: true });
        const tp = T.createTape();
        tp.knobs(mod, ['GAIN', 'BIAS']);
        return {
            mod, tp,
            W: tp.param(toDev(Winit, 4, 16)),
            b: tp.param(toDev(binit, 4, 1)),
        };
    };
    const e = build(), c = build();
    const fwd = (m, tp, x, y) => {
        const z = tp.tanh(tp.linear(m.W, m.b, x));
        const sim = tp.kernel(m.mod, 'sim_step', [32], [z], { outShape: [8, 4] });
        return tp.kernelLoss(m.mod, 'sim_loss', [32], [sim, y]);
    };

    let eL = 0;
    for (let s = 0; s < 6; ++s) {
        e.tp.begin();
        eL = fwd(e, e.tp, xT, yT);
        e.tp.backward();
        e.tp.adamStep({ lr: 0.04 });
    }
    const p = c.tp.compile((tp, x, y) => fwd(c, tp, x, y),
        { exampleInputs: [xT, yT], optimizer: 'adam', lr: 0.04, fuse: true });
    let cL = 0;
    for (let s = 0; s < 6; ++s) cL = p.step(xT, yT);
    const r = p.report();
    assert(r.bufferReallocs === 0, `hybrid kernel bufferReallocs=${r.bufferReallocs}`);
    assert(Math.abs(cL - eL) < 1e-4, `hybrid kernel loss compiled=${cL} eager=${eL}`);
    assert(maxAbsDiff(e.W, c.W) < 1e-4, `hybrid kernel W diff=${maxAbsDiff(e.W, c.W)}`);
    const eGain = e.tp.knobValue(e.mod, 'GAIN'), cGain = c.tp.knobValue(c.mod, 'GAIN');
    const eBias = e.tp.knobValue(e.mod, 'BIAS'), cBias = c.tp.knobValue(c.mod, 'BIAS');
    assert(Math.abs(eGain - cGain) < 1e-4 && Math.abs(eBias - cBias) < 1e-4,
        `hybrid kernel @knob drift: GAIN ${eGain} vs ${cGain}, BIAS ${eBias} vs ${cBias}`);
    // Verify multi-step C++ runSteps continues converging with zero reallocations
    const runK = p.runSteps(40, xT, yT);
    assert(runK.finalLoss < runK.initialLoss * 0.75 && p.report().bufferReallocs === 0,
        `hybrid kernel runSteps failed: ${runK.initialLoss} -> ${runK.finalLoss}, reallocs=${p.report().bufferReallocs}`);

    // Adversarial audit regression [C5]: lossScale != 1 must match between eager and compiled kernelLoss.
    const eS = build(), cS = build();
    eS.tp.setLossScale(4.0);
    cS.tp.setLossScale(4.0);
    eS.tp.begin();
    fwd(eS, eS.tp, xT, yT);
    eS.tp.backward();
    const pS = cS.tp.compile((tp, x, y) => fwd(cS, tp, x, y),
        { exampleInputs: [xT, yT], optimizer: 'none', fuse: true });
    pS.step(xT, yT);
    assert(maxAbsDiff(eS.tp.gradOf(eS.W), cS.tp.gradOf(cS.W)) < 1e-4,
        `lossScale=4.0 kernelLoss W grad mismatch: ${maxAbsDiff(eS.tp.gradOf(eS.W), cS.tp.gradOf(cS.W))}`);
    assert(Math.abs(eS.tp.knobGrad(eS.mod, 'GAIN') - cS.tp.knobGrad(cS.mod, 'GAIN')) < 1e-4,
        `lossScale=4.0 kernelLoss @knob GAIN grad mismatch: ${eS.tp.knobGrad(eS.mod, 'GAIN')} vs ${cS.tp.knobGrad(cS.mod, 'GAIN')}`);
});

// --- Ops the plan cannot replay are rejected at compile time ---------------
check('unsupported ops throw', () => {
    const m = makeLinearTape(10);
    const msgOf = (fn) => { try { fn(); } catch (e) { return String(e && e.message ? e.message : e); } return ''; };
    // exp on a grad-carrying value is recorded but has no compiled step.
    const recorded = msgOf(() => m.tp.compile((tp, x, y) => tp.mseLoss(tp.exp(tp.linear(m.W, m.b, x)), y),
        { exampleInputs: [xT, yT] }));
    assert(/cannot be compiled/.test(recorded), `expected unsupported-op error, got '${recorded}'`);
    // exp on a non-grad input skips recording; its output would be frozen.
    const unrecorded = msgOf(() => m.tp.compile((tp, x, y) => tp.mseLoss(tp.linear(m.W, m.b, x), tp.exp(y)),
        { exampleInputs: [xT, yT] }));
    assert(/not recorded/.test(unrecorded), `expected unrecorded-op error, got '${unrecorded}'`);
});

assert(failures.length === 0, `test_diff_tape_compile failures:\n  ${failures.join('\n  ')}`);

console.log(
    `PASS test_diff_tape_compile (${dev}): rawOps=${rep.rawOps}->planSteps=${rep.planSteps}, ` +
    `fused=${rep.opsFused} (saved ${rep.launchesSaved} launches, proven ${rep.provenSubgraphs}/${rep.fusedSubgraphs}, ` +
    `allProven=${rep.allProven}, spirvWords=${rep.totalSpirvWords}), ` +
    `eagerDiff=${maxDiff.toExponential(2)}, runSteps ${run.initialLoss.toFixed(5)}->${run.finalLoss.toFixed(5)} in ${run.totalMs.toFixed(1)}ms`
);
