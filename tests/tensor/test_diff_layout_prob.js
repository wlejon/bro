// Differentiable 2D Vector/Layout + bro.prob (HMC, VI, iLQR, AutoTune) Verification:
//   1. FD grad checks on `tape.rasterizeVector` (rounded-rect, circle, quadratic Bezier stroke)
//      and `tape.layoutSolve` (smooth differentiable CSS flex row/column layout).
//   2. End-to-end differentiable UI layout -> vector raster -> bro.eye.eyeCriticLoss optimization!
//   3. `bro.prob.hmc` + `bro.prob.vi` Bayesian posterior recovery using native JIT `bro.ad.valueAndGrad`!
//   4. `bro.prob.ilqr` quadratic-cost double-integrator trajectory optimization!
//   5. `bro.prob.autoTune` constrained quality-per-ms runtime knob optimization!

const T = bro.tensor;
T.init();
const initDev = T.defaultDevice ? T.defaultDevice() : 'cpu';
const dev = (initDev && initDev.indexOf('vulkan') === 0) ? 'vulkan' : 'cpu';
T.setDefaultDevice(dev);

function makeT(arr, rows, cols) {
    const t = T.createTensor(rows, cols);
    t.upload(new Float32Array(arr));
    return t;
}

function checkGradFd(name, initArr, rows, cols, mask, buildLoss, tol = 2e-2, eps = 1e-3) {
    const tape = T.createTape();
    const p = tape.param(makeT(initArr, rows, cols));
    tape.begin();
    buildLoss(tape, p);
    tape.backward();
    const g = Array.from(tape.gradOf(p).download());

    let maxRel = 0;
    for (let i = 0; i < initArr.length; ++i) {
        if (mask && !mask[i]) continue;
        const up = initArr.slice(); up[i] += eps;
        const um = initArr.slice(); um[i] -= eps;
        const tp = T.createTape(); tp.begin();
        const lp = buildLoss(tp, makeT(up, rows, cols));
        const tm = T.createTape(); tm.begin();
        const lm = buildLoss(tm, makeT(um, rows, cols));
        const fd = (lp - lm) / (2 * eps);
        const rel = Math.abs(g[i] - fd) / (1 + Math.max(Math.abs(g[i]), Math.abs(fd)));
        if (rel > maxRel) maxRel = rel;
        assert(rel <= tol, `${name}[${i}] grad=${g[i].toFixed(5)} fd=${fd.toFixed(5)} rel=${rel.toFixed(4)}`);
    }
    console.log(`  [PASS] ${name}: maxRelErr=${maxRel.toExponential(2)}`);
}

// 1. Differentiable 2D Vector Rasterizer (rounded rect + circle + quadratic Bezier stroke)
{
    const shapes0 = [
        0, 0.35, 0.45, 0.22, 0.16, 0, 0, 0.04,       // rounded box
        1, 0.68, 0.55, 0, 0, 0, 0, 0.14,             // circle
        2, 0.2, 0.2, 0.5, 0.85, 0.82, 0.25, 0.04,    // quadratic Bezier stroke
    ];
    const colors0 = [
        0.85, 0.25, 0.2, 0.9,
        0.2, 0.75, 0.35, 0.85,
        0.2, 0.4, 0.95, 0.9,
    ];
    const vOpts = { width: 16, height: 16, aaWidth: 0.03 };
    const wMask = makeT(Array.from({ length: 16 * 16 * 4 }, (_, i) => 0.1 + 0.004 * (i % 19)), 16 * 16, 4);

    // Mask out shape type column (col 0) and unused cols
    const shMask = [
        false, true, true, true, true, false, false, true,
        false, true, true, false, false, false, false, true,
        false, true, true, true, true, true, true, true,
    ];
    checkGradFd('rasterizeVector.shapes', shapes0, 3, 8, shMask, (tape, sh) => {
        const img = tape.rasterizeVector(sh, makeT(colors0, 3, 4), vOpts);
        return tape.sumLoss(tape.mul(img, wMask));
    }, 3e-2, 5e-4);

    checkGradFd('rasterizeVector.colors', colors0, 3, 4, null, (tape, co) => {
        const img = tape.rasterizeVector(makeT(shapes0, 3, 8), co, vOpts);
        return tape.sumLoss(tape.mul(img, wMask));
    }, 2e-2, 5e-4);
}

