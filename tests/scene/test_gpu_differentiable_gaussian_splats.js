// End-to-end Milestone 4 test:
//   1. Differentiable GPU-resident 3D EWA Gaussian splat renderer (`tape.splatRender`)
//      with central finite-difference gradient parity (< 1e-3) across ALL 13 active
//      parameters of canonical `(N, 16)` splats: center(3), opacity(1), scale(3),
//      quaternion(4), and RGB color(3).
//   2. 100% GPU-resident inverse-rendering Adam loop directly on zero-copy shared
//      VRAM (`bro.tensor.createSharedBuffer(N, 16)`) achieving > 95% loss drop.
//   3. Zero-copy live hardware `GaussianSplatNode` parity:
//      `scene.createGaussianSplat({ buffer: shared.buffer, count })` sorted on GPU
//      by `PassGaussianSplatSort` matches `tape.splatRender` in linear HDR space,
//      plus `splatNode.setSplatBuffer(shared.tensor)` and `clearSplatBuffer()`.

bro.tensor.init();

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '64');
canvas.setAttribute('height', '64');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap('linear', 1.0);
    scene.setAmbient(0.0, 0.0, 0.0);
    scene.setCamera({
        fov: 50,
        near: 0.1,
        far: 50,
        position: [0.0, 0.0, 4.5],
        target: [0.0, 0.0, 0.0],
        up: [0.0, 1.0, 0.0],
    });
    for (let i = 0; i < 2; i++) { advanceTime(16); flush(); }

    function normQuat(qx, qy, qz, qw) {
        const l = Math.hypot(qx, qy, qz, qw) || 1.0;
        return [qx / l, qy / l, qz / l, qw / l];
    }

    function writeSplat(arr, idx, center, opacity, scale, quat, color) {
        const q = normQuat(quat[0], quat[1], quat[2], quat[3]);
        const b = idx * 16;
        arr[b + 0] = center[0]; arr[b + 1] = center[1]; arr[b + 2] = center[2]; arr[b + 3] = opacity;
        arr[b + 4] = scale[0];  arr[b + 5] = scale[1];  arr[b + 6] = scale[2];  arr[b + 7] = 0.0;
        arr[b + 8] = q[0];      arr[b + 9] = q[1];      arr[b + 10] = q[2];     arr[b + 11] = q[3];
        arr[b + 12] = color[0]; arr[b + 13] = color[1]; arr[b + 14] = color[2]; arr[b + 15] = 0.0;
    }

    // -------------------------------------------------------------------------
    // Check 1: Central finite-difference gradient parity across all 13 active cols
    // -------------------------------------------------------------------------
    const N_FD = 4;
    const fdHost = new Float32Array(N_FD * 16);
    writeSplat(fdHost, 0, [-0.35,  0.22,  0.40], 0.72, [0.42, 0.28, 0.34], [0.20, 0.35, -0.15, 0.90], [0.88, 0.25, 0.20]);
    writeSplat(fdHost, 1, [ 0.28, -0.18, -0.25], 0.65, [0.36, 0.48, 0.30], [-0.25, 0.15, 0.30, 0.90], [0.22, 0.80, 0.35]);
    writeSplat(fdHost, 2, [-0.08, -0.05,  0.05], 0.55, [0.50, 0.32, 0.38], [0.10, -0.30, 0.22, 0.92], [0.25, 0.38, 0.90]);
    writeSplat(fdHost, 3, [ 0.15,  0.30, -0.55], 0.80, [0.32, 0.38, 0.28], [0.30, 0.10, -0.25, 0.91], [0.92, 0.75, 0.22]);

    const fdTargetHost = new Float32Array(N_FD * 16);
    writeSplat(fdTargetHost, 0, [-0.15,  0.10,  0.35], 0.60, [0.35, 0.35, 0.35], [0.05, 0.15, -0.05, 0.98], [0.65, 0.45, 0.35]);
    writeSplat(fdTargetHost, 1, [ 0.18, -0.05, -0.20], 0.75, [0.42, 0.34, 0.34], [-0.10, 0.05, 0.15, 0.98], [0.35, 0.65, 0.55]);
    writeSplat(fdTargetHost, 2, [ 0.05,  0.08,  0.10], 0.50, [0.40, 0.40, 0.40], [0.00, -0.10, 0.10, 0.99], [0.45, 0.55, 0.75]);
    writeSplat(fdTargetHost, 3, [ 0.05,  0.15, -0.45], 0.70, [0.36, 0.32, 0.32], [0.15, 0.05, -0.10, 0.98], [0.75, 0.60, 0.40]);

    const splatsFd = bro.tensor.createTensor(N_FD, 16);
    splatsFd.upload(fdHost);
    const splatsFdTgt = bro.tensor.createTensor(N_FD, 16);
    splatsFdTgt.upload(fdTargetHost);

    const W_FD = 32, H_FD = 32;
    const tapeFdTgt = bro.tensor.createTape();
    tapeFdTgt.begin();
    const targetFdImg = tapeFdTgt.splatRender(splatsFdTgt, scene, W_FD, H_FD);

    const tapeFd = bro.tensor.createTape();
    tapeFd.param(splatsFd);
    tapeFd.begin();
    const predFdImg = tapeFd.splatRender(splatsFd, scene, W_FD, H_FD);
    const lossFd = tapeFd.mseLoss(predFdImg, targetFdImg);
    tapeFd.backward();
    const gradFdHost = tapeFd.gradOf(splatsFd).download();

    const activeCols = [0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14];
    const eps = 1e-3;
    let maxFdErr = 0;
    let maxGradMag = 0;
    let worstInfo = '';

    for (let s = 0; s < 2; s++) {
        for (const c of activeCols) {
            const idx = s * 16 + c;
            const orig = fdHost[idx];

            fdHost[idx] = orig + eps;
            splatsFd.upload(fdHost);
            tapeFd.begin();
            const lp = tapeFd.mseLoss(tapeFd.splatRender(splatsFd, scene, W_FD, H_FD), targetFdImg);

            fdHost[idx] = orig - eps;
            splatsFd.upload(fdHost);
            tapeFd.begin();
            const lm = tapeFd.mseLoss(tapeFd.splatRender(splatsFd, scene, W_FD, H_FD), targetFdImg);

            fdHost[idx] = orig;
            const numG = (lp - lm) / (2 * eps);
            const anaG = gradFdHost[idx];
            const err = Math.abs(numG - anaG);
            maxGradMag = Math.max(maxGradMag, Math.abs(anaG));
            if (err > maxFdErr) {
                maxFdErr = err;
                worstInfo = `splat=${s} col=${c} ana=${anaG.toFixed(6)} num=${numG.toFixed(6)}`;
            }
        }
    }
    console.log('Splat FD check:', JSON.stringify({
        lossFd: Number(lossFd.toFixed(6)),
        maxGradMag: Number(maxGradMag.toFixed(6)),
        maxFdErr: Number(maxFdErr.toFixed(6)),
        worstInfo,
    }));
    assert(maxGradMag > 1e-3, `expected non-trivial splat gradients, got maxGradMag=${maxGradMag}`);
    assert(maxFdErr < 1e-3, `splat VJP FD error too high: ${maxFdErr} (${worstInfo})`);

    // -------------------------------------------------------------------------
    // Check 2: 100% GPU-resident training on zero-copy shared VRAM
    // -------------------------------------------------------------------------
    const N_TRAIN = 8;
    const W = 64, H = 64;
    const gtHost = new Float32Array(N_TRAIN * 16);
    const gtSpecs = [
        [[-0.85,  0.55,  0.30], 0.85, [0.36, 0.24, 0.30], [ 0.15,  0.25, -0.10, 0.95], [0.95, 0.25, 0.20]],
        [[ 0.75,  0.60, -0.20], 0.82, [0.28, 0.40, 0.26], [-0.20,  0.15,  0.25, 0.93], [0.20, 0.85, 0.30]],
        [[-0.70, -0.55, -0.10], 0.78, [0.38, 0.30, 0.34], [ 0.10, -0.25,  0.20, 0.94], [0.22, 0.35, 0.92]],
        [[ 0.78, -0.50,  0.25], 0.88, [0.32, 0.34, 0.28], [-0.15, -0.20, -0.15, 0.95], [0.92, 0.78, 0.18]],
        [[ 0.00,  0.10,  0.45], 0.76, [0.42, 0.26, 0.32], [ 0.25,  0.10,  0.15, 0.95], [0.90, 0.30, 0.82]],
        [[-0.25,  0.75, -0.35], 0.74, [0.30, 0.34, 0.28], [-0.10,  0.30, -0.20, 0.93], [0.20, 0.82, 0.85]],
        [[ 0.25, -0.75, -0.30], 0.80, [0.36, 0.28, 0.30], [ 0.20, -0.15, -0.25, 0.93], [0.95, 0.55, 0.15]],
        [[ 0.10, -0.15, -0.45], 0.70, [0.44, 0.38, 0.34], [-0.25, -0.10,  0.20, 0.94], [0.65, 0.90, 0.30]],
    ];
    for (let i = 0; i < N_TRAIN; i++) {
        writeSplat(gtHost, i, gtSpecs[i][0], gtSpecs[i][1], gtSpecs[i][2], gtSpecs[i][3], gtSpecs[i][4]);
    }

    const gtTensor = bro.tensor.createTensor(N_TRAIN, 16);
    gtTensor.upload(gtHost);

    const shared = bro.tensor.createSharedBuffer(N_TRAIN, 16);
    assert(shared.zeroCopy === true, `expected shared.zeroCopy === true on ${bro.tensor.backend}`);

    // Perturb positions, opacities, scales, quaternions, and colors for initial state
    const initHost = new Float32Array(gtHost);
    for (let i = 0; i < N_TRAIN; i++) {
        const b = i * 16;
        const sgn = (i % 2 === 0) ? 1 : -1;
        initHost[b + 0] += sgn * 0.22;
        initHost[b + 1] -= sgn * 0.18;
        initHost[b + 2] += sgn * 0.12;
        initHost[b + 3] = Math.max(0.25, Math.min(0.95, initHost[b + 3] - 0.22));
        initHost[b + 4] *= 0.75;
        initHost[b + 5] *= 1.25;
        initHost[b + 6] *= 0.85;
        initHost[b + 8] += sgn * 0.15;
        initHost[b + 9] -= sgn * 0.12;
        initHost[b + 12] = Math.max(0.1, Math.min(0.95, initHost[b + 12] * 0.55 + 0.2));
        initHost[b + 13] = Math.max(0.1, Math.min(0.95, initHost[b + 13] * 0.55 + 0.2));
        initHost[b + 14] = Math.max(0.1, Math.min(0.95, initHost[b + 14] * 0.55 + 0.2));
    }
    shared.tensor.upload(initHost);

    const tapeTgt = bro.tensor.createTape();
    tapeTgt.begin();
    const targetImg = tapeTgt.splatRender(gtTensor, scene, W, H);

    const tape = bro.tensor.createTape();
    tape.param(shared.tensor);
    let initLoss = 0;
    let finalLoss = 0;
    const STEPS = 120;
    for (let step = 0; step < STEPS; step++) {
        tape.begin();
        const pred = tape.splatRender(shared.tensor, scene, W, H);
        const loss = tape.mseLoss(pred, targetImg);
        tape.backward();
        tape.adamStep({ lr: 0.04 });
        if (step === 0) initLoss = loss;
        finalLoss = loss;
    }
    const dropPct = (1.0 - finalLoss / initLoss) * 100.0;
    console.log('Splat GPU training:', JSON.stringify({
        initLoss: Number(initLoss.toFixed(6)),
        finalLoss: Number(finalLoss.toFixed(6)),
        dropPct: Number(dropPct.toFixed(2)),
    }));
    assert(initLoss > 1e-3, `expected non-trivial initial loss, got ${initLoss}`);
    assert(finalLoss < initLoss * 0.05, `expected >95% loss drop, got ${dropPct.toFixed(2)}%`);

    // -------------------------------------------------------------------------
    // Check 3: Zero-copy live hardware GaussianSplatNode parity
    // -------------------------------------------------------------------------
    tape.begin();
    const trainedImg = tape.splatRender(shared.tensor, scene, W, H);
    const diffHost = trainedImg.download();

    shared.syncToEngine();
    const splatNode = scene.createGaussianSplat({
        buffer: shared.buffer,
        count: N_TRAIN,
        bounds: { min: [-3, -3, -3], max: [3, 3, 3], maxSigma: 2.0 },
    });
    assert(splatNode.splatCount === N_TRAIN, `expected splatCount=${N_TRAIN}, got ${splatNode.splatCount}`);

    for (let i = 0; i < 2; i++) { advanceTime(16); flush(); }
    const hdrCap = scene.captureTensor({ dtype: 'f32', target: 'hdr' });
    assert(hdrCap && hdrCap.zeroCopy === true, 'expected zero-copy HDR capture');
    const hdrHost = hdrCap.tensor.download();

    let rgbSqErr = 0;
    let maxPixDiff = 0;
    let litDiffPx = 0;
    let litHdrPx = 0;
    for (let i = 0; i < W * H; i++) {
        const b = i * 4;
        const dr = diffHost[b + 0] - hdrHost[b + 0];
        const dg = diffHost[b + 1] - hdrHost[b + 1];
        const db = diffHost[b + 2] - hdrHost[b + 2];
        rgbSqErr += (dr * dr + dg * dg + db * db) / 3.0;
        maxPixDiff = Math.max(maxPixDiff, Math.abs(dr), Math.abs(dg), Math.abs(db));
        if (diffHost[b + 0] + diffHost[b + 1] + diffHost[b + 2] > 0.05) litDiffPx++;
        if (hdrHost[b + 0] + hdrHost[b + 1] + hdrHost[b + 2] > 0.05) litHdrPx++;
    }
    const hwParityMse = rgbSqErr / (W * H);
    console.log('Splat hardware parity:', JSON.stringify({
        hwParityMse: Number(hwParityMse.toFixed(6)),
        maxPixDiff: Number(maxPixDiff.toFixed(5)),
        litDiffPx,
        litHdrPx,
    }));
    assert(litDiffPx > 200 && litHdrPx > 200, `expected visible splats in both renderers (${litDiffPx}, ${litHdrPx})`);
    assert(hwParityMse < 5e-3, `hardware GaussianSplatNode diverged from tape.splatRender: MSE=${hwParityMse}`);

    // Verify passing GpuTensor directly to setSplatBuffer + clearSplatBuffer
    splatNode.setSplatBuffer(shared.tensor);
    assert(splatNode.splatCount === N_TRAIN, `setSplatBuffer(tensor) expected count=${N_TRAIN}, got ${splatNode.splatCount}`);
    advanceTime(16); flush();
    const hdrCap2 = scene.captureTensor({ dtype: 'f32', target: 'hdr' });
    const hdrHost2 = hdrCap2.tensor.download();
    let maxTensorBindDiff = 0;
    for (let i = 0; i < W * H * 4; i++) {
        maxTensorBindDiff = Math.max(maxTensorBindDiff, Math.abs(hdrHost[i] - hdrHost2[i]));
    }
    assert(maxTensorBindDiff < 1e-4, `setSplatBuffer(tensor) differed from createGaussianSplat({buffer}): ${maxTensorBindDiff}`);

    splatNode.clearSplatBuffer();
    assert(splatNode.splatCount === 0, `expected splatCount=0 after clearSplatBuffer, got ${splatNode.splatCount}`);

    console.log('PASS test_gpu_differentiable_gaussian_splats');
}
