// Comprehensive end-to-end differentiable compute verification suite:
//   1. Neural, vision, spatial, sequence, and spectral DiffTape op grad checks (CPU & GPU)
//   2. Gradient checkpointing (`tape.checkpoint`) exact equivalence
//   3. Custom VJP (`tape.customVjp`) composition
//   4. Implicit differentiation (`tape.fixedPoint` via Implicit Function Theorem)
//   5. Formally verified fused `TraceDAG` (`tape.trace` + `lastTraceVerification`)
//   6. 2nd-order Hessian-vector products (`tape.hvp`)
//   7. Auto-batched `tape.vmap`, AMP loss scaling, global `clipGradNorm`, `captureStep`
//   8. End-to-end neural + dynamic-loop (100 iters) `.bk` physics + subgroup `@knob` training

const T = bro.tensor;
const K = bro.kernel;
T.init();

function makeT(arr, rows, cols, dev) {
    T.setDefaultDevice(dev);
    const t = T.createTensor(rows, cols);
    t.upload(new Float32Array(arr));
    return t;
}

function approx(a, b, tol = 2e-2) {
    return Number.isFinite(a) && Number.isFinite(b) &&
           Math.abs(a - b) <= tol * (1 + Math.max(Math.abs(a), Math.abs(b)));
}

function checkGradVsFd(name, dev, paramArr, rows, cols, buildLoss, tol = 3e-2, eps = 1e-3) {
    const tape = T.createTape();
    const p = tape.param(makeT(paramArr, rows, cols, dev));
    tape.begin();
    buildLoss(tape, p);
    tape.backward();
    const g = Array.from(tape.gradOf(p).download());

    const fd = [];
    for (let i = 0; i < paramArr.length; ++i) {
        const up = paramArr.slice(); up[i] += eps;
        const um = paramArr.slice(); um[i] -= eps;
        const tp = T.createTape();
        const pp = makeT(up, rows, cols, dev);
        tp.begin();
        const lp = buildLoss(tp, pp);
        const tm = T.createTape();
        const pm = makeT(um, rows, cols, dev);
        tm.begin();
        const lm = buildLoss(tm, pm);
        fd.push((lp - lm) / (2 * eps));
    }
    // Error relative to the gradient's largest entry.
    const scale = Math.max(1e-6, ...fd.map(Math.abs), ...g.map(Math.abs));
    let maxErr = 0;
    for (let i = 0; i < paramArr.length; ++i) {
        const rel = Math.abs(g[i] - fd[i]) / scale;
        if (rel > maxErr) maxErr = rel;
        assert(Number.isFinite(g[i]) && rel <= tol,
               `${name}[${dev}] idx=${i}: grad=${g[i]} fd=${fd[i]} rel=${rel.toFixed(4)} (scale ${scale.toExponential(2)})`);
    }
    console.log(`  [PASS] ${name} (${dev}): maxRelErr=${maxErr.toExponential(2)}`);
}

// CPU always, and the default backend when it is a GPU (Metal, Vulkan, CUDA).
const devices = ['cpu'];
const initDev = String(T.defaultDevice()).toLowerCase();
if (initDev !== 'cpu') devices.push(initDev);