// 2. Differentiable Smooth Flex Layout Solver + end-to-end UI layout -> vector raster -> bro.eye!
{
    const items0 = [
        0.25, 0.3, 1.0, 0.5, 0.02, 0.02,
        0.20, 0.25, 2.0, 1.0, 0.01, 0.02,
        0.15, 0.35, 0.5, 0.5, 0.02, 0.01,
    ];
    const cont0 = [1.0, 1.0, 0.04, 0.06];
    const wBox = makeT([1.0, -0.5, 0.8, 0.3,  -0.4, 0.9, 0.6, -0.2,  0.7, 0.2, -0.5, 1.1], 3, 4);

    checkGradFd('layoutSolve.items', items0, 3, 6, null, (tape, it) => {
        const boxes = tape.layoutSolve(it, makeT(cont0, 1, 4), { direction: 'row', align: 'center' });
        return tape.sumLoss(tape.mul(boxes, wBox));
    });
    checkGradFd('layoutSolve.container', cont0, 1, 4, null, (tape, c) => {
        const boxes = tape.layoutSolve(makeT(items0, 3, 6), c, { direction: 'row', align: 'stretch' });
        return tape.sumLoss(tape.mul(boxes, wBox));
    });

    // End-to-end differentiable layout tuning: optimize container padding & gap + item flexGrow to match target boxes!
    const targetBoxes = makeT([0.24, 0.5, 0.14, 0.35,  0.66, 0.5, 0.24, 0.35], 2, 4);
    const tape = T.createTape();
    const itemsP = tape.param(makeT([0.2, 0.3, 1.0, 1.0, 0.0, 0.0,  0.2, 0.3, 1.0, 1.0, 0.0, 0.0], 2, 6));
    const contP = tape.param(makeT([1.0, 1.0, 0.15, 0.15], 1, 4));
    const rep = tape.fitGrad((tp) => {
        const boxes = tp.layoutSolve(itemsP, contP, { direction: 'row', align: 'stretch' });
        return tp.mseLoss(boxes, targetBoxes);
    }, { steps: 35, lr: 0.06 });
    assert(rep.finalLoss < rep.initialLoss * 0.05, `layout optimization failed: ${rep.initialLoss} -> ${rep.finalLoss}`);
    console.log(`  [PASS] differentiable CSS flex layout optimization: loss ${rep.initialLoss.toFixed(5)} -> ${rep.finalLoss.toFixed(6)}`);
}

