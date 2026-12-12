// End-to-end Milestone 2 test:
//   1. `tape.perceptualLoss` central finite-difference parity (< 1e-3) for BOTH
//      `predImg` and tracked `targetImg` (Oklab DeltaE + 5x5 SSIM + 10-zone
//      exposure 1D EMD + multi-scale Oklab edge structure).
//   2. Closed-loop `tape.splatRender` + `tape.perceptualLoss` optimization on GPU,
//      verified directly via `bro.eye.compare(trainedTensor, targetTensor)` (> 85%
//      perceptual distance reduction).
//   3. `tape.modalSynth` + `tape.audioPerceptualLoss` central finite-difference
//      parity (< 1.5e-3) across all 4 modal parameters [freqHz, t60Sec, gain, phase].
//   4. Closed-loop GPU physical modal impact inversion from detuned frequencies,
//      decays, and gains, verified via `bro.ear.compare` (> 75% perceptual reduction).

bro.tensor.init();

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '32');
canvas.setAttribute('height', '32');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    // -------------------------------------------------------------------------
    // Check 1: Visual `tape.perceptualLoss` FD gradient parity (pred & target)
    // -------------------------------------------------------------------------
    const W_FD = 8, H_FD = 8, N_PIX = W_FD * H_FD;
    const pHost = new Float32Array(N_PIX * 4);
    const tHost = new Float32Array(N_PIX * 4);
    for (let y = 0; y < H_FD; y++) {
        for (let x = 0; x < W_FD; x++) {
            const i = (y * W_FD + x) * 4;
            const fx = x / (W_FD - 1), fy = y / (H_FD - 1);
            pHost[i + 0] = 0.15 + 0.55 * fx;
            pHost[i + 1] = 0.20 + 0.45 * fy;
            pHost[i + 2] = 0.25 + 0.35 * (1.0 - fx);
            pHost[i + 3] = 1.0;

            tHost[i + 0] = 0.25 + 0.45 * fy;
            tHost[i + 1] = 0.18 + 0.52 * (1.0 - fx);
            tHost[i + 2] = 0.22 + 0.40 * fx;
            tHost[i + 3] = 1.0;
        }
    }
    const pTen = bro.tensor.createTensor(N_PIX, 4);
    const tTen = bro.tensor.createTensor(N_PIX, 4);
    pTen.upload(pHost);
    tTen.upload(tHost);

    const tapeVisFd = bro.tensor.createTape();
    tapeVisFd.param(pTen);
    tapeVisFd.param(tTen);
    tapeVisFd.begin();
    const visLoss0 = tapeVisFd.perceptualLoss(pTen, tTen, { width: W_FD, height: H_FD });
    tapeVisFd.backward();
    const gPred = tapeVisFd.gradOf(pTen).download();
    const gTgt = tapeVisFd.gradOf(tTen).download();

    const epsVis = 1e-3;
    let maxVisFdErrP = 0, maxVisFdErrT = 0;
    const probeIdx = [0, 9, 27, 45];
    for (const pi of probeIdx) {
        for (let c = 0; c < 3; c++) {
            const idx = pi * 4 + c;
            // Pred FD
            const origP = pHost[idx];
            pHost[idx] = origP + epsVis; pTen.upload(pHost);
            tapeVisFd.begin();
            const lp = tapeVisFd.perceptualLoss(pTen, tTen, { width: W_FD, height: H_FD });
            pHost[idx] = origP - epsVis; pTen.upload(pHost);
            tapeVisFd.begin();
            const lm = tapeVisFd.perceptualLoss(pTen, tTen, { width: W_FD, height: H_FD });
            pHost[idx] = origP; pTen.upload(pHost);
            maxVisFdErrP = Math.max(maxVisFdErrP, Math.abs((lp - lm) / (2 * epsVis) - gPred[idx]));

            // Target FD (proves asymmetric VJP works on target too!)
            const origT = tHost[idx];
            tHost[idx] = origT + epsVis; tTen.upload(tHost);
            tapeVisFd.begin();
            const ltp = tapeVisFd.perceptualLoss(pTen, tTen, { width: W_FD, height: H_FD });
            tHost[idx] = origT - epsVis; tTen.upload(tHost);
            tapeVisFd.begin();
            const ltm = tapeVisFd.perceptualLoss(pTen, tTen, { width: W_FD, height: H_FD });
            tHost[idx] = origT; tTen.upload(tHost);
            maxVisFdErrT = Math.max(maxVisFdErrT, Math.abs((ltp - ltm) / (2 * epsVis) - gTgt[idx]));
        }
    }
    console.log('Visual perceptualLoss FD:', JSON.stringify({
        visLoss0: Number(visLoss0.toFixed(5)),
        maxVisFdErrP: Number(maxVisFdErrP.toFixed(6)),
        maxVisFdErrT: Number(maxVisFdErrT.toFixed(6)),
    }));
    assert(visLoss0 > 0.05, `expected non-trivial visual perceptual loss, got ${visLoss0}`);
    assert(maxVisFdErrP < 1e-3, `perceptualLoss pred FD error too high: ${maxVisFdErrP}`);
    assert(maxVisFdErrT < 1e-3, `perceptualLoss target FD error too high: ${maxVisFdErrT}`);

    // -------------------------------------------------------------------------
    // Check 2: Closed-loop `splatRender` + `perceptualLoss` + `bro.eye.compare`
    // -------------------------------------------------------------------------
    const cam = {
        position: [0, 0, 4.2],
        target: [0, 0, 0],
        up: [0, 1, 0],
        fov: 50,
        near: 0.1,
        far: 40,
    };
    const N_SP = 4;
    function writeSplat(arr, idx, c, op, sc, col) {
        const b = idx * 16;
        arr[b + 0] = c[0]; arr[b + 1] = c[1]; arr[b + 2] = c[2]; arr[b + 3] = op;
        arr[b + 4] = sc[0]; arr[b + 5] = sc[1]; arr[b + 6] = sc[2]; arr[b + 7] = 0;
        arr[b + 8] = 0; arr[b + 9] = 0; arr[b + 10] = 0; arr[b + 11] = 1;
        arr[b + 12] = col[0]; arr[b + 13] = col[1]; arr[b + 14] = col[2]; arr[b + 15] = 0;
    }
    const gtSp = new Float32Array(N_SP * 16);
    writeSplat(gtSp, 0, [-0.65,  0.45,  0.1], 0.90, [0.42, 0.34, 0.34], [0.92, 0.28, 0.18]);
    writeSplat(gtSp, 1, [ 0.65,  0.40, -0.1], 0.88, [0.36, 0.44, 0.34], [0.20, 0.85, 0.35]);
    writeSplat(gtSp, 2, [-0.55, -0.50,  0.0], 0.86, [0.40, 0.38, 0.34], [0.22, 0.38, 0.92]);
    writeSplat(gtSp, 3, [ 0.60, -0.45,  0.2], 0.90, [0.38, 0.38, 0.34], [0.92, 0.78, 0.20]);

    const initSp = new Float32Array(N_SP * 16);
    writeSplat(initSp, 0, [-0.40,  0.25,  0.1], 0.65, [0.30, 0.30, 0.30], [0.40, 0.35, 0.30]);
    writeSplat(initSp, 1, [ 0.42,  0.22, -0.1], 0.60, [0.30, 0.30, 0.30], [0.35, 0.40, 0.35]);
    writeSplat(initSp, 2, [-0.35, -0.28,  0.0], 0.62, [0.30, 0.30, 0.30], [0.30, 0.35, 0.42]);
    writeSplat(initSp, 3, [ 0.38, -0.25,  0.2], 0.60, [0.30, 0.30, 0.30], [0.42, 0.38, 0.30]);

    const gtSpT = bro.tensor.createTensor(N_SP, 16); gtSpT.upload(gtSp);
    const optSpT = bro.tensor.createTensor(N_SP, 16); optSpT.upload(initSp);

    const W_SP = 32, H_SP = 32;
    const tapeTgt = bro.tensor.createTape();
    tapeTgt.begin();
    const tgtImg = tapeTgt.splatRender(gtSpT, cam, W_SP, H_SP);

    const tapeOpt = bro.tensor.createTape();
    tapeOpt.param(optSpT);
    tapeOpt.begin();
    const initImg = tapeOpt.splatRender(optSpT, cam, W_SP, H_SP);
    const eyeBefore = bro.eye.compare(initImg, tgtImg);

    for (let step = 0; step < 90; step++) {
        tapeOpt.begin();
        const predImg = tapeOpt.splatRender(optSpT, cam, W_SP, H_SP);
        tapeOpt.perceptualLoss(predImg, tgtImg, { width: W_SP, height: H_SP });
        tapeOpt.backward();
        tapeOpt.adamStep({ lr: 0.035 });
    }
    tapeOpt.begin();
    const finalImg = tapeOpt.splatRender(optSpT, cam, W_SP, H_SP);
    const eyeAfter = bro.eye.compare(finalImg, tgtImg);
    const eyeDropPct = (1.0 - eyeAfter.score / eyeBefore.score) * 100.0;
    console.log('bro.eye.compare closed-loop:', JSON.stringify({
        before: Number(eyeBefore.score.toFixed(4)),
        after: Number(eyeAfter.score.toFixed(4)),
        dropPct: Number(eyeDropPct.toFixed(2)),
    }));
    assert(eyeBefore.score > 0.1, `expected noticeable initial eye diff, got ${eyeBefore.score}`);
    assert(eyeAfter.score < eyeBefore.score * 0.15, `expected >85% eye.compare score drop, got ${eyeDropPct.toFixed(2)}%`);

    // -------------------------------------------------------------------------
    // Check 3: Audio `modalSynth` + `audioPerceptualLoss` FD gradient parity
    // -------------------------------------------------------------------------
    const SR = 48000;
    const N_AUD_FD = 1024;
    const mFdHost = new Float32Array([
        440.0, 0.18, 0.45, 0.10,
        920.0, 0.11, 0.30, 0.40,
    ]);
    const mTgtFdHost = new Float32Array([
        520.0, 0.25, 0.55, 0.25,
        1080.0, 0.15, 0.25, 0.10,
    ]);
    const mFdT = bro.tensor.createTensor(2, 4); mFdT.upload(mFdHost);
    const mTgtFdT = bro.tensor.createTensor(2, 4); mTgtFdT.upload(mTgtFdHost);

    const tapeAudTgt = bro.tensor.createTape();
    tapeAudTgt.begin();
    const tgtWaveFd = tapeAudTgt.modalSynth(mTgtFdT, N_AUD_FD, { sampleRate: SR });

    const tapeAudFd = bro.tensor.createTape();
    tapeAudFd.param(mFdT);
    tapeAudFd.begin();
    const predWaveFd = tapeAudFd.modalSynth(mFdT, N_AUD_FD, { sampleRate: SR });
    const audLoss0 = tapeAudFd.audioPerceptualLoss(predWaveFd, tgtWaveFd, { sampleRate: SR });
    tapeAudFd.backward();
    const gModes = tapeAudFd.gradOf(mFdT).download();

    const colEps = [0.25, 1e-3, 1e-3, 1e-3];
    let maxAudFdErr = 0;
    let worstAud = '';
    for (let m = 0; m < 2; m++) {
        for (let c = 0; c < 4; c++) {
            const idx = m * 4 + c;
            const orig = mFdHost[idx];
            const e = colEps[c];
            mFdHost[idx] = orig + e; mFdT.upload(mFdHost);
            tapeAudFd.begin();
            const lp = tapeAudFd.audioPerceptualLoss(tapeAudFd.modalSynth(mFdT, N_AUD_FD, { sampleRate: SR }), tgtWaveFd, { sampleRate: SR });
            mFdHost[idx] = orig - e; mFdT.upload(mFdHost);
            tapeAudFd.begin();
            const lm = tapeAudFd.audioPerceptualLoss(tapeAudFd.modalSynth(mFdT, N_AUD_FD, { sampleRate: SR }), tgtWaveFd, { sampleRate: SR });
            mFdHost[idx] = orig; mFdT.upload(mFdHost);
            const numG = (lp - lm) / (2 * e);
            const anaG = gModes[idx];
            const err = Math.abs(numG - anaG);
            if (err > maxAudFdErr) {
                maxAudFdErr = err;
                worstAud = `mode=${m} col=${c} ana=${anaG.toFixed(6)} num=${numG.toFixed(6)}`;
            }
        }
    }
    console.log('Audio modal+perceptual FD:', JSON.stringify({
        audLoss0: Number(audLoss0.toFixed(5)),
        maxAudFdErr: Number(maxAudFdErr.toFixed(6)),
        worstAud,
    }));
    assert(maxAudFdErr < 1.5e-3, `audio modalSynth+perceptualLoss FD error too high: ${maxAudFdErr} (${worstAud})`);

    // -------------------------------------------------------------------------
    // Check 4: Closed-loop GPU physical modal impact inversion verified by bro.ear.compare
    // -------------------------------------------------------------------------
    const N_AUD = 4096; // ~85 ms strike transient + modal ring
    const gtModesHost = new Float32Array([
        340.0, 0.24, 0.42, 0.0,
        790.0, 0.16, 0.30, 0.0,
        1420.0, 0.11, 0.22, 0.0,
        2450.0, 0.07, 0.15, 0.0,
    ]);
    // Start noticeably detuned in frequency, decay, and amplitude
    const initModesHost = new Float32Array([
        310.0, 0.12, 0.22, 0.0,
        740.0, 0.08, 0.15, 0.0,
        1360.0, 0.06, 0.12, 0.0,
        2380.0, 0.04, 0.08, 0.0,
    ]);
    const gtModesT = bro.tensor.createTensor(4, 4); gtModesT.upload(gtModesHost);
    const optModesT = bro.tensor.createTensor(4, 4); optModesT.upload(initModesHost);

    const tapeEarTgt = bro.tensor.createTape();
    tapeEarTgt.begin();
    const tgtWave = tapeEarTgt.modalSynth(gtModesT, N_AUD, { sampleRate: SR });
    const tgtSamples = tgtWave.download();

    const tapeEar = bro.tensor.createTape();
    tapeEar.param(optModesT);
    tapeEar.begin();
    const initSamples = tapeEar.modalSynth(optModesT, N_AUD, { sampleRate: SR }).download();
    const earBefore = bro.ear.compare(
        { samples: initSamples, sampleRate: SR },
        { samples: tgtSamples, sampleRate: SR }
    );

    // Normalized parameter space: u in ~O(1) -> modes = u * [200, 0.1, 0.2, 0.1] via DiffTape.mul!
    const scaleHost = new Float32Array([
        200.0, 0.10, 0.20, 0.10,
        200.0, 0.10, 0.20, 0.10,
        200.0, 0.10, 0.20, 0.10,
        200.0, 0.10, 0.20, 0.10,
    ]);
    const uInit = new Float32Array(16);
    for (let i = 0; i < 16; i++) uInit[i] = initModesHost[i] / scaleHost[i];
    const scaleT = bro.tensor.createTensor(4, 4); scaleT.upload(scaleHost);
    const uParam = bro.tensor.createTensor(4, 4); uParam.upload(uInit);

    const tapeEarOpt = bro.tensor.createTape();
    tapeEarOpt.param(uParam);
    let earLossInit = 0, earLossFinal = 0;
    for (let step = 0; step < 140; step++) {
        tapeEarOpt.begin();
        const modesScaled = tapeEarOpt.mul(uParam, scaleT);
        const wPred = tapeEarOpt.modalSynth(modesScaled, N_AUD, { sampleRate: SR });
        const loss = tapeEarOpt.audioPerceptualLoss(wPred, tgtWave, { sampleRate: SR });
        tapeEarOpt.backward();
        tapeEarOpt.adamStep({ lr: 0.04 });
        if (step === 0) earLossInit = loss;
        earLossFinal = loss;
    }
    tapeEarOpt.begin();
    const finalSamples = tapeEarOpt.modalSynth(tapeEarOpt.mul(uParam, scaleT), N_AUD, { sampleRate: SR }).download();
    const earAfter = bro.ear.compare(
        { samples: finalSamples, sampleRate: SR },
        { samples: tgtSamples, sampleRate: SR }
    );
    const earDropPct = (1.0 - earAfter.score / earBefore.score) * 100.0;
    console.log('bro.ear.compare closed-loop:', JSON.stringify({
        earLossInit: Number(earLossInit.toFixed(5)),
        earLossFinal: Number(earLossFinal.toFixed(5)),
        before: Number(earBefore.score.toFixed(4)),
        after: Number(earAfter.score.toFixed(4)),
        dropPct: Number(earDropPct.toFixed(2)),
    }));
    assert(earBefore.score > 0.05, `expected noticeable initial ear diff, got ${earBefore.score}`);
    assert(earAfter.score < earBefore.score * 0.25, `expected >75% ear.compare score drop, got ${earDropPct.toFixed(2)}%`);

    console.log('PASS test_differentiable_eye_and_ear_critics');
}
