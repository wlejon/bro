// End-to-end test for bro.tensor.createTape(): unified zero-copy reverse-mode
// differentiation and joint Adam optimization across bro.tensor neural layers
// AND multi-step bro.kernel `.bk` physical PDE steps + `.bk` grid loss.

bro.tensor.init();

const N = 8;
const IN_DIM = 4;
const HID_DIM = 6;

const bkSrc = `
@knob const DIFF: f32 = 0.14;
@knob const DECAY: f32 = 0.07;

@kernel @grid(1)
pub fn step_pde(g: grid<1>, u_in: read_store<f32, 1>, n: i32, u_out: write_store<f32, 1>) {
    let i: i32 = g.x();
    if (i >= n) { return; }
    let il: i32 = i > 0 ? i - 1 : 0;
    let ir: i32 = i + 1 < n ? i + 1 : n - 1;
    let uc: f32 = u_in[i];
    let lap: f32 = u_in[il] - 2.0 * uc + u_in[ir];
    u_out[i] = uc + DIFF * lap - DECAY * uc * uc;
}

pub fn field_energy(g: grid<1>, u: read_store<f32, 1>, target: read_store<f32, 1>) -> f32 {
    let i: i32 = g.x();
    let d: f32 = u[i] - target[i];
    return 0.5 * d * d + 0.02 * DIFF * u[i] * u[i];
}
`;

const mod = bro.kernel.compile(bkSrc, { file: 'diff_tape_pde.bk', runtimeKnobs: true });

function makeTensor(rows, cols, data) {
    const t = bro.tensor.createTensor(rows, cols);
    t.upload(new Float32Array(data));
    return t;
}

// Deterministic MLP weights + input + target field.
const w1Data = new Float32Array(HID_DIM * IN_DIM);
for (let i = 0; i < w1Data.length; i++) w1Data[i] = 0.28 * Math.sin(i * 1.13 + 0.4);
const b1Data = new Float32Array(HID_DIM);
for (let i = 0; i < b1Data.length; i++) b1Data[i] = 0.05 * Math.cos(i * 0.9);
const w2Data = new Float32Array(N * HID_DIM);
for (let i = 0; i < w2Data.length; i++) w2Data[i] = 0.25 * Math.cos(i * 0.77 - 0.2);
const b2Data = new Float32Array(N);
for (let i = 0; i < b2Data.length; i++) b2Data[i] = 0.15 + 0.08 * Math.sin(i * 0.6);

const xData = new Float32Array([0.65, -0.45, 0.85, 0.30]);
const targetData = new Float32Array(N);
for (let i = 0; i < N; i++) {
    targetData[i] = 0.45 + 0.32 * Math.sin(i * 0.75 + 0.3) - 0.12 * Math.cos(i * 0.4);
}

const W1 = makeTensor(HID_DIM, IN_DIM, w1Data);
const b1 = makeTensor(HID_DIM, 1, b1Data);
const W2 = makeTensor(N, HID_DIM, w2Data);
const b2 = makeTensor(N, 1, b2Data);
const X = makeTensor(IN_DIM, 1, xData);
const target = makeTensor(N, 1, targetData);

const tape = bro.tensor.createTape();
assert(tape instanceof bro.tensor.DiffTape, 'createTape must return DiffTape instance');
tape.param(W1);
tape.param(b1);
tape.param(W2);
tape.param(b2);
tape.knobs(mod, ['DIFF', 'DECAY']);

function runForward(useKernelLoss) {
    tape.begin();
    const h1 = tape.tanh(tape.linear(W1, b1, X));
    const u0 = tape.linear(W2, b2, h1);
    const u1 = tape.kernel(mod, 'step_pde', N, [u0, N]);
    const u2 = tape.kernel(mod, 'step_pde', N, [u1, N]);
    return useKernelLoss ? tape.kernelLoss(mod, 'field_energy', N, [u2, target])
                         : tape.mseLoss(u2, target);
}

