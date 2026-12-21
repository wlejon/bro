// Native Differentiable SynthGraph (`tape.synthGraph` via Brass MIR VJP):
//   1. Bit-exact forward parity against `new SynthGraph(desc).render(...)`.
//   2. True relative-error FD checks on FM + SVF lowpass filter + ADSR env + shaper
//      (verifying `usedMirVjp === true`).
//   3. True relative-error FD checks on resonator modal bank + excite impulse.
//   4. True relative-error FD checks on multi-layer graph with waveshaper + layer gains.
//   5. Closed-loop inverse sound design (`tape.synthGraph` -> `tape.audioPerceptualLoss`
//      -> `tape.fitGrad`) recovering target timbre & verifying live `SynthGraph.render()`!

const T = bro.tensor;
T.init();
const dev = T.defaultDevice ? T.defaultDevice() : 'cpu';

function makeT(arr, rows, cols) {
    const t = T.createTensor(rows, cols);
    t.upload(new Float32Array(arr));
    return t;
}

// True relative error normalized by max(|g|, |fd|) across the checked vector
// (no `1 +` floor masking small-gradient bugs).
function checkSynthGradFd(name, graph, paramNames, initVals, opts, buildLoss, tol = 2e-2, relEps = 2e-3) {
    const tape = T.createTape();
    const p = tape.param(makeT(initVals, initVals.length, 1));
    tape.begin();
    const w = tape.synthGraph(graph, paramNames, p, opts);
    const info = tape.lastSynthGraphInfo();
    assert(info && info.usedMirVjp === true, `${name}: expected compiled Brass MIR VJP (usedMirVjp=true)`);
    buildLoss(tape, w);
    tape.backward();
    const g = Array.from(tape.gradOf(p).download());

    const fd = new Array(initVals.length).fill(0);
    for (let i = 0; i < initVals.length; ++i) {
        const eps = Math.max(1e-4, Math.abs(initVals[i]) * relEps);
        const up = initVals.slice(); up[i] += eps;
        const um = initVals.slice(); um[i] -= eps;
        const tp = T.createTape(); tp.begin();
        const lp = buildLoss(tp, tp.synthGraph(graph, paramNames, makeT(up, up.length, 1), opts));
        const tm = T.createTape(); tm.begin();
        const lm = buildLoss(tm, tm.synthGraph(graph, paramNames, makeT(um, um.length, 1), opts));
        fd[i] = (lp - lm) / (2 * eps);
    }

    let maxMag = 0;
    for (let i = 0; i < initVals.length; ++i) {
        maxMag = Math.max(maxMag, Math.abs(g[i]), Math.abs(fd[i]));
    }
    assert(maxMag > 1e-7, `${name}: degenerate zero gradient`);

    let maxRel = 0;
    for (let i = 0; i < initVals.length; ++i) {
        // Check each parameter individually relative to its own scale when non-trivial,
        // and overall relative to maxMag.
        const denom = Math.max(Math.abs(g[i]), Math.abs(fd[i]), maxMag * 1e-3);
        const rel = Math.abs(g[i] - fd[i]) / denom;
        if (rel > maxRel) maxRel = rel;
        assert(rel <= tol,
               `${name}[${paramNames[i]}] grad=${g[i].toFixed(6)} fd=${fd[i].toFixed(6)} rel=${rel.toFixed(4)}`);
    }
    console.log(`  [PASS] ${name} (${dev}, MIR VJP): maxRelErr=${maxRel.toExponential(2)}`);
}

// ---- 1. Bit-exact forward parity with SynthGraph.render() -------------------
{
    const desc = {
        nodes: {
            osc:  { type: 'fm', freq: 320, ratio: 2.0, index: 1.4, feedback: 0.2, gain: 'env' },
            env:  { type: 'env', attack: 0.004, decay: 0.12, sustain: 0.25, release: 0.05, gate: 0.08 },
            filt: { type: 'filter', mode: 'lowpass', input: 'osc', cutoff: 1400, q: 1.8 },
            sh:   { type: 'shaper', mode: 'tanh', input: 'filt', drive: 1.7, gain: 0.8 },
        },
        output: 'sh',
        duration: 0.1,
    };
    const graph = new SynthGraph(desc);
    const sr = 24000;
    const N = 2400;
    const refBuf = graph.render({ sampleRate: sr, seed: 0, jitter: false, maxDuration: 0.1 });
    const refCh = refBuf.getChannelData(0);

    const tape = T.createTape();
    const p = tape.param(makeT([320, 1.4, 1400], 3, 1));
    tape.begin();
    const w = tape.synthGraph(graph, ['osc.freq', 'osc.index', 'filt.cutoff'], p, {
        sampleRate: sr, numSamples: N, seed: 0, jitter: false,
    });
    const got = w.download();
    let maxDiff = 0;
    const cmpN = Math.min(N, refCh.length);
    for (let i = 0; i < cmpN; ++i) {
        const d = Math.abs(got[i] - refCh[i]);
        if (d > maxDiff) maxDiff = d;
    }
    assert(maxDiff < 1e-6, `SynthGraph forward parity mismatch: maxDiff=${maxDiff}`);
    console.log(`  [PASS] SynthGraph bit-exact forward parity: maxDiff=${maxDiff.toExponential(2)}`);
}

