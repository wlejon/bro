// Deterministic Differential & Soundness Fuzzer for `bro.kernel.prove()` and `tape.compile()`
//
// Part A: `bro.kernel.prove()` soundness + CPU-vs-Vulkan SPIR-V compute parity
//   - Generates seeded random `.bk` scalar & 1D compute kernels with `@knob`s, branches,
//     divisions, `sqrt`, `log`, `exp`, `abs`, `clamp`, `sin`, `cos`.
//   - Soundness invariant: for EVERY kernel certified with `supported && counterexamples === 0
//     && unknown === 0`, evaluating 64 corner + interior points in the proved domain must NEVER
//     produce NaN/Inf and must ALWAYS stay within the proved output interval `[lo, hi]`.
//   - Parity invariant: 1D `@compute` Vulkan SPIR-V dispatch must match CPU `eval()` across all lanes.
//
// Part B: `tape.compile()` differential parity + zero-realloc + proof-accounting fuzzer
//   - Generates seeded random neural + `.bk` kernel + `@knob` computation graphs across
//     `linear`, `rmsnorm`, `layernorm`, elementwise chains (`add`/`sub`/`mul`/`scale`/
//     `relu`/`tanh`/`sigmoid`/`silu`/`gelu`), and losses (`mseLoss`/`charbonnierLoss`/`kernelLoss`).
//   - Asserts compiled vs eager loss & parameter parity `< 5e-4`, `bufferReallocs === 0`,
//     and truthful proof flags (`allProven === (provenSubgraphs === fusedSubgraphs)`).

const T = bro.tensor;
T.init();
const dev = String(T.defaultDevice()).toLowerCase();

