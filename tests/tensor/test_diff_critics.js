// Differentiable bro.eye & bro.ear Critics Verification:
//   1. FD grad checks on target-free `tape.eyeCriticLoss` (luminance, contrast, rule-of-thirds
//      centroid, coverage, color mood, TV smoothness) and `tape.earCriticLoss` (RMS, spectral
//      centroid Hz, decay ratio, spectral flatness).
//   2. Closed-loop gradient-driven `bro.eye.fitGrad` optimizing a 3D mesh's vertex position +
//      PBR albedo directly from a reference-free composition & color-mood critique!
//   3. Closed-loop `tape.fitGrad` optimizing `tape.modalSynth` frequency, t60 decay, and gain
//      directly from a reference-free `earCriticLoss` acoustic target!

const T = bro.tensor;
T.init();
// Runs on the default backend (Metal, Vulkan, CUDA or CPU).
const dev = String(T.defaultDevice()).toLowerCase();

function makeT(arr, rows, cols) {
    const t = T.createTensor(rows, cols);
    t.upload(new Float32Array(arr));
    return t;
}

function checkGradFd(name, initArr, rows, cols, buildLoss, tol = 2e-2, eps = 1e-3) {
    const tape = T.createTape();
    const p = tape.param(makeT(initArr, rows, cols));
    tape.begin();
    buildLoss(tape, p);
    tape.backward();
    const g = Array.from(tape.gradOf(p).download());

    const n = Math.min(initArr.length, 24);
    const fd = [];
    for (let i = 0; i < n; ++i) {
        const up = initArr.slice(); up[i] += eps;
        const um = initArr.slice(); um[i] -= eps;
        const tp = T.createTape(); tp.begin();
        const lp = buildLoss(tp, makeT(up, rows, cols));
        const tm = T.createTape(); tm.begin();
        const lm = buildLoss(tm, makeT(um, rows, cols));
        fd.push((lp - lm) / (2 * eps));
    }
    // Error relative to the gradient's largest checked entry.
    const scale = Math.max(1e-6, ...fd.map(Math.abs), ...g.slice(0, n).map(Math.abs));
    let maxRel = 0;
    for (let i = 0; i < n; ++i) {
        const rel = Math.abs(g[i] - fd[i]) / scale;
        if (rel > maxRel) maxRel = rel;
        assert(rel <= tol, `${name}[${i}] grad=${g[i].toFixed(5)} fd=${fd[i].toFixed(5)} rel=${rel.toFixed(4)} (scale ${scale.toExponential(2)})`);
    }
    console.log(`  [PASS] ${name} (${dev}): maxRelErr=${maxRel.toExponential(2)}`);
}

// 1. eyeCriticLoss FD grad check
{
    const W = 6, H = 6;
    const img0 = Array.from({ length: W * H * 4 }, (_, i) => 0.15 + 0.6 * ((i * 37 % 100) / 100));
    checkGradFd('eyeCriticLoss', img0, W * H, 4, (tape, im) => tape.eyeCriticLoss(im, {
        width: W, height: H,
        targetLuminance: 0.45, targetContrast: 0.2,
        targetCentroid: [0.33, 0.33], targetCoverage: 0.5,
        targetColor: [0.6, 0.4, 0.3], tvWeight: 0.1,
    }));
}

// 2. earCriticLoss FD grad check
{
    const N = 64;
    const wave0 = Array.from({ length: N }, (_, n) => 0.3 * Math.exp(-n / 30) * Math.sin(2 * Math.PI * 6 * n / N) + 0.05 * Math.cos(2 * Math.PI * 15 * n / N));
    checkGradFd('earCriticLoss', wave0, 1, N, (tape, w) => tape.earCriticLoss(w, {
        sampleRate: 8000, maxBins: 32,
        targetRms: 0.25, targetCentroidHz: 1100,
        targetDecay: 0.4, targetFlatness: 0.2,
    }));
}

// 3. Closed-loop reference-free visual optimization via bro.eye.fitGrad -> rasterizeMesh!
{
    assert(typeof bro.eye.fitGrad === 'function', 'bro.eye.fitGrad available');
    const tape = T.createTape();
    const verts = tape.param(makeT([-0.3, -0.3, 0.0,  0.3, -0.3, 0.0,  0.0, 0.3, 0.0], 3, 3));
    const attrs = tape.param(makeT([0.2, 0.2, 0.8, 0.5, 0.1, 0.0,  0.2, 0.2, 0.8, 0.5, 0.1, 0.0,  0.2, 0.2, 0.8, 0.5, 0.1, 0.0], 3, 6));
    const light = makeT([0.2, 0.5, 1.0, 1.2, 1.2, 1.2, 0.2], 1, 7);
    const cam = makeT([0.0, 0.0, 2.2, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.9], 1, 10);
    const rep = bro.eye.fitGrad(tape, (tp) => {
        const img = tp.rasterizeMesh(verts, [0, 1, 2], attrs, light, cam, { width: 16, height: 16, sigma: 5e-3, gamma: 5e-2 });
        return tp.eyeCriticLoss(img, {
            width: 16, height: 16,
            targetCentroid: [0.65, 0.35], // push triangle to rule-of-thirds upper-right!
            targetColor: [0.4, 0.25, 0.1],
            targetCoverage: 0.28,
            centroidWeight: 4.0,
        });
    }, { steps: 30, lr: 0.06, clipGradNorm: 5.0 });
    assert(rep.finalLoss < rep.initialLoss * 0.1, `eye.fitGrad did not converge: ${rep.initialLoss} -> ${rep.finalLoss}`);
    console.log(`  [PASS] bro.eye.fitGrad reference-free mesh composition (${dev}): loss ${rep.initialLoss.toFixed(4)} -> ${rep.finalLoss.toFixed(5)}`);
}

// 4. Closed-loop reference-free acoustic optimization via tape.fitGrad -> modalSynth!
{
    const tape = T.createTape();
    // 2 modes: [freqHz, t60, gain, phase]
    const modes = tape.param(makeT([400.0, 0.12, 0.3, 0.0,  1100.0, 0.08, 0.15, 0.0], 2, 4));
    const rep = tape.fitGrad((tp) => {
        const wave = tp.modalSynth(modes, 128, { sampleRate: 8000 });
        return tp.earCriticLoss(wave, {
            sampleRate: 8000, maxBins: 64,
            targetRms: 0.35, targetCentroidHz: 950.0, targetDecay: 0.55,
            rmsWeight: 2.0, centroidWeight: 2.0, decayWeight: 2.0,
        });
    }, { steps: 30, lr: 0.05, clipGradNorm: 5.0 });
    assert(rep.finalLoss < rep.initialLoss * 0.25, `ear fitGrad did not converge: ${rep.initialLoss} -> ${rep.finalLoss}`);
    console.log(`  [PASS] tape.fitGrad reference-free modalSynth acoustic design (${dev}): loss ${rep.initialLoss.toFixed(4)} -> ${rep.finalLoss.toFixed(5)}`);
}

console.log('test_diff_critics OK');