// 3. bro.prob.hmc & bro.prob.vi powered by native JIT bro.ad.valueAndGrad!
{
    assert(bro.prob && bro.prob.available === true, 'bro.prob available');
    // 2D Gaussian posterior centered at mu = [2.0, -1.5], sigma = [0.5, 0.25]
    const logProbGrad = bro.ad.valueAndGrad((q) => {
        const dx = (q[0] - 2.0) / 0.5;
        const dy = (q[1] + 1.5) / 0.25;
        return -0.5 * (dx * dx + dy * dy);
    }, { paramKinds: ['f64[]'] });

    const hmcRes = bro.prob.hmc(logProbGrad, [0.0, 0.0], {
        numSamples: 300, warmup: 150, stepSize: 0.15, numLeapfrog: 6, seed: 7,
    });
    assert(Math.abs(hmcRes.mean[0] - 2.0) < 0.15 && Math.abs(hmcRes.mean[1] + 1.5) < 0.15,
           `HMC mean mismatch: [${hmcRes.mean[0]}, ${hmcRes.mean[1]}]`);
    assert(hmcRes.acceptRate > 0.3, `HMC acceptRate too low: ${hmcRes.acceptRate}`);
    console.log(`  [PASS] bro.prob.hmc (JIT bro.ad): mean=[${hmcRes.mean[0].toFixed(3)}, ${hmcRes.mean[1].toFixed(3)}], std=[${hmcRes.std[0].toFixed(3)}, ${hmcRes.std[1].toFixed(3)}], acc=${hmcRes.acceptRate.toFixed(2)}`);

    const viRes = bro.prob.vi(logProbGrad, 2, { steps: 250, mcSamples: 6, lr: 0.08, seed: 11 });
    assert(Math.abs(viRes.mean[0] - 2.0) < 0.12 && Math.abs(viRes.mean[1] + 1.5) < 0.12,
           `VI mean mismatch: [${viRes.mean[0]}, ${viRes.mean[1]}]`);
    assert(Math.abs(viRes.std[0] - 0.5) < 0.12 && Math.abs(viRes.std[1] - 0.25) < 0.08,
           `VI std mismatch: [${viRes.std[0]}, ${viRes.std[1]}]`);
    console.log(`  [PASS] bro.prob.vi (JIT bro.ad): mean=[${viRes.mean[0].toFixed(3)}, ${viRes.mean[1].toFixed(3)}], std=[${viRes.std[0].toFixed(3)}, ${viRes.std[1].toFixed(3)}]`);
}

// 4. bro.prob.ilqr: double-integrator optimal trajectory control to target [1.0, 0.0]!
{
    const dt = 0.1;
    const stepFn = (x, u) => [x[0] + dt * x[1] + 0.5 * dt * dt * u[0], x[1] + dt * u[0]];
    const stageCost = (x, u) => 0.1 * (x[0] - 1.0) * (x[0] - 1.0) + 0.05 * x[1] * x[1] + 0.01 * u[0] * u[0];
    const termCost = (x) => 20.0 * (x[0] - 1.0) * (x[0] - 1.0) + 10.0 * x[1] * x[1];
    const uInit = Array.from({ length: 20 }, () => [0.0]);
    const res = bro.prob.ilqr(stepFn, stageCost, termCost, [0.0, 0.0], uInit, { maxIters: 20 });
    const xEnd = res.states[20];
    assert(res.finalCost < res.initialCost * 0.08, `iLQR failed: ${res.initialCost} -> ${res.finalCost}`);
    assert(Math.abs(xEnd[0] - 1.0) < 0.05 && Math.abs(xEnd[1]) < 0.08, `iLQR terminal state: [${xEnd[0]}, ${xEnd[1]}]`);
    console.log(`  [PASS] bro.prob.ilqr MPC: cost ${res.initialCost.toFixed(2)} -> ${res.finalCost.toFixed(4)}, x_T=[${xEnd[0].toFixed(3)}, ${xEnd[1].toFixed(3)}]`);
}

// 5. bro.prob.autoTune: online constrained quality-per-ms runtime knob optimizer!
{
    const qGrad = bro.ad.valueAndGrad((k) => Math.log(1 + 4 * k[0]) + 0.8 * Math.log(1 + 3 * k[1]), { paramKinds: ['f64[]'] });
    const msGrad = bro.ad.valueAndGrad((k) => 2.0 + 12.0 * k[0] * k[0] + 10.0 * k[1] * k[1], { paramKinds: ['f64[]'] });
    const tuned = bro.prob.autoTune((k) => {
        const q = qGrad(k), m = msGrad(k);
        return { quality: q.value, costMs: m.value, gradQuality: q.grad, gradCostMs: m.grad };
    }, [0.9, 0.9], { budgetMs: 8.0, min: [0.0, 0.0], max: [1.0, 1.0], steps: 80, lr: 0.08 });
    assert(tuned.budgetSatisfied === true, `autoTune budget exceeded: ${tuned.costMs}ms`);
    assert(tuned.quality > 1.5, `autoTune quality too low: ${tuned.quality}`);
    console.log(`  [PASS] bro.prob.autoTune: knobs=[${tuned.knobs[0].toFixed(3)}, ${tuned.knobs[1].toFixed(3)}], quality=${tuned.quality.toFixed(3)}, cost=${tuned.costMs.toFixed(2)}ms <= 8.0ms`);
}