for (const dev of devices) {
    console.log(`=== DiffTape grad checks on ${dev} ===`);

    // 1. matmul
    const B = makeT([0.4, -0.3, 0.2, 0.7, -0.5, 0.6], 3, 2, dev);
    const W2 = makeT([0.5, -0.2, 0.8, 0.3], 2, 2, dev);
    checkGradVsFd('matmul', dev, [0.5, -0.2, 0.9, -0.4, 0.3, 0.6], 2, 3, (t, A) => {
        const C = t.matmul(A, B);
        return t.mseLoss(C, W2);
    });

    // 2. layernorm + rmsnorm + softmax + swiglu + geglu
    const gamma = makeT([1.1, 0.9, 1.2, 0.8], 4, 1, dev);
    const beta = makeT([0.1, -0.1, 0.2, 0.0], 4, 1, dev);
    const tgt24 = makeT([0.2, -0.3, 0.5, -0.1, -0.4, 0.6, 0.1, 0.3], 2, 4, dev);
    checkGradVsFd('layernorm', dev, [0.3, -0.5, 1.1, 0.2, -0.8, 0.4, 0.7, -0.2], 2, 4, (t, X) => {
        return t.mseLoss(t.layernorm(X, gamma, beta), tgt24);
    });
    checkGradVsFd('rmsnorm', dev, [0.3, -0.5, 1.1, 0.2, -0.8, 0.4, 0.7, -0.2], 2, 4, (t, X) => {
        return t.mseLoss(t.rmsnorm(X, gamma), tgt24);
    });
    checkGradVsFd('softmax', dev, [0.3, -0.5, 1.1, 0.2], 1, 4, (t, X) => {
        const y = t.softmax(X);
        return t.mseLoss(y, makeT([0.1, 0.2, 0.5, 0.2], 1, 4, dev));
    });
    checkGradVsFd('swiglu+geglu', dev, [0.3, -0.5, 0.8, 0.4, -0.2, 0.6, -0.7, 0.5], 2, 4, (t, X) => {
        const s = t.swiglu(X);
        const g = t.geglu(X);
        return t.sumLoss(t.add(s, g));
    });

    // 3. conv2d + groupNorm + interp2d + maxPool2d + pad2d + slice2d
    const convW = makeT([0.2, -0.1, 0.3, 0.4, -0.2, 0.1, 0.5, -0.3, 0.2], 1, 9, dev);
    checkGradVsFd('conv2d+pad2d+interp2d', dev,
        [0.1, 0.4, -0.2, 0.5, 0.3, -0.6, 0.7, 0.2, -0.1, 0.8, 0.4, -0.3, 0.2, 0.1, -0.5, 0.6], 1, 16,
        (t, X) => {
            const p = t.pad2d(X, { N: 1, C: 1, H: 4, W: 4, padTop: 1, padBottom: 1, padLeft: 1, padRight: 1 });
            const c = t.conv2d(p, convW, null, { N: 1, C_in: 1, H: 6, W: 6, C_out: 1, kH: 3, kW: 3 });
            const u = t.interp2d(c, { N: 1, C: 1, H_in: 4, W_in: 4, H_out: 2, W_out: 2, mode: 1 });
            return t.meanLoss(t.mul(u, u));
        });

    // 4. flashAttention + rope
    const Kmat = makeT([0.2, -0.3, 0.4, 0.1, -0.5, 0.6, 0.2, -0.1], 2, 4, dev);
    const Vmat = makeT([0.5, 0.1, -0.2, 0.3, 0.4, -0.6, 0.7, 0.2], 2, 4, dev);
    checkGradVsFd('flashAttention+rope', dev, [0.3, -0.2, 0.5, 0.1, -0.4, 0.6, -0.1, 0.2], 2, 4, (t, Q) => {
        const Qr = t.rope(Q, { headDim: 4, numHeads: 1 });
        const O = t.flashAttention(Qr, Kmat, Vmat, { numHeads: 1, causal: false });
        return t.sumLoss(t.mul(O, O));
    });

    // 5. Elementwise math: exp, log, sin, cos, sqrt, div, pow, leakyRelu, elu
    checkGradVsFd('elem_math', dev, [0.6, 1.2, 0.8, 1.5], 2, 2, (t, X) => {
        const a = t.add(t.exp(t.sin(X)), t.log(t.add(X, makeT([1, 1, 1, 1], 2, 2, dev))));
        const c = t.div(t.sqrt(X), t.add(t.cos(X), makeT([2, 2, 2, 2], 2, 2, dev)));
        const d = t.pow(t.leakyRelu(t.elu(X, 0.5), 0.1), 2.0);
        return t.sumLoss(t.add(t.add(a, c), d));
    });

    // 6. Spectral rfft + complexAbs
    checkGradVsFd('rfft+complexAbs', dev, [0.2, -0.5, 0.8, 0.3, -0.1, 0.6, -0.4, 0.7], 1, 8, (t, X) => {
        const spec = t.rfft(X);
        const mag = t.complexAbs(spec);
        return t.sumLoss(t.mul(mag, mag));
    });

    // 7. Gradient checkpointing (`tape.checkpoint`) exact gradient equivalence
    {
        const w1Init = [0.3, -0.2, 0.5, 0.1, -0.4, 0.6, 0.2, -0.3, 0.4, 0.2, -0.5, 0.3, 0.1, -0.2, 0.6, 0.4];
        const xInit = [0.4, -0.3, 0.7, 0.2, -0.5, 0.8, 0.1, -0.2];
        const tgt = makeT([0.5, -0.1, 0.2, 0.4, -0.3, 0.6, 0.1, -0.4], 2, 4, dev);

        // Reference (uncheckpointed)
        const tRef = T.createTape();
        const Wref = tRef.param(makeT(w1Init, 4, 4, dev));
        const Xref = tRef.param(makeT(xInit, 2, 4, dev));
        tRef.begin();
        let h = Xref;
        for (let k = 0; k < 4; ++k) h = tRef.silu(tRef.linear(Wref, null, h));
        const lRef = tRef.mseLoss(h, tgt);
        tRef.backward();
        const gWref = Array.from(tRef.gradOf(Wref).download());
        const gXref = Array.from(tRef.gradOf(Xref).download());

        // Checkpointed
        const tCk = T.createTape();
        const Wck = tCk.param(makeT(w1Init, 4, 4, dev));
        const Xck = tCk.param(makeT(xInit, 2, 4, dev));
        tCk.begin();
        const hCk = tCk.checkpoint([Xck], (inp) => {
            let z = inp;
            for (let k = 0; k < 4; ++k) z = tCk.silu(tCk.linear(Wck, null, z));
            return z;
        });
        const lCk = tCk.mseLoss(hCk, tgt);
        tCk.backward();
        const gWck = Array.from(tCk.gradOf(Wck).download());
        const gXck = Array.from(tCk.gradOf(Xck).download());

        assert(approx(lRef, lCk, 1e-5), `checkpoint loss mismatch: ${lRef} vs ${lCk}`);
        for (let i = 0; i < gWref.length; ++i) assert(approx(gWref[i], gWck[i], 1e-4), `checkpoint dW[${i}]`);
        for (let i = 0; i < gXref.length; ++i) assert(approx(gXref[i], gXck[i], 1e-4), `checkpoint dX[${i}]`);
        console.log(`  [PASS] checkpoint (${dev}): exact dW & dX parity`);
    }

    // 8. Custom VJP (`tape.customVjp`)
    {
        const tape = T.createTape();
        const x = tape.param(makeT([1.0, 2.0, -3.0, 0.5], 2, 2, dev));
        tape.begin();
        // Custom op: f(x) = x^3, f'(x) = 3 x^2
        const y = tape.customVjp([x],
            (inp) => {
                const arr = Array.from(inp.download()).map((v) => v * v * v);
                return { out: makeT(arr, 2, 2, dev), saved: inp.clone() };
            },
            (dOut, savedX) => {
                const g = Array.from(dOut.download());
                const sx = Array.from(savedX.download());
                return [makeT(g.map((gi, idx) => gi * 3 * sx[idx] * sx[idx]), 2, 2, dev)];
            }
        );
        tape.sumLoss(y);
        tape.backward();
        const gx = Array.from(tape.gradOf(x).download());
        const expected = [3.0, 12.0, 27.0, 0.75];
        for (let i = 0; i < 4; ++i) assert(approx(gx[i], expected[i], 1e-4), `customVjp[${i}]: ${gx[i]} vs ${expected[i]}`);
        console.log(`  [PASS] customVjp (${dev})`);
    }

    // 9. Implicit differentiation (`tape.fixedPoint`) — x* = 0.5 * x* + theta => x* = 2*theta, dx*/dtheta = 2
    {
        const tape = T.createTape();
        const theta = tape.param(makeT([0.5, -1.0, 0.25, 1.5], 2, 2, dev));
        const x0 = makeT([0, 0, 0, 0], 2, 2, dev);
        tape.begin();
        const xStar = tape.fixedPoint(x0, (x) => tape.add(tape.scale(x, 0.5), theta), {
            maxIters: 60, tol: 1e-6, bwdMaxIters: 60, bwdTol: 1e-6,
        });
        // L = sum(xStar^2) = sum(4 * theta^2) => dL/dtheta = 8 * theta
        tape.sumLoss(tape.mul(xStar, xStar));
        tape.backward();
        const gTheta = Array.from(tape.gradOf(theta).download());
        const thVals = [0.5, -1.0, 0.25, 1.5];
        for (let i = 0; i < 4; ++i) {
            assert(approx(gTheta[i], 8.0 * thVals[i], 2e-3), `fixedPoint[${i}]: ${gTheta[i]} vs ${8.0 * thVals[i]}`);
        }
        console.log(`  [PASS] fixedPoint implicit diff (${dev})`);
    }

    // 10. Formally verified fused TraceDAG (`tape.trace` + `lastTraceVerification`)
    {
        const tape = T.createTape();
        const a = tape.param(makeT([0.5, -0.4, 0.8, 0.3], 2, 2, dev));
        const b = tape.param(makeT([0.7, 0.2, -0.6, 0.9], 2, 2, dev));
        const x = tape.param(makeT([0.4, -0.8, 1.1, 0.2], 2, 2, dev));
        // Fused expression: (a * b + 0.5) * silu(x)
        const ops = [
            ['mul', 0, 1],        // node 3 = a * b
            ['addScalar', 3, 0.5],// node 4 = a * b + 0.5
            ['silu', 2],          // node 5 = silu(x)
            ['mul', 4, 5],        // node 6 = (a * b + 0.5) * silu(x)
        ];
        tape.begin();
        const y = tape.trace([a, b, x], ops);
        const cert = tape.lastTraceVerification();
        assert(cert && cert.allProven === true, `trace verification failed: ${JSON.stringify(cert)}`);
        tape.sumLoss(y);
        tape.backward();
        const ga = Array.from(tape.gradOf(a).download());
        const bx = Array.from(b.download());
        const xv = Array.from(x.download());
        for (let i = 0; i < 4; ++i) {
            const siluX = xv[i] / (1 + Math.exp(-xv[i]));
            const expGa = bx[i] * siluX;
            assert(approx(ga[i], expGa, 1e-3), `trace dA[${i}]: ${ga[i]} vs ${expGa}`);
        }
        console.log(`  [PASS] verified fused trace (${dev}): mirEquiv=${cert.mirEquivProven} spirvPtx=${cert.spirvPtxEquivProven} nanSafe=${cert.nanSafeProven}`);
    }

    // 11. Second-order HVP (`tape.hvp`) on f(x) = sum(x^4) => H*v = 12 * x^2 * v
    {
        const tape = T.createTape();
        const x = tape.param(makeT([1.0, -2.0, 0.5, 1.5], 2, 2, dev));
        const v = makeT([0.5, 1.0, -0.4, 0.25], 2, 2, dev);
        const hvps = tape.hvp([x], (t) => {
            const x2 = t.mul(x, x);
            return t.sumLoss(t.mul(x2, x2));
        }, [v], { eps: 1e-3 });
        const hv = Array.from(hvps[0].download());
        const xv = [1.0, -2.0, 0.5, 1.5];
        const vv = [0.5, 1.0, -0.4, 0.25];
        for (let i = 0; i < 4; ++i) {
            const expected = 12.0 * xv[i] * xv[i] * vv[i];
            assert(approx(hv[i], expected, 2e-2), `hvp[${i}]: ${hv[i]} vs ${expected}`);
        }
        console.log(`  [PASS] 2nd-order hvp (${dev})`);
    }

    // 12. vmap + AMP lossScale/unscale + clipGradNorm + captureStep
    {
        const tape = T.createTape();
        const W = tape.param(makeT([0.5, -0.2, 0.3, 0.4], 2, 2, dev));
        const X = tape.param(makeT([1.0, 2.0, -1.0, 0.5, 0.3, -0.7], 3, 2, dev));
        tape.setLossScale(8.0);
        tape.begin();
        const Y = tape.vmap((row) => tape.linear(W, null, row), [X]);
        assert(Y.rows === 3 && Y.cols === 2, `vmap shape: ${Y.rows}x${Y.cols}`);
        tape.sumLoss(tape.mul(Y, Y));
        tape.backward();
        const unscaled = tape.unscaleGrads();
        assert(unscaled.finite === true, 'unscaleGrads finite');
        const preNorm = tape.gradNorm();
        assert(preNorm > 0, 'gradNorm > 0');
        const clippedFrom = tape.clipGradNorm(0.5);
        assert(approx(clippedFrom, preNorm, 1e-4), 'clipGradNorm returned pre-norm');
        const postNorm = tape.gradNorm();
        assert(postNorm <= 0.501, `post clip norm=${postNorm}`);
        tape.setLossScale(1.0);

        const step = tape.captureStep(() => {
            tape.begin();
            const o = tape.linear(W, null, X);
            tape.sumLoss(tape.mul(o, o));
            tape.backward();
            tape.adamStep({ lr: 1e-3 });
        });
        step.launch();
        step.reset();
        console.log(`  [PASS] vmap + AMP + clipGradNorm + captureStep (${dev}, captured=${step.isCaptured})`);
    }
}

