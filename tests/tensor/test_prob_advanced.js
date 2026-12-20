// Compiler-Accelerated bro.prob Verification:
//   1. Exact-JIT Box-iLQR (`bro.prob.ilqr` with `uMin`/`uMax`, `usedJitAd === true`).
//   2. Warm-started Receding-Horizon MPC (`bro.prob.createMpc`) on nonlinear pendulum control.
//   3. Stan-grade NUTS (`bro.prob.nuts`) with dual averaging + Welford diagonal mass matrix
//      on a strongly correlated 2D Gaussian (native JIT `logProb`, zero marshaling).
//   4. SVGD (`bro.prob.svgd`) batched Stein Variational Gradient Descent on a correlated posterior.
//   5. Full-Rank Cholesky ADVI (`bro.prob.vi({ covariance: 'full' })`) recovering off-diagonal covariance.
//   6. JIT `bro.prob.autoTune({ qualityFn, costFn }, ...)` with live `onUpdate` knob hook.

// ---- 1. Exact-JIT Box-iLQR with Control Bounds ------------------------------
{
    function step(x, u) {
        let dt = 0.1;
        return [x[0] + dt * x[1] + 0.5 * dt * dt * u[0], x[1] + dt * u[0]];
    }
    function stage(x, u, t) {
        let ex = x[0] - 1.5;
        let ev = x[1];
        return 0.5 * (ex * ex + 0.2 * ev * ev + 0.05 * u[0] * u[0]);
    }
    function term(x) {
        let ex = x[0] - 1.5;
        let ev = x[1];
        return 25.0 * (ex * ex + ev * ev);
    }

    const T = 35;
    const uInit = [];
    for (let t = 0; t < T; ++t) uInit.push([0.0]);
    const res = bro.prob.ilqr(step, stage, term, [0.0, 0.0], uInit, {
        maxIters: 35,
        uMin: [-0.8],
        uMax: [0.8],
    });
    assert(res.usedJitAd === true, `Box-iLQR should compile natively via bro.ad (got usedJitAd=${res.usedJitAd})`);
    assert(res.finalCost < res.initialCost * 0.2, `Box-iLQR cost drop failed: ${res.initialCost} -> ${res.finalCost}`);
    let maxAbsU = 0;
    for (let t = 0; t < T; ++t) {
        const u = res.controls[t][0];
        if (Math.abs(u) > maxAbsU) maxAbsU = Math.abs(u);
        assert(u >= -0.8 - 1e-9 && u <= 0.8 + 1e-9, `Box-iLQR violated u bounds at t=${t}: ${u}`);
    }
    const xT = res.states[T];
    assert(Math.abs(xT[0] - 1.5) < 0.08 && Math.abs(xT[1]) < 0.15,
           `Box-iLQR terminal state off: [${xT[0].toFixed(3)}, ${xT[1].toFixed(3)}]`);
    console.log(`  [PASS] JIT Box-iLQR: usedJitAd=${res.usedJitAd}, cost ${res.initialCost.toFixed(2)} -> ${res.finalCost.toFixed(3)}, max|u|=${maxAbsU.toFixed(3)} <= 0.800, x_T=[${xT[0].toFixed(3)}, ${xT[1].toFixed(3)}]`);
}

// ---- 2. Receding-Horizon MPC on Nonlinear Inverted Pendulum -----------------
{
    // State: [theta, omega], upright target = [0, 0]; dynamics: theta'' = g/L * sin(theta) + u
    function pendStep(x, u) {
        let dt = 0.05;
        let alpha = 4.0 * Math.sin(x[0]) - 0.15 * x[1] + u[0];
        let w1 = x[1] + dt * alpha;
        let th1 = x[0] + dt * w1;
        return [th1, w1];
    }
    function pendStage(x, u) {
        return 2.0 * x[0] * x[0] + 0.3 * x[1] * x[1] + 0.05 * u[0] * u[0];
    }
    function pendTerm(x) {
        return 30.0 * x[0] * x[0] + 5.0 * x[1] * x[1];
    }

    const mpc = bro.prob.createMpc(pendStep, pendStage, pendTerm, {
        horizon: 24,
        stateDim: 2,
        controlDim: 1,
        uMin: [-4.5],
        uMax: [4.5],
        maxIters: 15,
    });
    assert(mpc.usedJitAd === true, 'MPC should compile dynamics & costs natively via bro.ad');

    let x = [1.0, 0.0];
    let maxU = 0;
    for (let step = 0; step < 45; ++step) {
        const sol = mpc.solve(x);
        const u = sol.action[0];
        if (Math.abs(u) > maxU) maxU = Math.abs(u);
        assert(u >= -4.5 - 1e-9 && u <= 4.5 + 1e-9, `MPC action violated bounds: ${u}`);
        x = pendStep(x, [u]);
    }
    assert(Math.abs(x[0]) < 0.08 && Math.abs(x[1]) < 0.15,
           `MPC pendulum failed to stabilize upright: [${x[0].toFixed(3)}, ${x[1].toFixed(3)}]`);
    console.log(`  [PASS] Receding-Horizon MPC (nonlinear pendulum): final=[${x[0].toFixed(4)}, ${x[1].toFixed(4)}], max|u|=${maxU.toFixed(3)} <= 4.500`);
}