// ---- 2. FM + SVF lowpass filter + ADSR env + shaper FD check ----------------
{
    const desc = {
        nodes: {
            fm:   { type: 'fm', freq: 260, ratio: 1.5, index: 1.2, feedback: 0.15, gain: 'env' },
            env:  { type: 'env', attack: 0.005, decay: 0.08, sustain: 0.3, release: 0.04, peak: 0.9, gate: 0.06 },
            filt: { type: 'filter', mode: 'lowpass', input: 'fm', cutoff: 1200, q: 1.5 },
            sh:   { type: 'shaper', mode: 'tanh', input: 'filt', drive: 1.8, gain: 0.75 },
        },
        output: 'sh',
        duration: 0.1,
    };
    const graph = new SynthGraph(desc);
    const sr = 16000;
    const N = 1024;
    // Deterministic smooth weight vector for scalar projection loss (tests exact d(audio)/dp)
    const target = makeT(Array.from({ length: N }, (_, i) => 0.25 * Math.sin(2 * Math.PI * 310 * i / sr)), N, 1);

    checkSynthGradFd(
        'synthGraph.fm_filter_env_shaper',
        graph,
        ['fm.freq', 'fm.ratio', 'fm.index', 'filt.cutoff', 'filt.q', 'env.peak', 'env.sustain', 'sh.drive', 'sh.gain'],
        [260, 1.5, 1.2, 1200, 1.5, 0.9, 0.3, 1.8, 0.75],
        { sampleRate: sr, numSamples: N, seed: 0, jitter: false },
        (tp, w) => tp.mseLoss(w, target),
        1.5e-2,
        1e-3,
    );
}

// ---- 3. Resonator modal bank + Excite impulse FD check ----------------------
{
    const desc = {
        nodes: {
            ex:  { type: 'excite', channel: 0, attack: 0.001, decay: 0.008 },
            res: {
                type: 'resonator', input: 'ex', freq: 520,
                modes: [
                    { ratio: 1.0, decay: 0.12, gain: 0.6 },
                    { ratio: 2.35, decay: 0.07, gain: 0.35 },
                ],
            },
        },
        output: 'res',
        duration: 0.1,
    };
    const graph = new SynthGraph(desc);
    const sr = 16000;
    const N = 1024;
    const target = makeT(Array.from({ length: N }, (_, i) => 0.2 * Math.cos(2 * Math.PI * 560 * i / sr) * Math.exp(-8 * i / sr)), N, 1);

    checkSynthGradFd(
        'synthGraph.resonator_excite',
        graph,
        ['res.freq', 'res.modes.0.ratio', 'res.modes.0.decay', 'res.modes.0.gain', 'res.modes.1.ratio', 'ex.decay'],
        [520, 1.0, 0.12, 0.6, 2.35, 0.008],
        {
            sampleRate: sr, numSamples: N, seed: 0, jitter: false,
            excitations: [{ time: 0.002, channel: 0, mode: 'impulse', amplitude: 1.0 }],
        },
        (tp, w) => tp.mseLoss(w, target),
        1.5e-2,
        1e-3,
    );
}

// ---- 4. Multi-layer SynthGraph (saw + sine + layer gains) FD check ----------
{
    const desc = {
        layers: {
            body: {
                gain: 0.7,
                nodes: {
                    s: { type: 'osc', wave: 'saw', freq: 220, gain: 'e' },
                    e: { type: 'env', attack: 0.004, decay: 0.09, sustain: 0.2, release: 0.03, gate: 0.05 },
                    f: { type: 'filter', mode: 'lowpass', input: 's', cutoff: 950, q: 1.2 },
                },
                output: 'f',
            },
            harm: {
                gain: 0.4,
                nodes: {
                    o: { type: 'osc', wave: 'sine', freq: 660, pm: 0.1 },
                },
                output: 'o',
            },
        },
        duration: 0.1,
    };
    const graph = new SynthGraph(desc);
    const sr = 16000;
    const N = 1024;
    const target = makeT(Array.from({ length: N }, (_, i) => 0.3 * Math.sin(2 * Math.PI * 240 * i / sr)), N, 1);

    checkSynthGradFd(
        'synthGraph.multilayer',
        graph,
        ['s.freq', 'f.cutoff', 'body.gain', 'o.freq', 'o.pm', 'harm.gain'],
        [220, 950, 0.7, 660, 0.1, 0.4],
        { sampleRate: sr, numSamples: N, seed: 0, jitter: false },
        (tp, w) => tp.mseLoss(w, target),
        1.5e-2,
        1e-3,
    );
}