// 13. Neural + dynamic-loop (100 iterations) `.bk` simulator training, on the default backend.
{
    const dev = initDev;
    T.setDefaultDevice(dev);
    const mod = K.compile(`
        @knob const DAMP: f32 = 0.90;
        @knob const GAIN: f32 = 0.08;

        @kernel @grid(1)
        pub fn rollout_step(g: grid<1>, u_in: read_store<f32, 1>, steps: i32, u_out: write_store<f32, 1>) {
            let i: i32 = g.x();
            let src: f32 = u_in[i];
            var state: f32 = src;
            for (var k: i32 = 0; k < steps; k += 1) {
                state = state * DAMP + GAIN * src;
            }
            u_out[i] = state;
        }
    `, { runtimeKnobs: true });

    const tape = T.createTape();
    const W = tape.param(makeT([0.4, -0.3, 0.2, 0.5, -0.1, 0.6, 0.3, -0.2, 0.5, 0.2, -0.4, 0.3, -0.2, 0.4, 0.1, 0.5], 4, 4, dev));
    const b = tape.param(makeT([0.0, 0.0, 0.0, 0.0], 4, 1, dev));
    tape.knobs(mod, ['DAMP', 'GAIN']);

    const xIn = makeT([0.5, -0.3, 0.8, 0.2, -0.4, 0.6, 0.1, -0.5, 0.3, 0.7, -0.2, 0.4, -0.6, 0.2, 0.5, -0.1], 4, 4, dev);
    const target = makeT([0.8, 0.8, 0.8, 0.8, 0.8, 0.8, 0.8, 0.8, 0.8, 0.8, 0.8, 0.8, 0.8, 0.8, 0.8, 0.8], 4, 4, dev);

    let firstLoss = 0, lastLoss = 0;
    for (let iter = 0; iter < 15; ++iter) {
        tape.begin();
        const ctrl = tape.silu(tape.linear(W, b, xIn));
        const simOut = tape.kernel(mod, 'rollout_step', 16, [ctrl, 100], {
            outShape: [4, 4],
            maxLoopIters: 128,
            subgroupReduceKnobs: true,
        });
        const loss = tape.mseLoss(simOut, target);
        if (iter === 0) firstLoss = loss;
        lastLoss = loss;
        tape.backward();
        tape.adamStep({ lr: 0.05 });
    }
    console.log(`  [PASS] hybrid neural + 100-iter dynamic .bk rollout (${dev}): loss ${firstLoss.toFixed(4)} -> ${lastLoss.toFixed(4)}, DAMP=${tape.knobValue(mod, 'DAMP').toFixed(4)}, GAIN=${tape.knobValue(mod, 'GAIN').toFixed(4)}`);
    assert(lastLoss < firstLoss * 0.5, `hybrid training did not converge: ${firstLoss} -> ${lastLoss}`);
}

console.log('test_diff_tape_compute OK');