// --- Phase 1: Finite-difference gradient parity on BOTH MLP weights & .bk @knobs (mseLoss) ---
// First mutate @knobs via mod.setKnobs BEFORE backward to verify live propagation into VJP.
mod.setKnobs({ DIFF: 0.19, DECAY: 0.09 });
const baseLoss = runForward(false);
tape.backward();

const analyticDW1 = new Float32Array(tape.gradOf(W1).download());
const analyticDB1 = new Float32Array(tape.gradOf(b1).download());
const analyticDW2 = new Float32Array(tape.gradOf(W2).download());
const analyticDiff = tape.knobGrad(mod, 'DIFF');
const analyticDecay = tape.knobGrad(mod, 'DECAY');

const eps = 1e-3;
let maxW1Err = 0;
const w1Cur = new Float32Array(W1.download());
for (let i = 0; i < w1Cur.length; i++) {
    const orig = w1Cur[i];
    w1Cur[i] = orig + eps; W1.upload(w1Cur);
    const lp = runForward(false);
    w1Cur[i] = orig - eps; W1.upload(w1Cur);
    const lm = runForward(false);
    w1Cur[i] = orig; W1.upload(w1Cur);
    const fd = (lp - lm) / (2 * eps);
    maxW1Err = Math.max(maxW1Err, Math.abs(analyticDW1[i] - fd));
}

let maxB1Err = 0;
const b1Cur = new Float32Array(b1.download());
for (let i = 0; i < b1Cur.length; i++) {
    const orig = b1Cur[i];
    b1Cur[i] = orig + eps; b1.upload(b1Cur);
    const lp = runForward(false);
    b1Cur[i] = orig - eps; b1.upload(b1Cur);
    const lm = runForward(false);
    b1Cur[i] = orig; b1.upload(b1Cur);
    const fd = (lp - lm) / (2 * eps);
    maxB1Err = Math.max(maxB1Err, Math.abs(analyticDB1[i] - fd));
}

let maxW2Err = 0;
const w2Cur = new Float32Array(W2.download());
for (let i = 0; i < 8; i++) {
    const orig = w2Cur[i];
    w2Cur[i] = orig + eps; W2.upload(w2Cur);
    const lp = runForward(false);
    w2Cur[i] = orig - eps; W2.upload(w2Cur);
    const lm = runForward(false);
    w2Cur[i] = orig; W2.upload(w2Cur);
    const fd = (lp - lm) / (2 * eps);
    maxW2Err = Math.max(maxW2Err, Math.abs(analyticDW2[i] - fd));
}

mod.setKnobs({ DIFF: 0.19 + eps, DECAY: 0.09 });
const lDiffP = runForward(false);
mod.setKnobs({ DIFF: 0.19 - eps, DECAY: 0.09 });
const lDiffM = runForward(false);
const fdDiff = (lDiffP - lDiffM) / (2 * eps);

mod.setKnobs({ DIFF: 0.19, DECAY: 0.09 + eps });
const lDecayP = runForward(false);
mod.setKnobs({ DIFF: 0.19, DECAY: 0.09 - eps });
const lDecayM = runForward(false);
const fdDecay = (lDecayP - lDecayM) / (2 * eps);
mod.setKnobs({ DIFF: 0.19, DECAY: 0.09 });

const diffErr = Math.abs(analyticDiff - fdDiff);
const decayErr = Math.abs(analyticDecay - fdDecay);
console.log(`Phase 1 (mseLoss on ${bro.tensor.backend}): loss=${baseLoss.toFixed(6)} maxW1Err=${maxW1Err.toExponential(3)} maxB1Err=${maxB1Err.toExponential(3)} maxW2Err=${maxW2Err.toExponential(3)} diffErr=${diffErr.toExponential(3)} decayErr=${decayErr.toExponential(3)}`);
assert(maxW1Err < 1.5e-3, `W1 grad mismatch: ${maxW1Err}`);
assert(maxB1Err < 1.5e-3, `b1 grad mismatch: ${maxB1Err}`);
assert(maxW2Err < 1.5e-3, `W2 grad mismatch: ${maxW2Err}`);
assert(diffErr < 1.5e-3, `DIFF @knob grad mismatch: ${diffErr} (analytic=${analyticDiff}, fd=${fdDiff})`);
assert(decayErr < 1.5e-3, `DECAY @knob grad mismatch: ${decayErr} (analytic=${analyticDecay}, fd=${fdDecay})`);