// ---- 3. Stan-Grade NUTS on Correlated 2D Gaussian ---------------------------
// True posterior: mu = [2.0, -1.5], sigma_0 = 0.8, sigma_1 = 0.4, rho = 0.75
// Precision matrix Sigma^{-1}: det = (1 - rho^2) = 0.4375
{
    function corrLogProb(q) {
        let z0 = (q[0] - 2.0) / 0.8;
        let z1 = (q[1] + 1.5) / 0.4;
        let invOneMinusR2 = 1.0 / (1.0 - 0.75 * 0.75);
        return -0.5 * invOneMinusR2 * (z0 * z0 - 1.5 * z0 * z1 + z1 * z1);
    }

    const nuts = bro.prob.nuts(corrLogProb, [0.0, 0.0], {
        numSamples: 600,
        warmup: 300,
        targetAccept: 0.8,
        seed: 7,
    });
    assert(nuts.usedJitAd === true, 'NUTS should JIT-compile pure numeric logProb natively');
    assert(nuts.divergences === 0, `NUTS had unexpected divergences: ${nuts.divergences}`);
    assert(Math.abs(nuts.mean[0] - 2.0) < 0.15 && Math.abs(nuts.mean[1] + 1.5) < 0.1,
           `NUTS mean mismatch: [${nuts.mean[0].toFixed(3)}, ${nuts.mean[1].toFixed(3)}]`);
    assert(Math.abs(nuts.std[0] - 0.8) < 0.15 && Math.abs(nuts.std[1] - 0.4) < 0.1,
           `NUTS std mismatch: [${nuts.std[0].toFixed(3)}, ${nuts.std[1].toFixed(3)}]`);

    // Empirical correlation
    let cov01 = 0;
    for (let i = 0; i < nuts.samples.length; ++i) {
        cov01 += (nuts.samples[i][0] - nuts.mean[0]) * (nuts.samples[i][1] - nuts.mean[1]);
    }
    cov01 /= nuts.samples.length;
    const rhoHat = cov01 / (nuts.std[0] * nuts.std[1]);
    assert(Math.abs(rhoHat - 0.75) < 0.12, `NUTS correlation mismatch: rhoHat=${rhoHat.toFixed(3)}`);
    assert(nuts.invMass[0] > nuts.invMass[1] * 1.8, `NUTS Welford invMass should adapt to 4:1 variance ratio: [${nuts.invMass[0].toFixed(3)}, ${nuts.invMass[1].toFixed(3)}]`);
    console.log(`  [PASS] bro.prob.nuts (JIT): mean=[${nuts.mean[0].toFixed(3)}, ${nuts.mean[1].toFixed(3)}], std=[${nuts.std[0].toFixed(3)}, ${nuts.std[1].toFixed(3)}], rho=${rhoHat.toFixed(3)}, invMass=[${nuts.invMass[0].toFixed(2)}, ${nuts.invMass[1].toFixed(2)}], div=${nuts.divergences}`);
}

