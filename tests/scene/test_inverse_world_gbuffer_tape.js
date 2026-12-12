// End-to-end Milestone 3 test:
//   1. Live GPU G-buffer unpack pass (`scene.captureGBufferTensors`) + GPU f32 HDR `scene.captureTensor({ dtype: 'f32', target: 'hdr' })`
//   2. Zero-copy shared VRAM (`zeroCopy === true`) feeding `bro.tensor.createTape()` directly
//   3. Multi-component `vec3<f32>` runtime `@knob`s (`SUN_DIR`, `SUN_RAD`, `AMBIENT_RAD`) + neural residual MLP
//   4. `tape.maskedMseLoss(..., gbuf.position, { maskChannel: 3 })` + `tape.charbonnierLoss`
//   5. Finite-difference vs analytical VJP gradient parity (< 1.5e-3) + 80 joint Adam steps (> 98% loss reduction)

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
    // Build a clean 64x64 lit scene with sky visible at top of frame, matte ground, colored box & sphere.
    scene.setToneMap('linear', 1.0);
    scene.setAmbient(0.18, 0.20, 0.24);
    const sun = scene.createLight({ kind: 'directional', direction: [-0.4, -0.8, -0.4], color: '#fff4e0', intensity: 2.5 });
    sun.name = 'Sun';

    const ground = scene.createMesh({ mesh: Mesh.box(10, 0.2, 10), color: '#6b8e5a', roughness: 0.85, metallic: 0.0 });
    ground.name = 'Ground';
    ground.position = [0, -0.2, 0];

    const sphere = scene.createMesh({ mesh: Mesh.sphere(0.9, 24, 16), color: '#d85c4a', roughness: 0.45, metallic: 0.1 });
    sphere.name = 'HeroSphere';
    sphere.position = [-1.1, 0.9, 0.0];

    const box = scene.createMesh({ mesh: Mesh.box(0.8, 0.8, 0.8), color: '#4c84c8', roughness: 0.65, metallic: 0.25 });
    box.name = 'HeroBox';
    box.position = [1.2, 0.8, -0.3];

    scene.setCamera({
        fov: 50, near: 0.1, far: 60,
        position: [0, 2.2, 5.2],
        target: [0, 1.3, 0],
        up: [0, 1, 0],
    });
    for (let i = 0; i < 3; i++) { advanceTime(16); flush(); }

    // 1. Capture live G-buffer tensors in one GPU compute dispatch + verify GPU HDR captureTensor
    const gbuf = scene.captureGBufferTensors();
    const hdrCap = scene.captureTensor({ dtype: 'f32', target: 'hdr' });

    const N = gbuf.width * gbuf.height;
    assert(gbuf.width === 64 && gbuf.height === 64, `expected 64x64 gbuffer, got ${gbuf.width}x${gbuf.height}`);
    assert(gbuf.zeroCopy === true, `expected gbuf.zeroCopy === true on ${bro.tensor.backend}`);
    assert(hdrCap && hdrCap.zeroCopy === true && hdrCap.target === 'hdr' && hdrCap.dtype === 'f32',
        `expected zero-copy f32 HDR captureTensor, got ${JSON.stringify({ zc: hdrCap?.zeroCopy, t: hdrCap?.target, dt: hdrCap?.dtype })}`);

    for (const k of ['hdr', 'ldr', 'position', 'normal', 'albedo', 'material']) {
        assert(gbuf[k].rows === N && gbuf[k].cols === 4, `gbuf.${k} expected (${N}, 4), got (${gbuf[k].rows}, ${gbuf[k].cols})`);
    }

    const posHost = gbuf.position.download();
    const nrmHost = gbuf.normal.download();
    const albHost = gbuf.albedo.download();
    const matHost = gbuf.material.download();
    const hdrHost = gbuf.hdr.download();
    const hdrCapHost = hdrCap.tensor.download();

    let validPx = 0, skyPx = 0, maxHdrDiff = 0, maxNrmErr = 0, litPx = 0;
    for (let i = 0; i < N; i++) {
        const b = i * 4;
        for (let c = 0; c < 3; c++) {
            maxHdrDiff = Math.max(maxHdrDiff, Math.abs(hdrHost[b + c] - hdrCapHost[b + c]));
        }
        if (posHost[b + 3] > 0.5) {
            validPx++;
            const nx = nrmHost[b + 0], ny = nrmHost[b + 1], nz = nrmHost[b + 2];
            const nlen = Math.sqrt(nx * nx + ny * ny + nz * nz);
            maxNrmErr = Math.max(maxNrmErr, Math.abs(nlen - 1.0));
            if (hdrHost[b + 0] + hdrHost[b + 1] + hdrHost[b + 2] > 0.05) litPx++;
        } else {
            skyPx++;
            assert(posHost[b + 3] === 0.0, 'sky pixel position.w must be 0');
            assert(matHost[b + 3] === 0.0, 'sky pixel depth must be 0');
        }
    }
    console.log('G-buffer stats:', JSON.stringify({
        validPx, skyPx, litPx,
        maxHdrDiff: Number(maxHdrDiff.toFixed(6)),
        maxNrmErr: Number(maxNrmErr.toFixed(5)),
    }));
    assert(validPx > 800 && skyPx > 200, `expected both geometry and sky pixels, got valid=${validPx} sky=${skyPx}`);
    assert(litPx > 500, `expected lit HDR geometry pixels, got ${litPx}`);
    assert(maxHdrDiff < 0.05, `captureTensor(hdr) diverged from captureGBufferTensors().hdr by ${maxHdrDiff}`);
    assert(maxNrmErr < 0.02, `octahedral decoded normals not unit length: maxErr=${maxNrmErr}`);

    // 2. Differentiable physical shading kernel with vec3<f32> @knobs + bro.tensor residual MLP on DiffTape
    const shadeSrc = `
        @knob const SUN_DIR: vec3<f32> = vec3<f32>(0.25, 0.70, 0.65);
        @knob const SUN_RAD: vec3<f32> = vec3<f32>(0.60, 0.55, 0.50);
        @knob const AMBIENT_RAD: vec3<f32> = vec3<f32>(0.35, 0.35, 0.35);

        @kernel @grid(1)
        pub fn shade_gbuf(
            g: grid<1>,
            pos: read_store<f32, 1>,
            nrm: read_store<f32, 1>,
            alb: read_store<f32, 1>,
            resid: read_store<f32, 1>,
            out_hdr: write_store<f32, 1>
        ) {
            let i: i32 = g.x();
            let b: i32 = i * 4;
            let valid: f32 = pos[b + 3];
            let l_len: f32 = sqrt(SUN_DIR.x * SUN_DIR.x + SUN_DIR.y * SUN_DIR.y + SUN_DIR.z * SUN_DIR.z + 1.0e-6);
            let lx: f32 = SUN_DIR.x / l_len;
            let ly: f32 = SUN_DIR.y / l_len;
            let lz: f32 = SUN_DIR.z / l_len;

            let ndl_raw: f32 = nrm[b + 0] * lx + nrm[b + 1] * ly + nrm[b + 2] * lz;
            // Smooth positive ramp for well-conditioned gradients near terminator
            let ndl: f32 = 0.5 * (ndl_raw + sqrt(ndl_raw * ndl_raw + 0.0025));

            let ar: f32 = alb[b + 0];
            let ag: f32 = alb[b + 1];
            let ab: f32 = alb[b + 2];

            let rr: f32 = (ar * (SUN_RAD.x * ndl + AMBIENT_RAD.x) + resid[b + 0]) * valid;
            let rg: f32 = (ag * (SUN_RAD.y * ndl + AMBIENT_RAD.y) + resid[b + 1]) * valid;
            let rb: f32 = (ab * (SUN_RAD.z * ndl + AMBIENT_RAD.z) + resid[b + 2]) * valid;

            out_hdr[b + 0] = rr;
            out_hdr[b + 1] = rg;
            out_hdr[b + 2] = rb;
            out_hdr[b + 3] = valid;
        }
    `;

    const mod = bro.kernel.compile(shadeSrc, { runtimeKnobs: true });

    // Generate clean target radiance from true lighting + spatially varying bounce residual
    const TRUE_SUN_DIR = [-0.45, 0.78, 0.43];
    const TRUE_SUN_RAD = [1.85, 1.55, 1.15];
    const TRUE_AMB_RAD = [0.22, 0.28, 0.40];
    const targetData = new Float32Array(N * 4);
    const lNorm = Math.hypot(TRUE_SUN_DIR[0], TRUE_SUN_DIR[1], TRUE_SUN_DIR[2]);
    const tl = TRUE_SUN_DIR.map(v => v / lNorm);
    for (let i = 0; i < N; i++) {
        const b = i * 4;
        const valid = posHost[b + 3];
        if (valid > 0.5) {
            const ndlRaw = nrmHost[b] * tl[0] + nrmHost[b + 1] * tl[1] + nrmHost[b + 2] * tl[2];
            const ndl = 0.5 * (ndlRaw + Math.sqrt(ndlRaw * ndlRaw + 0.0025));
            const bounceR = 0.06 * Math.max(0, Math.min(1, 0.5 + 0.2 * posHost[b + 1]));
            const bounceG = 0.04 * Math.max(0, Math.min(1, 0.5 - 0.1 * posHost[b + 0]));
            const bounceB = 0.05 * Math.max(0, Math.min(1, 0.5 + 0.1 * posHost[b + 2]));
            targetData[b + 0] = albHost[b + 0] * (TRUE_SUN_RAD[0] * ndl + TRUE_AMB_RAD[0]) + bounceR;
            targetData[b + 1] = albHost[b + 1] * (TRUE_SUN_RAD[1] * ndl + TRUE_AMB_RAD[1]) + bounceG;
            targetData[b + 2] = albHost[b + 2] * (TRUE_SUN_RAD[2] * ndl + TRUE_AMB_RAD[2]) + bounceB;
            targetData[b + 3] = 1.0;
        }
    }
    const targetHdr = bro.tensor.createTensor(N, 4);
    targetHdr.upload(targetData);

    // Compact 2-layer neural residual MLP: (N, 4) gbuf.position -> (N, 8) tanh -> (N, 4)
    const W1 = bro.tensor.createTensor(8, 4);
    const b1 = bro.tensor.createTensor(8, 1);
    const W2 = bro.tensor.createTensor(4, 8);
    const b2 = bro.tensor.createTensor(4, 1);
    const w1Init = new Float32Array(32);
    const w2Init = new Float32Array(32);
    for (let i = 0; i < 32; i++) {
        w1Init[i] = 0.08 * Math.sin(i * 1.7 + 0.5);
        w2Init[i] = 0.05 * Math.cos(i * 1.3 + 0.2);
    }
    W1.upload(w1Init);
    b1.upload(new Float32Array(8));
    W2.upload(w2Init);
    b2.upload(new Float32Array(4));

    const tape = bro.tensor.createTape();
    tape.param(W1);
    tape.param(b1);
    tape.param(W2);
    tape.param(b2);
    tape.knobs(mod, ['SUN_DIR', 'SUN_RAD', 'AMBIENT_RAD']);

    function forwardPass(useCharbonnier) {
        tape.begin();
        const h1 = tape.tanh(tape.linear(W1, b1, gbuf.position));
        const resid = tape.linear(W2, b2, h1);
        const pred = tape.kernel(mod, 'shade_gbuf', N, [gbuf.position, gbuf.normal, gbuf.albedo, resid], {
            outShape: [N, 4],
        });
        if (useCharbonnier) {
            return tape.charbonnierLoss(pred, targetHdr, 1e-2);
        }
        return tape.maskedMseLoss(pred, targetHdr, gbuf.position, { maskChannel: 3 });
    }

    // 3. Finite-difference gradient parity check on vec3 @knobs & W1[0] (maskedMseLoss AND charbonnierLoss)
    const baseLoss = forwardPass(false);
    tape.backward();
    const gSunDir = tape.knobGrad(mod, 'SUN_DIR');
    const gSunRad = tape.knobGrad(mod, 'SUN_RAD');
    const gAmbRad = tape.knobGrad(mod, 'AMBIENT_RAD');
    assert(Array.isArray(gSunDir) && gSunDir.length === 3, 'vec3 @knob knobGrad must return length-3 array');
    assert(Array.isArray(tape.knobValue(mod, 'SUN_DIR')) && tape.knobValue(mod, 'SUN_DIR').length === 3,
        'vec3 @knob knobValue must return length-3 array');

    const eps = 2e-3;
    let maxKnobFdErr = 0;
    for (const [kName, anaArr] of [['SUN_DIR', gSunDir], ['SUN_RAD', gSunRad], ['AMBIENT_RAD', gAmbRad]]) {
        const cur = tape.knobValue(mod, kName).slice();
        for (let c = 0; c < 3; c++) {
            const plus = cur.slice(); plus[c] += eps;
            mod.setKnobs({ [kName]: plus });
            const lp = forwardPass(false);
            const minus = cur.slice(); minus[c] -= eps;
            mod.setKnobs({ [kName]: minus });
            const lm = forwardPass(false);
            mod.setKnobs({ [kName]: cur });
            const fd = (lp - lm) / (2 * eps);
            maxKnobFdErr = Math.max(maxKnobFdErr, Math.abs(fd - anaArr[c]));
        }
    }

    // Check W1[0] gradient parity through the `.bk` VJP into the neural MLP!
    const anaW1 = tape.gradOf(W1).download()[0];
    const w1Plus = w1Init.slice(); w1Plus[0] += eps; W1.upload(w1Plus);
    const lpW1 = forwardPass(false);
    const w1Minus = w1Init.slice(); w1Minus[0] -= eps; W1.upload(w1Minus);
    const lmW1 = forwardPass(false);
    W1.upload(w1Init);
    const fdW1Err = Math.abs((lpW1 - lmW1) / (2 * eps) - anaW1);

    // Quick FD parity check on charbonnierLoss too
    forwardPass(true);
    tape.backward();
    const anaCharb = tape.knobGrad(mod, 'SUN_RAD')[0];
    const srCur = tape.knobValue(mod, 'SUN_RAD').slice();
    const srP = srCur.slice(); srP[0] += eps; mod.setKnobs({ SUN_RAD: srP });
    const cp = forwardPass(true);
    const srM = srCur.slice(); srM[0] -= eps; mod.setKnobs({ SUN_RAD: srM });
    const cm = forwardPass(true);
    mod.setKnobs({ SUN_RAD: srCur });
    const charbFdErr = Math.abs((cp - cm) / (2 * eps) - anaCharb);

    console.log('FD gradient parity:', JSON.stringify({
        maxKnobFdErr: Number(maxKnobFdErr.toFixed(6)),
        fdW1Err: Number(fdW1Err.toFixed(6)),
        charbFdErr: Number(charbFdErr.toFixed(6)),
    }));
    assert(maxKnobFdErr < 1.5e-3, `vec3 @knob FD gradient error too large: ${maxKnobFdErr}`);
    assert(fdW1Err < 1.5e-3, `MLP W1 FD gradient error too large: ${fdW1Err}`);
    assert(charbFdErr < 1.5e-3, `charbonnierLoss FD gradient error too large: ${charbFdErr}`);

    // 4. Joint inverse-world optimization: 80 Adam steps updating vec3 @knobs + neural residual MLP simultaneously
    let initLoss = 0;
    let finalLoss = 0;
    for (let step = 0; step < 80; step++) {
        const loss = forwardPass(false);
        if (step === 0) initLoss = loss;
        finalLoss = loss;
        tape.backward();
        tape.adamStep({ lr: 0.05 });
    }
    const fitSunDir = tape.knobValue(mod, 'SUN_DIR');
    const fitSunRad = tape.knobValue(mod, 'SUN_RAD');
    const fitAmbRad = tape.knobValue(mod, 'AMBIENT_RAD');
    const dropPct = (1.0 - finalLoss / initLoss) * 100.0;
    console.log('Inverse-world fit:', JSON.stringify({
        initLoss: Number(initLoss.toFixed(6)),
        finalLoss: Number(finalLoss.toFixed(6)),
        dropPct: Number(dropPct.toFixed(2)),
        fitSunDir: fitSunDir.map(v => Number(v.toFixed(3))),
        fitSunRad: fitSunRad.map(v => Number(v.toFixed(3))),
        fitAmbRad: fitAmbRad.map(v => Number(v.toFixed(3))),
    }));
    assert(finalLoss < initLoss * 0.02, `expected >98% loss reduction, got ${dropPct.toFixed(2)}% (${initLoss} -> ${finalLoss})`);
    const fLen = Math.hypot(fitSunDir[0], fitSunDir[1], fitSunDir[2]);
    const cosSun = (fitSunDir[0] * tl[0] + fitSunDir[1] * tl[1] + fitSunDir[2] * tl[2]) / Math.max(fLen, 1e-6);
    assert(cosSun > 0.99, `expected recovered SUN_DIR cosine similarity > 0.99, got ${cosSun.toFixed(4)}`);

    console.log('PASS: test_inverse_world_gbuffer_tape');
}