function makeMulberry32(seed) {
    let a = seed >>> 0;
    return () => {
        a = (a + 0x6D2B79F5) >>> 0;
        let t = Math.imul(a ^ (a >>> 15), 1 | a);
        t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
        return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
}

function pick(rng, arr) { return arr[Math.floor(rng() * arr.length)]; }
function randRange(rng, lo, hi) { return lo + rng() * (hi - lo); }

// ---------------------------------------------------------------------------
// Part A: `bro.kernel.prove()` soundness + CPU-vs-GPU SPIR-V parity fuzzer
// ---------------------------------------------------------------------------
const N_KERNEL_SEEDS = Number(process.env.BRO_FUZZ_SEEDS) || 32;
let kProven = 0, kCounterex = 0, kUnknown = 0, kUnsup = 0, kCheckedSamples = 0, kGpuParityChecked = 0;

function genExpr(rng, vars, depth) {
    if (depth <= 0 || rng() < 0.25) {
        if (rng() < 0.75) return pick(rng, vars);
        const c = (Math.round(randRange(rng, -2.5, 2.5) * 4) / 4).toFixed(2);
        return c;
    }
    const kind = Math.floor(rng() * 11);
    const a = genExpr(rng, vars, depth - 1);
    const b = genExpr(rng, vars, depth - 1);
    switch (kind) {
        case 0: return `(${a} + ${b})`;
        case 1: return `(${a} - ${b})`;
        case 2: return `(${a} * ${b})`;
        case 3: {
            // Mix safe shifted denominators and potentially zero-crossing denominators
            const safe = rng() < 0.45;
            const shift = safe ? (0.5 + rng() * 1.5).toFixed(2) : (randRange(rng, -0.5, 0.5)).toFixed(2);
            return safe ? `(${a} / (abs(${b}) + ${shift}))` : `(${a} / (${b} + ${shift}))`;
        }
        case 4: {
            const safe = rng() < 0.45;
            return safe ? `sqrt(max(${a}, 0.0) + 0.05)` : `sqrt(${a})`;
        }
        case 5: return `abs(${a})`;
        case 6: return `min(${a}, ${b})`;
        case 7: return `max(${a}, ${b})`;
        case 8: return `clamp(${a}, -2.0, 2.0)`;
        case 9: return `exp(clamp(${a}, -3.0, 3.0))`;
        default: {
            const safe = rng() < 0.45;
            return safe ? `log(abs(${a}) + 0.5)` : `log(${a})`;
        }
    }
}

for (let seed = 0; seed < N_KERNEL_SEEDS; ++seed) {
    const rng = makeMulberry32(0xC0FFEE01 + seed * 7919);
    const kVal = (Math.round(randRange(rng, 0.25, 2.25) * 8) / 8).toFixed(3);
    const loX = Number(randRange(rng, -2.0, 0.5).toFixed(2));
    const hiX = Number((loX + randRange(rng, 0.5, 3.0)).toFixed(2));
    const loY = Number(randRange(rng, -1.5, 0.5).toFixed(2));
    const hiY = Number((loY + randRange(rng, 0.5, 2.5)).toFixed(2));

    const useBranch = rng() < 0.35;
    const vars = ['x', 'y', 'K'];
    const e1 = genExpr(rng, vars, 2);
    const e2 = genExpr(rng, vars, 2);
    let body;
    if (seed % 5 === 2) {
        // Guarantee a healthy mix of real domain/div-zero hazards in the corpus
        const midX = ((loX + hiX) * 0.5).toFixed(2);
        const hKind = seed % 3;
        body = hKind === 0
            ? `return (y + K) / (x - (${midX}));`
            : (hKind === 1 ? `return 0.5 * (y + sqrt(x - (${hiX.toFixed(2)}) - 0.25));`
                           : `return 0.5 * (y + log(x - (${hiX.toFixed(2)}) - 0.1));`);
    } else if (useBranch) {
        body = `let a = ${e1}; let b = ${e2}; if (x > y) { return a; } else { return b; }`;
    } else {
        body = `let a = ${e1}; let b = ${e2}; return 0.5 * (a + b);`;
    }

    const src = `
        @knob const K: f32 = ${kVal};
        pub fn f(x: f32, y: f32) -> f32 {
            ${body}
        }
    `;
    const mod = bro.kernel.compile(src, { compileAllFunctions: true, runtimeKnobs: true });
    const fn = mod.fn('f');
    const rep = fn.prove({ bounds: { x: [loX, hiX], y: [loY, hiY] } });

    if (!rep.supported) {
        ++kUnsup;
        continue;
    }
    if (rep.counterexamples > 0) {
        ++kCounterex;
        continue;
    }
    if (rep.unknown > 0) {
        ++kUnknown;
        continue;
    }

    // PROVEN: supported && counterexamples === 0 && unknown === 0
    ++kProven;
    const outBound = rep.outputs && rep.outputs.find((o) => o.name === 'return');
    assert(outBound, `seed ${seed}: PROVEN kernel missing 'return' output bound`);
    assert(!outBound.mayBeNaN, `seed ${seed}: PROVEN kernel marked mayBeNaN=true`);

    // Evaluate 64 corners + zero-crossings + interior samples in [loX, hiX] x [loY, hiY]
    const pts = [
        [loX, loY], [loX, hiY], [hiX, loY], [hiX, hiY],
        [(loX + hiX) * 0.5, (loY + hiY) * 0.5],
    ];
    if (loX <= 0 && hiX >= 0) pts.push([0, loY], [0, hiY], [0, (loY + hiY) * 0.5]);
    if (loY <= 0 && hiY >= 0) pts.push([loX, 0], [hiX, 0], [(loX + hiX) * 0.5, 0]);
    if (loX <= 0 && hiX >= 0 && loY <= 0 && hiY >= 0) pts.push([0, 0]);
    while (pts.length < 64) {
        pts.push([randRange(rng, loX, hiX), randRange(rng, loY, hiY)]);
    }
    const tol = 2e-3 * Math.max(1.0, Math.abs(outBound.lo), Math.abs(outBound.hi));
    for (const [px, py] of pts) {
        const v = fn.eval(px, py);
        ++kCheckedSamples;
        assert(Number.isFinite(v),
            `SOUNDNESS BUG (seed ${seed}): PROVEN kernel returned ${v} at (${px}, ${py})\n${src}`);
        assert(v >= outBound.lo - tol && v <= outBound.hi + tol,
            `SOUNDNESS BUG (seed ${seed}): PROVEN kernel returned ${v} outside certified [${outBound.lo}, ${outBound.hi}] at (${px}, ${py})\n${src}`);
    }
}

// Regression check: always-NaN sub-expression added to a finite term MUST report counterexample,
// never falsely claim PROVEN due to ICP backward contraction over absorbing NaN.
{
    const src = `
        @knob const K: f32 = 1.125;
        pub fn alwaysNanLog(x: f32, y: f32) -> f32 {
            let a = y + 2.25;
            let b = log(min(K, x));
            return 0.5 * (a + b);
        }
    `;
    const mod = bro.kernel.compile(src, { compileAllFunctions: true, runtimeKnobs: true });
    const rep = mod.fn('alwaysNanLog').prove({ bounds: { x: [-1.5, -0.2], y: [-1.0, 1.0] } });
    assert(rep.supported && rep.counterexamples >= 1,
        `always-NaN log(negative) + finite must report counterexample, got ${JSON.stringify(rep)}`);

    // Regression check: constant-folded NaN fed into math function (`log(sqrt(-0.5))`) must
    // NEVER be swallowed into a finite bound or marked PROVEN on a reachable branch.
    const srcFold = `
        @knob const K: f32 = 1.0;
        pub fn foldedNanLog(x: f32, y: f32) -> f32 {
            let a = log(sqrt(-0.50));
            let b = log(abs(K * x) + 0.5);
            if (x > y) { return a; } else { return b; }
        }
    `;
    const modF = bro.kernel.compile(srcFold, { compileAllFunctions: true, runtimeKnobs: true });
    const repF = modF.fn('foldedNanLog').prove({ bounds: { x: [0.2, 2.5], y: [-0.5, 1.5] } });
    assert(repF.supported && repF.counterexamples >= 1,
        `constant-folded log(sqrt(-0.5)) on reachable branch must report counterexample, got ${JSON.stringify(repF)}`);

    const srcClampSqrt = `
        pub fn clampedNegSqrt(x: f32, y: f32) -> f32 {
            return 0.5 * (y + clamp(sqrt(x), -2.0, 2.0));
        }
    `;
    const modC = bro.kernel.compile(srcClampSqrt, { compileAllFunctions: true });
    const repC = modC.fn('clampedNegSqrt').prove({ bounds: { x: [-0.93, -0.2], y: [0.4, 2.19] } });
    assert(repC.supported && repC.counterexamples >= 1 && repC.outputs.length >= 1,
        `clamp(sqrt(x), -2, 2) on strictly negative x must report sqrt NaN counterexample and stay reachable, got ${JSON.stringify(repC)}`);

    // Adversarial audit regressions [C1] & [C2]:
    // 1. pow(x, 50) overflow & (Inf - Inf = NaN) must NEVER certify PROVEN.
    const modPow = bro.kernel.compile(`
        pub fn powSub(x: f32) -> f32 { let a = pow(x, 50.0); return a - a; }
        pub fn exp2Edge(x: f32) -> f32 { return exp2(x); }
        pub fn expEdge(x: f32) -> f32 { return exp(x); }
        pub fn safeSin(x: f32) -> f32 { return sin(x); }
        pub fn safeExp(x: f32) -> f32 { return exp(x); }
        pub fn safeLog(x: f32) -> f32 { return log(x); }
    `, { compileAllFunctions: true });
    const rPowPt = modPow.fn('powSub').prove({ bounds: { x: [10.0, 10.0] } });
    assert(rPowPt.counterexamples >= 1, `pow(10, 50) - pow(10, 50) must report counterexample, got ${JSON.stringify(rPowPt)}`);
    const rPowIv = modPow.fn('powSub').prove({ bounds: { x: [2.0, 10.0] } });
    assert(rPowIv.counterexamples >= 1 || rPowIv.unknown >= 1, `pow([2,10], 50) must not certify PROVEN, got ${JSON.stringify(rPowIv)}`);
    const rExp2 = modPow.fn('exp2Edge').prove({ bounds: { x: [128.0, 128.0] } });
    assert(rExp2.counterexamples >= 1, `exp2(128.0) == +Inf must report counterexample, got ${JSON.stringify(rExp2)}`);
    const rExp = modPow.fn('expEdge').prove({ bounds: { x: [88.72283935546875, 88.72283935546875] } });
    assert(rExp.counterexamples >= 1, `exp(88.72283935546875) == +Inf must report counterexample, got ${JSON.stringify(rExp)}`);
    // 2. [C2] Safe math calls on finite non-point intervals must prove cleanly (unknown===0, mayBeNaN===false).
    const rSin = modPow.fn('safeSin').prove({ bounds: { x: [0.0, 1.0] } });
    assert(rSin.supported && rSin.counterexamples === 0 && rSin.unknown === 0 && rSin.outputs[0].mayBeNaN === false,
        `sin([0,1]) must prove cleanly, got ${JSON.stringify(rSin)}`);
    const rSExp = modPow.fn('safeExp').prove({ bounds: { x: [0.0, 1.0] } });
    assert(rSExp.supported && rSExp.counterexamples === 0 && rSExp.unknown === 0 && rSExp.outputs[0].mayBeNaN === false,
        `exp([0,1]) must prove cleanly, got ${JSON.stringify(rSExp)}`);
    const rSLog = modPow.fn('safeLog').prove({ bounds: { x: [1.0, 2.0] } });
    assert(rSLog.supported && rSLog.counterexamples === 0 && rSLog.unknown === 0 && rSLog.outputs[0].mayBeNaN === false,
        `log([1,2]) must prove cleanly, got ${JSON.stringify(rSLog)}`);
}

// verifyAd checks the box it is asked for, and says which box that was: 1/(x-6) has its
// pole outside the default [-4, 4].
{
    const mod = bro.kernel.compile(`pub fn pole6(x: f32) -> f32 { return 1.0 / (x - 6.0); }`,
        { compileAllFunctions: true });
    const near = mod.verifyAd('pole6');
    assert(near.nanSafe && near.domainMin === -4 && near.domainMax === 4,
        `verifyAd default box: ${JSON.stringify(near)}`);
    const wide = mod.verifyAd('pole6', { domainMin: -10, domainMax: 10, emitSmt2: true });
    assert(!wide.nanSafe && !wide.ok && wide.domainMin === -10 && wide.domainMax === 10 && typeof wide.smt2 === 'string',
        `verifyAd over [-10, 10] must not certify a pole at 6: ${JSON.stringify(wide)}`);
    let threw = false;
    try { mod.verifyAd('pole6', { domainMin: 1, domainMax: -1 }); } catch (e) { threw = e instanceof RangeError; }
    assert(threw, 'verifyAd: domainMin > domainMax must throw a RangeError');
}

assert(kProven >= 8 && kCounterex >= 3,
    `kernel fuzzer coverage too narrow: proven=${kProven} counterex=${kCounterex} unknown=${kUnknown} unsup=${kUnsup}`);

// Part A2: CPU scalar eval vs Vulkan/GPU 1D @compute SPIR-V parity across 12 random kernels
const N_PARITY = Math.min(12, Math.max(6, Math.floor(N_KERNEL_SEEDS / 2)));
const N_LANES = 64;
for (let seed = 0; seed < N_PARITY; ++seed) {
    const rng = makeMulberry32(0x51A1E001 + seed * 3571);
    const kVal = (Math.round(randRange(rng, 0.5, 2.0) * 8) / 8).toFixed(3);
    const computeBody = `
        let u: f32 = clamp(x * K + y * 0.5, -2.5, 2.5);
        let d: f32 = abs(y) + 0.35 + 0.1 * K;
        let w: f32 = (u / d) + sqrt(abs(x) + 0.1) - 0.25 * exp(clamp(x - y, -2.0, 2.0));
        var z: f32 = abs(w) - ${(randRange(rng, 0, 1)).toFixed(3)};
        if (x > y) {
            z = w * ${(0.5 + rng()).toFixed(3)} + ${(randRange(rng, -1, 1)).toFixed(3)};
        }
        let res: f32 = clamp(z, -50.0, 50.0);
    `;
    const src = `
        @knob const K: f32 = ${kVal};
        pub fn ref_eval(x: f32, y: f32) -> f32 {
            ${computeBody}
            return res;
        }
        @kernel @grid(1)
        pub fn run_grid(
            g: grid<1>,
            xs: read_store<f32, 1>,
            ys: read_store<f32, 1>,
            out: write_store<f32, 1>
        ) {
            let i: i32 = g.x();
            let x: f32 = xs[i];
            let y: f32 = ys[i];
            ${computeBody}
            out[i] = res;
        }
    `;
    const mod = bro.kernel.compile(src, { compileAllFunctions: true, runtimeKnobs: true });
    const xsArr = new Float32Array(N_LANES);
    const ysArr = new Float32Array(N_LANES);
    for (let i = 0; i < N_LANES; ++i) {
        xsArr[i] = randRange(rng, -2.5, 2.5);
        ysArr[i] = randRange(rng, -2.5, 2.5);
    }
    const xsBuf = bro.kernel.createBuffer(xsArr);
    const ysBuf = bro.kernel.createBuffer(ysArr);
    const outBuf = bro.kernel.createBuffer(N_LANES * 4);
    mod.kernel('run_grid').dispatch([N_LANES], xsBuf, ysBuf, outBuf);
    const gpuOut = new Float32Array(N_LANES);
    outBuf.read(gpuOut);
    const cpuFn = mod.fn('ref_eval');
    for (let i = 0; i < N_LANES; ++i) {
        const cpuVal = cpuFn.eval(xsArr[i], ysArr[i]);
        const diff = Math.abs(gpuOut[i] - cpuVal);
        assert(Number.isFinite(gpuOut[i]) && diff < 1e-4,
            `CPU vs GPU SPIR-V parity mismatch (seed ${seed}, lane ${i}): gpu=${gpuOut[i]} cpu=${cpuVal} diff=${diff}`);
    }
    ++kGpuParityChecked;
}

console.log(`  [PASS] Part A (bro.kernel.prove soundness + SPIR-V parity): ` +
            `proven=${kProven} counterex=${kCounterex} unknown=${kUnknown} unsup=${kUnsup}, ` +
            `checkedSamples=${kCheckedSamples}, gpuParityKernels=${kGpuParityChecked} (${dev})`);

// ---------------------------------------------------------------------------
// Part B: `tape.compile()` differential parity & zero-realloc fuzzer
// ---------------------------------------------------------------------------
const N_TAPE_SEEDS = Math.min(16, Math.max(8, Math.floor(N_KERNEL_SEEDS / 2)));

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

const BK_STEP_SRC = `
    @knob const GAIN: f32 = 0.85;
    @knob const BIAS: f32 = 0.10;
    @kernel @grid(1)
    pub fn step_k(g: grid<1>, x: read_store<f32, 1>, y: write_store<f32, 1>) {
        let i: i32 = g.x();
        let v: f32 = x[i];
        y[i] = GAIN * v + BIAS * v * v;
    }
    @grid(1)
    pub fn loss_k(g: grid<1>, pred: read_store<f32, 1>, tgt: read_store<f32, 1>) -> f32 {
        let i: i32 = g.x();
        let d: f32 = pred[i] - tgt[i];
        return d * d * (1.0 / 16.0);
    }
`;

let tGraphsChecked = 0, tTotalFused = 0, tTotalKernelSteps = 0;

for (let seed = 0; seed < N_TAPE_SEEDS; ++seed) {
    const rng = makeMulberry32(0x7A9E0001 + seed * 6151);
    const B = 4, D = 8, O = 4;
    const fill = (n) => Array.from({ length: n }, () => randRange(rng, -0.35, 0.35));

    const W1Init = fill(D * D), b1Init = fill(D);
    const gInit = fill(B * D);
    const W2Init = fill(O * D), b2Init = fill(O);
    const xInit = fill(B * D), yInit = fill(B * O);
    const xT = toDev(xInit, B, D), yT = toDev(yInit, B, O);

    // Random sequence of 2..5 elementwise ops
    const unaryOps = ['relu', 'tanh', 'sigmoid', 'silu', 'gelu'];
    const chainLen = 2 + Math.floor(rng() * 4);
    const opKinds = [];
    for (let k = 0; k < chainLen; ++k) {
        const r = rng();
        if (r < 0.5) opKinds.push({ kind: 'unary', op: pick(rng, unaryOps) });
        else if (r < 0.72) opKinds.push({ kind: 'scale', s: Number(randRange(rng, 0.3, 1.4).toFixed(2)) });
        else if (r < 0.86) opKinds.push({ kind: 'add_x' });
        else opKinds.push({ kind: 'mul_g' });
    }
    const useNorm = rng() < 0.5 ? pick(rng, ['rmsnorm', 'layernorm']) : null;
    const useKernel = (seed % 2 === 1);
    const lossKind = pick(rng, ['mseLoss', 'charbonnierLoss']);
    const optKind = pick(rng, ['adam', 'sgd']);
    const lr = optKind === 'adam' ? 0.015 : 0.03;

    function buildAndRun(compiled) {
        const tp = T.createTape();
        const W1 = tp.param(toDev(W1Init, D, D));
        const b1 = tp.param(toDev(b1Init, D, 1));
        const g  = tp.param(toDev(gInit, B, D));
        const W2 = tp.param(toDev(W2Init, O, D));
        const b2 = tp.param(toDev(b2Init, O, 1));
        const normW = useNorm ? tp.param(toDev(Array(D).fill(1.0), D, 1)) : null;
        const normB = useNorm === 'layernorm' ? tp.param(toDev(Array(D).fill(0.0), D, 1)) : null;
        const mod = useKernel ? bro.kernel.compile(BK_STEP_SRC, { compileAllFunctions: true, runtimeKnobs: true }) : null;
        if (useKernel) tp.knobs(mod, ['GAIN', 'BIAS']);

        const stepFn = (tape, x, y) => {
            let h = tape.linear(W1, b1, x);
            if (useNorm === 'rmsnorm') h = tape.rmsnorm(h, normW, 1e-5);
            else if (useNorm === 'layernorm') h = tape.layernorm(h, normW, normB, 1e-5);
            for (const op of opKinds) {
                if (op.kind === 'unary') h = tape[op.op](h);
                else if (op.kind === 'scale') h = tape.scale(h, op.s);
                else if (op.kind === 'add_x') h = tape.add(h, x);
                else if (op.kind === 'mul_g') h = tape.mul(h, g);
            }
            if (useKernel) {
                h = tape.kernel(mod, 'step_k', [B * D], [h], { outShape: [B, D] });
            }
            const pred = tape.linear(W2, b2, h);
            if (useKernel && (seed % 4 === 3)) {
                return tape.kernelLoss(mod, 'loss_k', [B * O], [pred, y]);
            }
            return lossKind === 'charbonnierLoss' ? tape.charbonnierLoss(pred, y, 1e-3) : tape.mseLoss(pred, y);
        };

        let lastLoss = 0;
        let rep = null;
        if (compiled) {
            const plan = tp.compile(stepFn, { exampleInputs: [xT, yT], optimizer: optKind, lr, fuse: true });
            for (let s = 0; s < 4; ++s) lastLoss = plan.step(xT, yT);
            rep = plan.report();
        } else {
            for (let s = 0; s < 4; ++s) {
                tp.begin();
                lastLoss = stepFn(tp, xT, yT);
                tp.backward();
                if (optKind === 'adam') tp.adamStep({ lr });
                else tp.sgdStep({ lr });
            }
        }
        return {
            loss: lastLoss,
            W1, b1, g, W2, b2,
            knobs: useKernel ? { GAIN: tp.knobValue(mod, 'GAIN'), BIAS: tp.knobValue(mod, 'BIAS') } : null,
            rep,
        };
    }

    const eager = buildAndRun(false);
    const comp = buildAndRun(true);

    const lossTol = 5e-4 * Math.max(1.0, Math.abs(eager.loss));
    assert(Math.abs(comp.loss - eager.loss) <= lossTol,
        `tape.compile loss mismatch (seed ${seed}, norm=${useNorm}, kernel=${useKernel}, opt=${optKind}): compiled=${comp.loss} eager=${eager.loss}`);
    assert(maxAbsDiff(comp.W1, eager.W1) < 5e-4, `seed ${seed}: W1 mismatch ${maxAbsDiff(comp.W1, eager.W1)}`);
    assert(maxAbsDiff(comp.W2, eager.W2) < 5e-4, `seed ${seed}: W2 mismatch ${maxAbsDiff(comp.W2, eager.W2)}`);
    if (useKernel) {
        assert(Math.abs(comp.knobs.GAIN - eager.knobs.GAIN) < 5e-4,
            `seed ${seed}: @knob GAIN mismatch comp=${comp.knobs.GAIN} eager=${eager.knobs.GAIN}`);
        assert(Math.abs(comp.knobs.BIAS - eager.knobs.BIAS) < 5e-4,
            `seed ${seed}: @knob BIAS mismatch comp=${comp.knobs.BIAS} eager=${eager.knobs.BIAS}`);
        ++tTotalKernelSteps;
    }
    assert(comp.rep.bufferReallocs === 0,
        `seed ${seed}: expected 0 bufferReallocs, got ${comp.rep.bufferReallocs}`);
    assert(comp.rep.allProven === (comp.rep.provenSubgraphs === comp.rep.fusedSubgraphs),
        `seed ${seed}: dishonest allProven flag: ${JSON.stringify(comp.rep)}`);
    tTotalFused += comp.rep.fusedSubgraphs;
    ++tGraphsChecked;
}

console.log(`  [PASS] Part B (tape.compile differential fuzzer): graphs=${tGraphsChecked}, ` +
            `fusedSubgraphs=${tTotalFused}, hybridKernelGraphs=${tTotalKernelSteps}, bufferReallocs=0 (${dev})`);
console.log(`PASS test_prover_and_compile_fuzz`);
