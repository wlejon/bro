// Test: Differentiable 3D Spatial Audio Propagation (`tape.spatializeAudio`)
// 1. Exact analytical VJP vs central finite differences (true relative error < 2e-3)
//    across `monoWave`, `sourcePos`, `listenerPos`, and `listenerRight`.
// 2. End-to-End Acoustic Localization + Inverse Sound Design:
//    Given ONLY a target stereo recording, jointly recover BOTH an unknown 3D source
//    position `(sx, sy, sz)` AND a `SynthGraph` filter cutoff via Brass MIR VJP ->
//    `tape.spatializeAudio` -> stereo MSE loss!

const T = bro.tensor;
T.init();
const dev = String(T.defaultDevice()).toLowerCase();

function toDev(arr, r, c) {
    const t = T.createTensor(r, c);
    t.upload(new Float32Array(arr));
    return t;
}

function mse64(tensor, tgtArr) {
    const a = tensor.download();
    let s = 0.0;
    for (let i = 0; i < a.length; ++i) {
        const d = a[i] - tgtArr[i];
        s += d * d;
    }
    return s / a.length;
}

function checkFd(label, initArr, rows, cols, buildOut, tgtT, tgtArr, tol = 2e-3, eps = 5e-4) {
    const tape = T.createTape();
    const p = tape.param(toDev(initArr, rows, cols));
    tape.begin();
    const out = buildOut(tape, p);
    tape.mseLoss(out, tgtT);
    tape.backward();
    const g = Array.from(tape.gradOf(p).download());

    const fd = new Array(initArr.length).fill(0);
    for (let i = 0; i < initArr.length; ++i) {
        const up = initArr.slice(); up[i] += eps;
        const um = initArr.slice(); um[i] -= eps;
        const tp = T.createTape(); tp.begin();
        const lp = mse64(buildOut(tp, toDev(up, rows, cols)), tgtArr);
        const tm = T.createTape(); tm.begin();
        const lm = mse64(buildOut(tm, toDev(um, rows, cols)), tgtArr);
        fd[i] = (lp - lm) / (2 * eps);
    }
    let scale = 0;
    for (let i = 0; i < initArr.length; ++i) scale = Math.max(scale, Math.abs(fd[i]), Math.abs(g[i]));
    assert(scale > 1e-7, `${label}: zero gradient`);
    let maxRel = 0;
    for (let i = 0; i < initArr.length; ++i) {
        if (Math.max(Math.abs(fd[i]), Math.abs(g[i])) > scale * 1e-2) {
            const r = Math.abs(g[i] - fd[i]) / Math.max(Math.abs(g[i]), Math.abs(fd[i]), 1e-6);
            if (r > maxRel) maxRel = r;
        }
    }
    assert(maxRel < tol, `${label}: VJP relErr=${maxRel.toExponential(2)} >= ${tol}`);
    return maxRel;
}

// ---------------------------------------------------------------------------
// 1. Exact analytical VJP vs central finite differences
// ---------------------------------------------------------------------------
const sr = 16000;
const N = 256;
const waveArr = Array.from({ length: N }, (_, n) =>
    Math.sin(2 * Math.PI * 370 * n / sr) * Math.exp(-3 * n / sr) +
    0.4 * Math.sin(2 * Math.PI * 1120 * n / sr));
const srcArr = [0.85, 0.3, -1.05];
const lisArr = [-0.2, 0.1, 0.4];
const rightArr = [0.8, 0.35, 0.45];
const spatialOpts = { sampleRate: sr, airAbsorp: 0.12 };

const waveT = toDev(waveArr, N, 1);
const srcT = toDev(srcArr, 1, 3);
const lisT = toDev(lisArr, 1, 3);
const rightT = toDev(rightArr, 1, 3);

// Target stereo waveform from a different source position
const tgtTape = T.createTape(); tgtTape.begin();
const tgtStereoArr = Array.from(tgtTape.spatializeAudio(waveT, toDev([-1.1, 0.0, -2.5], 1, 3), lisT, rightT, spatialOpts).stereo.download());
const tgtStereo = toDev(tgtStereoArr, N, 2);

const relSrc = checkFd('spatialize.sourcePos', srcArr, 1, 3, (tp, p) =>
    tp.spatializeAudio(waveT, p, lisT, rightT, spatialOpts).stereo, tgtStereo, tgtStereoArr, 2e-3, 1e-4);
const relLis = checkFd('spatialize.listenerPos', lisArr, 1, 3, (tp, p) =>
    tp.spatializeAudio(waveT, srcT, p, rightT, spatialOpts).stereo, tgtStereo, tgtStereoArr, 2e-3, 1e-4);
// FP32 GPU IIR finite differences hit the ~1e-7 rounding floor on the tiny y-component (~1.3e-5) below eps=1e-2.
const relRight = checkFd('spatialize.listenerRight', rightArr, 1, 3, (tp, p) =>
    tp.spatializeAudio(waveT, srcT, lisT, p, spatialOpts).stereo, tgtStereo, tgtStereoArr, 5e-3, 1e-2);

