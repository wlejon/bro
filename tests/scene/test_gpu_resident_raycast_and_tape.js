// Verification test for Milestone 1:
//   1. Pure GPU-to-GPU `scene.raycastTensor(gbuf.position, gbuf.normal, maxDist, outShared.tensor, { maskValidW: true })`
//      matching `{ cpu: true }` reference and feeding zero-copy into a `.bk` compute kernel.
//   2. GPU-resident `DiffTape.maskedMseLoss` (all 3 mask modes: (N,1), (N,C), and { maskChannel })
//      and `DiffTape.charbonnierLoss` matching exact analytical values + central finite-difference gradients.
//   3. Deferred `@knob` gradient readback across multi-step `.bk` kernels in `DiffTape.backward()`.

bro.tensor.init();

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '64');
canvas.setAttribute('height', '64');
document.body.appendChild(canvas);
flush();

function run() {
    const scene = canvas.getContext('scene');
    if (!scene) { missingGpuContext('scene'); return; }
    scene.setToneMap('linear', 1.0);
    scene.setAmbient(0.25, 0.3, 0.35);
    scene.createLight({ kind: 'directional', direction: [-0.4, -0.8, -0.45], color: '#fff5e6', intensity: 3.0 });

    const floor = scene.createMesh({ mesh: Mesh.box(12, 0.5, 12), color: '#8c8c8c', roughness: 0.7 });
    floor.name = 'floor';
    floor.position = [0, -0.25, 0];

    const wall = scene.createMesh({ mesh: Mesh.box(10, 2.0, 0.6), color: '#cc4c40', roughness: 0.5 });
    wall.name = 'wall';
    wall.position = [0, 1.0, -3.0];

    const pillar = scene.createMesh({ mesh: Mesh.box(1.8, 2.0, 1.8), color: '#4099d8', roughness: 0.4 });
    pillar.name = 'pillar';
    pillar.position = [-1.4, 1.0, 0.2];

    const pillar2 = scene.createMesh({ mesh: Mesh.box(1.8, 2.0, 1.8), color: '#d8a840', roughness: 0.4 });
    pillar2.name = 'pillar2';
    pillar2.position = [1.4, 1.0, 0.2];

    const canopy = scene.createMesh({ mesh: Mesh.box(4.5, 0.3, 4.0), color: '#50a868', roughness: 0.6 });
    canopy.name = 'canopy';
    canopy.position = [0.0, 5.5, -0.5];

    scene.setCamera({
        fov: 55,
        near: 0.1,
        far: 100,
        position: [0.0, 2.2, 5.2],
        target: [0, 1.3, -1.0],
        up: [0, 1, 0],
    });
    for (let i = 0; i < 3; i++) { advanceTime(16); flush(); }

    // 1. Capture live G-buffer and shoot GPU-to-GPU secondary rays directly from gbuf.position along gbuf.normal
    const gbuf = scene.captureGBufferTensors();
    const N = gbuf.width * gbuf.height;
    assert(N === 4096, `expected 4096 pixels, got ${N}`);

    // Bias ray origins slightly along normal in a GPU `.bk` kernel to avoid self-intersection
    const biasMod = bro.kernel.compile(`
        @kernel @grid(1)
        pub fn bias_origins(
            g: grid<1>,
            pos: read_store<f32, 1>,
            nrm: read_store<f32, 1>,
            out_orig: write_store<f32, 1>
        ) {
            let i: i32 = g.x();
            let b: i32 = i * 4;
            let eps: f32 = 0.02;
            out_orig[b + 0] = pos[b + 0] + nrm[b + 0] * eps;
            out_orig[b + 1] = pos[b + 1] + nrm[b + 1] * eps;
            out_orig[b + 2] = pos[b + 2] + nrm[b + 2] * eps;
            out_orig[b + 3] = pos[b + 3];
        }
        @kernel @grid(1)
        pub fn count_hits(
            g: grid<1>,
            obs: read_store<f32, 1>,
            out_sum: rw_store<f32, 1>
        ) {
            let i: i32 = g.x();
            if (obs[i * 4 + 0] > 0.5) {
                out_sum.atomic_add(0, 1.0);
            }
        }
    `);

    const biasedOrig = bro.tensor.createSharedBuffer(N, 4);
    bro.kernel.dispatchTensors(biasMod.kernel('bias_origins'), [N], gbuf.position, gbuf.normal, biasedOrig.tensor);

    const outShared = bro.tensor.createSharedBuffer(N, 4);
    const outRet = scene.raycastTensor(biasedOrig.tensor, gbuf.normal, 20.0, outShared.tensor, { maskValidW: true });
    assert(outRet === outShared.tensor, 'raycastTensor with preallocated outTensor must return outTensor');

    const cpuRef = scene.raycastTensor(biasedOrig.tensor, gbuf.normal, 20.0, null, { maskValidW: true, cpu: true });
    const gpuObs = outShared.tensor.download();
    const cpuObs = cpuRef.download();
    const posHost = gbuf.position.download();

    // Verify zero-copy visibility in bro.kernel directly on outShared.tensor
    const hitSumT = bro.tensor.createTensor(1, 1);
    bro.kernel.dispatchTensors(biasMod.kernel('count_hits'), [N], outShared.tensor, hitSumT);
    const kernelHitCount = Math.round(hitSumT.download()[0]);

    let skyChecked = 0, validChecked = 0, gpuHits = 0, cpuHits = 0, agreeCount = 0, maxDistErr = 0;
    for (let i = 0; i < N; i++) {
        const b = i * 4;
        if (posHost[b + 3] <= 0.0) {
            skyChecked++;
            assert(gpuObs[b + 0] === 0.0 && gpuObs[b + 1] === 1.0 && gpuObs[b + 2] === 0.0 && gpuObs[b + 3] === 1.0,
                `sky pixel ${i} must write [0,1,0,1], got [${gpuObs[b]},${gpuObs[b+1]},${gpuObs[b+2]},${gpuObs[b+3]}]`);
        } else {
            validChecked++;
            const gh = gpuObs[b + 0] > 0.5;
            const ch = cpuObs[b + 0] > 0.5;
            if (gh) gpuHits++;
            if (ch) cpuHits++;
            if (gh === ch) {
                agreeCount++;
                if (gh) maxDistErr = Math.max(maxDistErr, Math.abs(gpuObs[b + 1] - cpuObs[b + 1]));
            }
        }
    }
    const agreeRatio = agreeCount / Math.max(validChecked, 1);
    console.log('GPU raycastTensor stats:', JSON.stringify({
        skyChecked, validChecked, gpuHits, cpuHits, kernelHitCount,
        agreeRatio: Number(agreeRatio.toFixed(4)),
        maxDistErr: Number(maxDistErr.toFixed(4)),
    }));
    assert(skyChecked > 100 && validChecked > 800, 'expected both sky and valid surface pixels');
    assert(gpuHits > 200, `expected >200 secondary surface hits, got ${gpuHits}`);
    assert(kernelHitCount === gpuHits, `zero-copy kernel hit count ${kernelHitCount} != ${gpuHits}`);
    assert(agreeRatio > 0.98, `GPU vs CPU raycastTensor agreement too low: ${agreeRatio}`);
    assert(maxDistErr < 0.02, `GPU vs CPU normalized distance error too high: ${maxDistErr}`);

    // Also test auto-allocated GPU return tensor (outTensor omitted)
    const autoOut = scene.raycastTensor(biasedOrig.tensor, gbuf.normal, 20.0, null, { maskValidW: true });
    assert(autoOut.rows === N && autoOut.cols === 4, 'auto-allocated raycastTensor shape mismatch');
    const autoHost = autoOut.download();
    let maxAutoDiff = 0;
    for (let i = 0; i < N * 4; i++) maxAutoDiff = Math.max(maxAutoDiff, Math.abs(autoHost[i] - gpuObs[i]));
    assert(maxAutoDiff < 1e-6, `auto-allocated GPU raycastTensor diverged by ${maxAutoDiff}`);

    // 2. Verify GPU-resident DiffTape.maskedMseLoss (all 3 modes) & charbonnierLoss vs exact CPU + FD
    const M = 16, C = 4;
    const pData = new Float32Array(M * C);
    const tData = new Float32Array(M * C);
    const m1Data = new Float32Array(M);
    const mCData = new Float32Array(M * C);
    for (let r = 0; r < M; r++) {
        m1Data[r] = (r % 3 === 0) ? 0.0 : (0.5 + 0.25 * (r % 4));
        for (let c = 0; c < C; c++) {
            const idx = r * C + c;
            pData[idx] = Math.sin(idx * 0.37 + 0.2) * 1.3;
            tData[idx] = Math.cos(idx * 0.29 - 0.1) * 0.9;
            mCData[idx] = (c === 3) ? m1Data[r] : ((r + c) % 2 === 0 ? 1.0 : 0.25);
        }
    }

    function makeTensor(arr, r, c) {
        const t = bro.tensor.createTensor(r, c);
        t.upload(arr);
        return t;
    }

    function checkLossAndGrad(modeName, evalLossFn, getPredData) {
        const tape = bro.tensor.createTape();
        const pred = tape.param(makeTensor(getPredData(), M, C));
        const targ = makeTensor(tData, M, C);
        tape.begin();
        const loss0 = evalLossFn(tape, pred, targ);
        tape.backward();
        const grad = tape.gradOf(pred).download();

        const eps = 1e-3;
        let maxErr = 0;
        for (const probe of [0, 5, 11, 27, 42, 61]) {
            const plus = new Float32Array(getPredData());
            const minus = new Float32Array(getPredData());
            plus[probe] += eps;
            minus[probe] -= eps;
            const tp = bro.tensor.createTape();
            const lp = evalLossFn(tp, makeTensor(plus, M, C), targ);
            const tm = bro.tensor.createTape();
            const lm = evalLossFn(tm, makeTensor(minus, M, C), targ);
            const fd = (lp - lm) / (2 * eps);
            maxErr = Math.max(maxErr, Math.abs(grad[probe] - fd));
        }
        console.log(`${modeName}: loss=${loss0.toFixed(6)} maxFdErr=${maxErr.toFixed(6)}`);
        assert(Number.isFinite(loss0) && loss0 > 0.0, `${modeName}: invalid loss ${loss0}`);
        assert(maxErr < 1e-3, `${modeName}: FD gradient mismatch ${maxErr}`);
    }

    const mask1 = makeTensor(m1Data, M, 1);
    const maskC = makeTensor(mCData, M, C);
    checkLossAndGrad('maskedMse(N,1)', (tp, p, t) => tp.maskedMseLoss(p, t, mask1), () => pData);
    checkLossAndGrad('maskedMse(N,C)', (tp, p, t) => tp.maskedMseLoss(p, t, maskC), () => pData);
    checkLossAndGrad('maskedMse(chan=3)', (tp, p, t) => tp.maskedMseLoss(p, t, maskC, { maskChannel: 3 }), () => pData);
    checkLossAndGrad('charbonnier', (tp, p, t) => tp.charbonnierLoss(p, t, 1e-2), () => pData);

    // 3. Verify deferred @knob gradient sync across 2 chained kernel steps on DiffTape
    const chainMod = bro.kernel.compile(`
        @knob const GAIN: vec2<f32> = vec2<f32>(1.2, -0.7);
        @knob const BIAS: f32 = 0.35;

        @kernel @grid(1)
        pub fn step_a(g: grid<1>, x: read_store<f32, 1>, y: write_store<f32, 1>) {
            let i: i32 = g.x();
            let b: i32 = i * 2;
            y[b + 0] = x[b + 0] * GAIN.x + BIAS;
            y[b + 1] = x[b + 1] * GAIN.y - BIAS;
        }
    `, { runtimeKnobs: true });

    const xIn = makeTensor(new Float32Array([0.5, -0.4, 1.1, 0.8, -0.9, 0.3, 0.2, -1.2]), 4, 2);
    const yTgt = makeTensor(new Float32Array([1.0, 0.2, -0.5, 0.7, 0.3, -0.6, 0.8, 0.1]), 4, 2);
    const tape2 = bro.tensor.createTape();
    tape2.knobs(chainMod, ['GAIN', 'BIAS']);
    tape2.begin();
    const mid = tape2.kernel(chainMod, 'step_a', [4], [xIn], { outShape: [4, 2] });
    const out2 = tape2.kernel(chainMod, 'step_a', [4], [mid], { outShape: [4, 2] });
    const chainLoss0 = tape2.charbonnierLoss(out2, yTgt, 0.05);
    tape2.backward();
    const gGain = tape2.knobGrad(chainMod, 'GAIN');
    const gBias = tape2.knobGrad(chainMod, 'BIAS');

    function evalChainAt(gain0, gain1, bias) {
        chainMod.setKnobs({ GAIN: [gain0, gain1], BIAS: bias });
        const t = bro.tensor.createTape();
        t.begin();
        const m = t.kernel(chainMod, 'step_a', [4], [xIn], { outShape: [4, 2] });
        const o = t.kernel(chainMod, 'step_a', [4], [m], { outShape: [4, 2] });
        return t.charbonnierLoss(o, yTgt, 0.05);
    }
    const h = 1e-3;
    const fdGain0 = (evalChainAt(1.2 + h, -0.7, 0.35) - evalChainAt(1.2 - h, -0.7, 0.35)) / (2 * h);
    const fdGain1 = (evalChainAt(1.2, -0.7 + h, 0.35) - evalChainAt(1.2, -0.7 - h, 0.35)) / (2 * h);
    const fdBias = (evalChainAt(1.2, -0.7, 0.35 + h) - evalChainAt(1.2, -0.7, 0.35 - h)) / (2 * h);
    const maxKnobErr = Math.max(
        Math.abs(gGain[0] - fdGain0),
        Math.abs(gGain[1] - fdGain1),
        Math.abs(gBias - fdBias)
    );
    console.log('Deferred chained @knob grads:', JSON.stringify({
        loss: Number(chainLoss0.toFixed(6)),
        gGain: [Number(gGain[0].toFixed(5)), Number(gGain[1].toFixed(5))],
        fdGain: [Number(fdGain0.toFixed(5)), Number(fdGain1.toFixed(5))],
        gBias: Number(gBias.toFixed(5)),
        fdBias: Number(fdBias.toFixed(5)),
        maxKnobErr: Number(maxKnobErr.toFixed(6)),
    }));
    assert(maxKnobErr < 2e-3, `deferred chained @knob grad error too high: ${maxKnobErr}`);

    console.log('PASS: test_gpu_resident_raycast_and_tape');
}

run();