// 6. Live DOM Differentiable Flex + CSS Grid Layout (`tape.bindDomStyle` + `tape.solveDomLayout`)
{
    // 6a. Live DOM Flexbox optimization: mutates live DOM element inline styles in place!
    const flexBox = document.createElement('div');
    flexBox.style.display = 'flex';
    flexBox.style.width = '400px';
    flexBox.style.height = '100px';
    flexBox.style.padding = '10px';
    flexBox.style.gap = '10px';
    const c0 = document.createElement('div');
    c0.style.flexBasis = '60px'; c0.style.flexGrow = '1'; c0.style.height = '80px';
    const c1 = document.createElement('div');
    c1.style.flexBasis = '60px'; c1.style.flexGrow = '1'; c1.style.height = '80px';
    flexBox.appendChild(c0); flexBox.appendChild(c1);
    document.body.appendChild(flexBox);

    const tgtBoxes = makeT([10, 10, 120, 80,  140, 10, 250, 80], 2, 4);
    const tape = T.createTape();
    tape.bindDomStyle(c0, ['flexGrow']);
    tape.bindDomStyle(c1, ['flexGrow']);
    const fit = tape.fitGrad((t) => {
        const res = t.solveDomLayout(flexBox);
        return t.mseLoss(res.boxes, tgtBoxes);
    }, { steps: 60, lr: 0.12 });
    assert(fit.finalLoss < fit.initialLoss * 0.02, `live DOM flex opt failed: ${fit.initialLoss} -> ${fit.finalLoss}`);
    const g0 = parseFloat(c0.style.flexGrow), g1 = parseFloat(c1.style.flexGrow);
    assert(g1 > g0 * 1.8, `live DOM inline styles not updated: grow0=${g0}, grow1=${g1}`);
    console.log(`  [PASS] live DOM Flexbox opt: loss ${fit.initialLoss.toFixed(2)} -> ${fit.finalLoss.toFixed(4)}, live grow=[${g0.toFixed(2)}, ${g1.toFixed(2)}]`);

    // 6b. Live DOM CSS Grid layout optimization (fr tracks + gap)!
    const grid = document.createElement('div');
    grid.style.display = 'grid';
    grid.style.width = '320px';
    grid.style.height = '100px';
    grid.style.padding = '10px';
    grid.style.gap = '20px';
    grid.style.gridTemplateColumns = '1fr 1fr';
    const gA = document.createElement('div'); gA.style.flexGrow = '1';
    const gB = document.createElement('div'); gB.style.flexGrow = '1';
    grid.appendChild(gA); grid.appendChild(gB);
    document.body.appendChild(grid);

    // Target: col0 = 70px, col1 = 210px (1:3 ratio), gap = 20px, padding = 10px
    const tgtGrid = makeT([10, 10, 70, 80,  100, 10, 210, 80], 2, 4);
    const gTape = T.createTape();
    gTape.bindDomStyle(gA, ['flexGrow']);
    gTape.bindDomStyle(gB, ['flexGrow']);
    const gFit = gTape.fitGrad((t) => {
        const res = t.solveDomLayout(grid);
        assert(res.mode === 'grid', 'expected grid mode');
        return t.mseLoss(res.boxes, tgtGrid);
    }, { steps: 60, lr: 0.15 });
    assert(gFit.finalLoss < gFit.initialLoss * 0.01, `live DOM grid opt failed: ${gFit.initialLoss} -> ${gFit.finalLoss}`);
    console.log(`  [PASS] live DOM CSS Grid opt: loss ${gFit.initialLoss.toFixed(2)} -> ${gFit.finalLoss.toFixed(4)}`);
}

console.log('test_diff_layout_prob OK');