// ---- 4. SVGD on Correlated 2D Gaussian --------------------------------------
// True posterior: mu = [1.5, -1.0], sigma_0 = 0.6, sigma_1 = 0.5, rho = -0.6
{
    function svgdLogProb(q) {
        let z0 = (q[0] - 1.5) / 0.6;
        let z1 = (q[1] + 1.0) / 0.5;
        let invD = 1.0 / (1.0 - 0.36);
        return -0.5 * invD * (z0 * z0 + 1.2 * z0 * z1 + z1 * z1);
    }

    const sv = bro.prob.svgd(svgdLogProb, 2, {
        numParticles: 48,
        steps: 350,
        lr: 0.08,
        seed: 13,
    });
    assert(sv.usedJitAd === true, 'SVGD should use batched native JIT AD');
    assert(Math.abs(sv.mean[0] - 1.5) < 0.12 && Math.abs(sv.mean[1] + 1.0) < 0.12,
           `SVGD mean mismatch: [${sv.mean[0].toFixed(3)}, ${sv.mean[1].toFixed(3)}]`);
    const rhoSv = sv.covariance[1] / (sv.std[0] * sv.std[1]);
    assert(rhoSv < -0.35 && rhoSv > -0.85, `SVGD correlation mismatch: rho=${rhoSv.toFixed(3)}`);
    console.log(`  [PASS] bro.prob.svgd (JIT batched): mean=[${sv.mean[0].toFixed(3)}, ${sv.mean[1].toFixed(3)}], std=[${sv.std[0].toFixed(3)}, ${sv.std[1].toFixed(3)}], rho=${rhoSv.toFixed(3)}`);
}

// ---- 5. Full-Rank Cholesky ADVI on Correlated 2D Gaussian -------------------
{
    function corrLogProb2(q) {
        let z0 = (q[0] - 2.0) / 0.8;
        let z1 = (q[1] + 1.5) / 0.4;
        let invD = 1.0 / (1.0 - 0.75 * 0.75);
        return -0.5 * invD * (z0 * z0 - 1.5 * z0 * z1 + z1 * z1);
    }

    const vi = bro.prob.vi(corrLogProb2, 2, {
        covariance: 'full',
        steps: 600,
        mcSamples: 8,
        lr: 0.04,
        seed: 19,
    });
    assert(vi.usedJitAd === true, 'Full-rank VI should JIT-compile pure numeric logProb natively');
    assert(Math.abs(vi.mean[0] - 2.0) < 0.1 && Math.abs(vi.mean[1] + 1.5) < 0.08,
           `Full-rank VI mean mismatch: [${vi.mean[0].toFixed(3)}, ${vi.mean[1].toFixed(3)}]`);
    const cov01 = vi.covariance[1];
    const rhoVi = cov01 / (vi.std[0] * vi.std[1]);
    assert(Math.abs(cov01 - 0.24) < 0.06, `Full-rank VI cov[0,1] mismatch: ${cov01.toFixed(3)} vs 0.240`);
    assert(Math.abs(rhoVi - 0.75) < 0.1, `Full-rank VI rho mismatch: ${rhoVi.toFixed(3)} vs 0.750`);
    console.log(`  [PASS] bro.prob.vi (full-rank Cholesky, JIT): mean=[${vi.mean[0].toFixed(3)}, ${vi.mean[1].toFixed(3)}], cov01=${cov01.toFixed(3)} (true 0.240), rho=${rhoVi.toFixed(3)}`);
}

// ---- 6. JIT Auto-Tuner with live onUpdate hook ------------------------------
{
    function qualityFn(k) {
        return 2.0 * Math.log(1.0 + 3.0 * k[0]) + 1.5 * Math.log(1.0 + 2.0 * k[1]);
    }
    function costFn(k) {
        return 1.5 + 9.0 * k[0] * k[0] + 7.0 * k[1] * k[1];
    }
    let liveUpdates = 0;
    let lastLive = null;
    const tuned = bro.prob.autoTune({ qualityFn, costFn }, [0.9, 0.9], {
        min: [0.05, 0.05],
        max: [1.0, 1.0],
        budgetMs: 6.0,
        steps: 80,
        lr: 0.06,
        penalty: 3.0,
        onUpdate(knobs) {
            liveUpdates++;
            lastLive = [knobs[0], knobs[1]];
        },
    });
    assert(tuned.usedJitAd === true, 'autoTune({qualityFn, costFn}) should compile natively via bro.ad');
    assert(tuned.budgetSatisfied === true, `autoTune exceeded budget: ${tuned.costMs.toFixed(2)}ms > 6.0ms`);
    assert(liveUpdates === 80 && lastLive !== null, `autoTune onUpdate should fire each step (got ${liveUpdates})`);
    console.log(`  [PASS] bro.prob.autoTune (JIT + live hook): knobs=[${tuned.knobs[0].toFixed(3)}, ${tuned.knobs[1].toFixed(3)}], Q=${tuned.quality.toFixed(3)}, cost=${tuned.costMs.toFixed(2)}ms <= 6.0ms`);
}

console.log('test_prob_advanced OK');