// --- Phase 2: Mode-A `.bk` kernelLoss gradient parity (with direct @knob dependence) ---
const kLoss0 = runForward(true);
tape.backward();
const kAnalyticDiff = tape.knobGrad(mod, 'DIFF');
const kAnalyticW1_0 = tape.gradOf(W1).download()[0];

mod.setKnobs({ DIFF: 0.19 + eps, DECAY: 0.09 });
const klp = runForward(true);
mod.setKnobs({ DIFF: 0.19 - eps, DECAY: 0.09 });
const klm = runForward(true);
mod.setKnobs({ DIFF: 0.19, DECAY: 0.09 });
const kFdDiff = (klp - klm) / (2 * eps);

w1Cur[0] += eps; W1.upload(w1Cur);
const kw1p = runForward(true);
w1Cur[0] -= 2 * eps; W1.upload(w1Cur);
const kw1m = runForward(true);
w1Cur[0] += eps; W1.upload(w1Cur);
const kFdW1_0 = (kw1p - kw1m) / (2 * eps);

const kDiffErr = Math.abs(kAnalyticDiff - kFdDiff);
const kW1Err = Math.abs(kAnalyticW1_0 - kFdW1_0);
console.log(`Phase 2 (kernelLoss): loss=${kLoss0.toFixed(6)} kDiffErr=${kDiffErr.toExponential(3)} kW1Err=${kW1Err.toExponential(3)}`);
assert(kDiffErr < 1.5e-3, `kernelLoss DIFF grad mismatch: ${kDiffErr}`);
assert(kW1Err < 1.5e-3, `kernelLoss W1[0] grad mismatch: ${kW1Err}`);

// --- Phase 3: Joint Adam optimization of MLP weights + .bk @knobs ---
const initW1 = new Float32Array(W1.download());
const initDiff = tape.knobValue(mod, 'DIFF');
const initDecay = tape.knobValue(mod, 'DECAY');
const initialLoss = runForward(false);
let finalLoss = initialLoss;
for (let step = 0; step < 60; step++) {
    finalLoss = runForward(false);
    tape.backward();
    tape.adamStep({ lr: 0.03 });
}
finalLoss = runForward(false);
const endW1 = W1.download();
const endDiff = tape.knobValue(mod, 'DIFF');
const endDecay = tape.knobValue(mod, 'DECAY');

let w1Delta = 0;
for (let i = 0; i < endW1.length; i++) {
    assert(Number.isFinite(endW1[i]), `NaN/Inf in W1[${i}]`);
    w1Delta = Math.max(w1Delta, Math.abs(endW1[i] - initW1[i]));
}
assert(Number.isFinite(finalLoss) && Number.isFinite(endDiff) && Number.isFinite(endDecay), 'Non-finite values after Adam');
console.log(`Phase 3 (Joint Adam 60 steps): loss ${initialLoss.toFixed(6)} -> ${finalLoss.toFixed(6)} (ratio=${(finalLoss / initialLoss).toFixed(4)}), w1Delta=${w1Delta.toFixed(4)}, DIFF ${initDiff.toFixed(4)}->${endDiff.toFixed(4)}, DECAY ${initDecay.toFixed(4)}->${endDecay.toFixed(4)}`);
assert(finalLoss < initialLoss * 0.05, `Expected >95% loss drop, got ${initialLoss} -> ${finalLoss}`);
assert(w1Delta > 1e-3, `Expected MLP weights to move under joint Adam, got ${w1Delta}`);
assert(Math.abs(endDiff - initDiff) > 1e-3 || Math.abs(endDecay - initDecay) > 1e-3, 'Expected .bk @knobs to move under joint Adam');

console.log('PASS: test_tensor_kernel_diff_tape');