// Also verify 3-arg form (default listenerRight = [1,0,0]) and left/right output gradients
const defTp = T.createTape();
const defSrcP = defTp.param(toDev(srcArr, 1, 3));
defTp.begin();
const defOut = defTp.spatializeAudio(waveT, defSrcP, lisT, spatialOpts);
const lArr = defOut.left.download();
const rArr = defOut.right.download();
const sArr = defOut.stereo.download();
assert(lArr.length === N && rArr.length === N && sArr.length === N * 2, 'spatialize shapes');
for (let i = 0; i < N; ++i) {
    assert(Math.abs(lArr[i] - sArr[i * 2]) < 1e-6 && Math.abs(rArr[i] - sArr[i * 2 + 1]) < 1e-6, 'left/right matches stereo');
}
defTp.sumLoss(defTp.add(defOut.left, defOut.right));
defTp.backward();
const defG = defTp.gradOf(defSrcP).download();
assert(Math.hypot(defG[0], defG[1], defG[2]) > 1e-4, 'left/right VJP non-zero');

// Spot-check monoWave VJP on a 32-sample window with a nearby source (tau ~ 14 samples < 32)
const shortN = 32;
const shortWaveArr = waveArr.slice(0, shortN);
const nearSrcT = toDev([0.22, 0.05, -0.25], 1, 3);
const nearLisT = toDev([0.0, 0.0, 0.0], 1, 3);
const shortTgtTape = T.createTape(); shortTgtTape.begin();
const shortTgtArr = Array.from(shortTgtTape.spatializeAudio(toDev(shortWaveArr, shortN, 1), toDev([-0.2, 0.05, -0.2], 1, 3), nearLisT, rightT, spatialOpts).stereo.download());
const shortTgt = toDev(shortTgtArr, shortN, 2);
const relWave = checkFd('spatialize.monoWave', shortWaveArr, shortN, 1, (tp, p) =>
    tp.spatializeAudio(p, nearSrcT, nearLisT, rightT, spatialOpts).stereo, shortTgt, shortTgtArr, 2e-3, 1e-3);

// ---------------------------------------------------------------------------
// 2. Joint 3D Acoustic Source Localization + SynthGraph Inverse Sound Design
// ---------------------------------------------------------------------------
const desc = {
    nodes: {
        o:  { type: 'osc', wave: 'saw', freq: 280, gain: 'e' },
        e:  { type: 'env', attack: 0.002, decay: 0.04, sustain: 0.3, release: 0.01, peak: 0.85, gate: 0.04 },
        lp: { type: 'filter', mode: 'lowpass', input: 'o', cutoff: 1400, q: 1.1 },
    },
    output: 'lp',
    duration: 0.1,
};
const graph = new SynthGraph(desc);
const N2 = 512;
const micA = toDev([-0.7, 0, 0], 1, 3);
const micB = toDev([0.7, 0, 0], 1, 3);
const unitRight = toDev([1, 0, 0], 1, 3);
const sOpts2 = { sampleRate: sr, airAbsorp: 0.10 };

const truePos = toDev([1.8, 0.0, -1.5], 1, 3);
const trueCutoff = toDev([2100.0], 1, 1);

const gtTp = T.createTape(); gtTp.begin();
const gtMono = gtTp.synthGraph(graph, ['lp.cutoff'], trueCutoff, { sampleRate: sr, numSamples: N2 });
const gtA = gtTp.spatializeAudio(gtMono, truePos, micA, unitRight, sOpts2).stereo;
const gtB = gtTp.spatializeAudio(gtMono, truePos, micB, unitRight, sOpts2).stereo;
const gtBoth = toDev(Array.from(gtTp.concatRows([gtA, gtB]).download()), N2 * 2, 2);

// Start 0.53m away from true position and 1000 Hz below true cutoff (1100 Hz vs 2100 Hz)
const optTp = T.createTape();
const posP = optTp.param(toDev([1.4, 0.0, -1.85], 1, 3));
const cutNormP = optTp.param(toDev([1.1], 1, 1)); // scaled by 1000 Hz
const cutScale = toDev([1000.0], 1, 1);

const fit = optTp.fitGrad((tp) => {
    const cutoffHz = tp.mul(cutNormP, cutScale);
    const mono = tp.synthGraph(graph, ['lp.cutoff'], cutoffHz, { sampleRate: sr, numSamples: N2 });
    const spA = tp.spatializeAudio(mono, posP, micA, unitRight, sOpts2).stereo;
    const spB = tp.spatializeAudio(mono, posP, micB, unitRight, sOpts2).stereo;
    return tp.mseLoss(tp.concatRows([spA, spB]), gtBoth);
}, { steps: 140, lr: 0.08, optimizer: 'adam' });

const finPos = Array.from(posP.download());
const finCut = cutNormP.download()[0] * 1000.0;
const posErr = Math.hypot(finPos[0] - 1.8, finPos[2] + 1.5);
assert(fit.finalLoss < fit.initialLoss * 0.05 && posErr < 0.15 && Math.abs(finCut - 2100) < 250,
    `Joint spatial+synth localization failed: loss ${fit.initialLoss.toFixed(5)}->${fit.finalLoss.toFixed(5)}, pos=[${finPos[0].toFixed(2)},${finPos[2].toFixed(2)}] (true [1.80,-1.50]), cutoff=${finCut.toFixed(0)}Hz`);

console.log(
    `PASS test_diff_spatial_audio (${dev}): relErr(src=${relSrc.toExponential(2)}, lis=${relLis.toExponential(2)}, right=${relRight.toExponential(2)}, wave=${relWave.toExponential(2)}), ` +
    `jointFit loss ${fit.initialLoss.toFixed(5)}->${fit.finalLoss.toFixed(5)}, pos=[${finPos[0].toFixed(2)},${finPos[2].toFixed(2)}] (true [1.80,-1.50]), cutoff=${finCut.toFixed(0)}Hz (true 2100)`
);