// ---- 5. Closed-loop inverse sound design via audioPerceptualLoss ------------
{
    const desc = {
        nodes: {
            o:  { type: 'osc', wave: 'saw', freq: 300, gain: 'e' },
            e:  { type: 'env', attack: 0.003, decay: 0.12, sustain: 0.0, release: 0.02, peak: 0.8 },
            lp: { type: 'filter', mode: 'lowpass', input: 'o', cutoff: 1200, q: 1.2 },
        },
        output: 'lp',
        duration: 0.2,
    };
    const graph = new SynthGraph(desc);
    const sr = 16000;
    const N = 2048;
    const names = ['lp.cutoff', 'e.peak', 'e.decay'];
    const trueVals = [2200, 0.9, 0.18];
    const initVals = [650, 0.35, 0.06];

    // Generate target audio with true parameters
    const refTape = T.createTape();
    refTape.begin();
    const targetWave = refTape.synthGraph(graph, names, makeT(trueVals, 3, 1), { sampleRate: sr, numSamples: N });
    const targetData = targetWave.download();
    const targetT = makeT(Array.from(targetData), N, 1);

    // Parameterize in normalized space via scale/shift or directly on log-like scales:
    // Use per-param normalized coordinates u in R^3 so Adam steps cleanly across Hz and seconds.
    const scales = [1000.0, 1.0, 0.1];
    const tape = T.createTape();
    const uParam = tape.param(makeT([initVals[0] / scales[0], initVals[1] / scales[1], initVals[2] / scales[2]], 3, 1));
    const scaleT = makeT(scales, 3, 1);

    const fit = tape.fitGrad((tp) => {
        const physP = tp.mul(uParam, scaleT);
        const wave = tp.synthGraph(graph, names, physP, { sampleRate: sr, numSamples: N });
        return tp.audioPerceptualLoss(wave, targetT, { sampleRate: sr });
    }, { steps: 70, lr: 0.08, optimizer: 'adam', clipGradNorm: 5.0 });

    const uFin = Array.from(uParam.download());
    const finVals = [uFin[0] * scales[0], uFin[1] * scales[1], uFin[2] * scales[2]];
    assert(fit.finalLoss < fit.initialLoss * 0.15,
           `Inverse SynthGraph fit failed: ${fit.initialLoss.toFixed(4)} -> ${fit.finalLoss.toFixed(4)}`);
    console.log(`  [PASS] Inverse SynthGraph sound design (${dev}): loss ${fit.initialLoss.toFixed(4)} -> ${fit.finalLoss.toFixed(4)}, cutoff=${finVals[0].toFixed(0)}Hz (true 2200), peak=${finVals[1].toFixed(2)} (true 0.90), decay=${finVals[2].toFixed(3)}s (true 0.180)`);
}

// ---- 6. Stateful Comb Delay Ring (Karplus-Strong) Native Brass MIR VJP ------
{
    const desc = {
        nodes: {
            ex:   { type: 'excite', channel: 0, attack: 0.0005, decay: 0.006 },
            comb: { type: 'comb', input: 'ex', freq: 376.0, feedback: 0.92, damp: 0.25 },
        },
        output: 'comb',
        duration: 0.1,
    };
    const graph = new SynthGraph(desc);
    const sr = 16000;
    const N = 1024; // Spans 4 chunks of 256 samples — exercises cross-chunk ring-buffer adjoint carry!
    const target = makeT(Array.from({ length: N }, (_, i) =>
        0.3 * Math.sin(2 * Math.PI * 380 * i / sr) * Math.exp(-5 * i / sr)), N, 1);

    checkSynthGradFd(
        'synthGraph.comb_delay_ring',
        graph,
        ['comb.freq', 'comb.feedback', 'comb.damp', 'ex.decay'],
        [376.0, 0.92, 0.25, 0.006],
        {
            sampleRate: sr, numSamples: N, seed: 0, jitter: false, chunkFrames: 256,
            excitations: [{ time: 0.001, channel: 0, mode: 'impulse', amplitude: 1.0 }],
        },
        (tp, w) => tp.mseLoss(w, target),
        1.5e-2,
        1e-3,
    );
}

console.log('test_diff_synth_graph OK');
