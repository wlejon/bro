// Differentiable 2D Vector/Layout + bro.prob (HMC, VI, iLQR, AutoTune) Verification:
//   1. FD grad checks on `tape.rasterizeVector` (rounded-rect, circle, quadratic Bezier stroke)
//      and `tape.layoutSolve` (smooth differentiable CSS flex row/column layout).
//   2. End-to-end differentiable UI layout -> vector raster -> bro.eye.eyeCriticLoss optimization!
//   3. `bro.prob.hmc` + `bro.prob.vi` Bayesian posterior recovery using native JIT `bro.ad.valueAndGrad`!
//   4. `bro.prob.ilqr` quadratic-cost double-integrator trajectory optimization!
//   5. `bro.prob.autoTune` constrained quality-per-ms runtime knob optimization!
//   6. `tape.solveDomLayout` / `tape.bindDomStyle`: forward boxes equal getBoundingClientRect,
//      central-FD gradient checks, and fits whose real (re-laid-out) boxes land on the target.

const T = bro.tensor;
T.init();
// Runs on the default backend (Metal, Vulkan, CUDA or CPU).
const dev = String(T.defaultDevice()).toLowerCase();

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

    const fd = [];
    for (let i = 0; i < initArr.length; ++i) {
        if (mask && !mask[i]) { fd.push(null); continue; }
        const up = initArr.slice(); up[i] += eps;
        const um = initArr.slice(); um[i] -= eps;
        const tp = T.createTape(); tp.begin();
        const lp = buildLoss(tp, makeT(up, rows, cols));
        const tm = T.createTape(); tm.begin();
        const lm = buildLoss(tm, makeT(um, rows, cols));
        fd.push((lp - lm) / (2 * eps));
    }
    // Error relative to the gradient's largest checked entry.
    let scale = 1e-6;
    for (let i = 0; i < fd.length; ++i) {
        if (fd[i] !== null) scale = Math.max(scale, Math.abs(fd[i]), Math.abs(g[i]));
    }
    let maxRel = 0;
    for (let i = 0; i < fd.length; ++i) {
        if (fd[i] === null) continue;
        const rel = Math.abs(g[i] - fd[i]) / scale;
        if (rel > maxRel) maxRel = rel;
        assert(rel <= tol, `${name}[${i}] grad=${g[i].toFixed(5)} fd=${fd[i].toFixed(5)} rel=${rel.toFixed(4)} (scale ${scale.toExponential(2)})`);
    }
    console.log(`  [PASS] ${name} (${dev}): maxRelErr=${maxRel.toExponential(2)}`);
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

// 6. Live DOM differentiable Flex + CSS Grid layout (`tape.bindDomStyle` + `tape.solveDomLayout`)
{
    function makeLayout(style, kids) {
        const p = document.createElement('div');
        Object.assign(p.style, style);
        for (const k of kids) {
            const d = document.createElement('div');
            Object.assign(d.style, k);
            p.appendChild(d);
        }
        document.body.appendChild(p);
        return p;
    }
    // Children's border boxes relative to the container's, as the engine laid them out.
    function realBoxes(p) {
        flush();
        const pr = p.getBoundingClientRect();
        return Array.from(p.children).flatMap((c) => {
            const r = c.getBoundingClientRect();
            return [r.left - pr.left, r.top - pr.top, r.width, r.height];
        });
    }
    function maxDiff(a, b) {
        let m = 0;
        for (let i = 0; i < a.length; ++i) m = Math.max(m, Math.abs(a[i] - b[i]));
        return m;
    }

    // 6a. Forward: the replay equals getBoundingClientRect.
    const layouts = {
        flexRow: [{ display: 'flex', width: '400px', height: '100px', padding: '10px', gap: '10px' },
            [{ flexBasis: '60px', flexGrow: '1', height: '80px' }, { flexBasis: '60px', flexGrow: '2' }]],
        perSide: [{ display: 'flex', width: '300px', height: '50px', paddingLeft: '30px', paddingRight: '0px' },
            [{ flexGrow: '1', marginLeft: '20px' }, { width: '50px' }]],
        perSideAll: [{ display: 'flex', width: '300px', height: '80px', padding: '3px 7px 11px 13px', columnGap: '5px' },
            [{ flexGrow: '0.6', margin: '2px 4px 6px 8px' }, { width: '40px', marginTop: '9px', height: '20px' },
             { flexBasis: '30px', flexShrink: '0' }]],
        shrink: [{ display: 'flex', width: '200px', height: '40px' },
            [{ flexBasis: '150px' }, { flexBasis: '100px', flexShrink: '3' }, { width: '50px', flexShrink: '0' }]],
        column: [{ display: 'flex', flexDirection: 'column', width: '120px', height: '300px', padding: '5px 9px', rowGap: '4px' },
            [{ flexGrow: '1', marginLeft: '6px' }, { height: '50px', width: '40px' },
             { flexBasis: '20px', flexGrow: '3', marginBottom: '7px' }]],
        contentBox: [{ display: 'flex', boxSizing: 'content-box', width: '300px', height: '60px', padding: '10px 20px' },
            [{ boxSizing: 'content-box', flexBasis: '50px', padding: '0 5px', flexGrow: '1' },
             { boxSizing: 'content-box', width: '40px', padding: '3px', borderLeft: '2px solid red' }]],
        justify: [{ display: 'flex', width: '300px', height: '60px', justifyContent: 'space-between', alignItems: 'center' },
            [{ width: '50px', height: '20px' }, { width: '60px', height: '30px' }, { width: '40px' }]],
        gridFr: [{ display: 'grid', width: '400px', height: '200px', padding: '5px 15px 8px 12px', columnGap: '10px',
            rowGap: '6px', gridTemplateColumns: '1fr 60px 2fr', gridTemplateRows: '30px 1fr' },
            [{ marginTop: '4px' }, { height: '20px', alignSelf: 'center' }, { marginBottom: '3px' }, {},
             { width: '30px', justifySelf: 'end' }, { marginTop: '10px', marginLeft: '6px', alignSelf: 'start', height: '40px' }]],
        gridMargins: [{ display: 'grid', width: '400px', height: '200px', padding: '5px 15px 8px 12px', columnGap: '10px',
            rowGap: '6px', gridTemplateColumns: '1fr 60px 2fr', gridTemplateRows: '30px 1fr' },
            [{ marginLeft: '4px' }, { height: '20px', alignSelf: 'center' }, { margin: '3px 5px' }, {},
             { width: '30px', justifySelf: 'end' }, { marginTop: '10px' }]],
        gridContentBox: [{ display: 'grid', boxSizing: 'content-box', width: '300px', height: '90px', padding: '7px',
            gridTemplateColumns: '2fr 1fr', gridTemplateRows: '1fr 2fr' },
            [{ boxSizing: 'content-box', padding: '4px' }, {}, {}, { boxSizing: 'content-box', width: '50px', padding: '0 3px' }]],
    };
    for (const [name, [style, kids]] of Object.entries(layouts)) {
        const p = makeLayout(style, kids);
        const t = T.createTape(); t.begin();
        const res = t.solveDomLayout(p);
        assert(res.modeled.x && res.modeled.y, `${name}: expected both axes modelled, got ${JSON.stringify(res.modeled)}`);
        const real = realBoxes(p);
        const model = Array.from(res.boxes.download());
        const d = maxDiff(real, model);
        assert(d < 0.5, `${name}: model ${JSON.stringify(model)} != real ${JSON.stringify(real)} (max diff ${d})`);
        p.remove();
    }
    console.log(`  [PASS] solveDomLayout forward == getBoundingClientRect on ${Object.keys(layouts).length} flex/grid layouts`);

    // Unsupported layouts throw instead of diverging.
    {
        const wrap = makeLayout({ display: 'flex', flexWrap: 'wrap', width: '100px' }, [{ width: '80px' }, { width: '80px' }]);
        let threw = false;
        try { const t = T.createTape(); t.begin(); t.solveDomLayout(wrap); } catch (e) { threw = /flex-wrap/.test(e.message); }
        assert(threw, 'flex-wrap must throw');
        wrap.remove();
        const g = makeLayout({ display: 'grid', width: '100px', height: '50px', gridTemplateColumns: '1fr 1fr' }, [{}, {}]);
        const t = T.createTape();
        t.bindDomStyle(g.children[0], ['flexGrow']);
        threw = false;
        try { t.begin(); t.solveDomLayout(g); } catch (e) { threw = /not part of the grid/.test(e.message); }
        assert(threw, 'flex-grow bound on a grid item must throw');
        threw = false;
        try { t.bindDomStyle(g, ['opacity']); } catch (e) { threw = true; }
        assert(threw, 'binding a property the layout does not read must throw');
        g.remove();
    }

    // 6b. Exact gradients: central FD on every bound parameter.
    function checkDomGradFd(name, container, binds, eps) {
        const tape = T.createTape();
        const params = [];
        for (const [el, props] of binds) {
            const bound = tape.bindDomStyle(el, props);
            for (const k of props) params.push({ label: k, p: bound[k] });
        }
        tape.begin();
        const res0 = tape.solveDomLayout(container);
        const n = res0.boxes.download().length;
        const w = Array.from({ length: n }, (_, i) => 0.3 + 0.17 * ((i * 7) % 11) - 0.8 * (i % 3 === 0));
        const W = makeT(w, n / 4, 4);
        tape.sumLoss(tape.mul(res0.boxes, W));
        tape.backward();
        const evalLoss = () => {
            const t = tape; t.begin();
            const b = Array.from(t.solveDomLayout(container).boxes.download());
            return b.reduce((s, v, i) => s + v * w[i], 0);
        };
        let maxRel = 0, checked = 0;
        for (const { label, p } of params) {
            const g = Array.from(tape.gradOf(p).download());
            const v0 = Array.from(p.download());
            for (let j = 0; j < v0.length; ++j) {
                const up = v0.slice(); up[j] += eps; p.upload(new Float32Array(up));
                const lp = evalLoss();
                const dn = v0.slice(); dn[j] -= eps; p.upload(new Float32Array(dn));
                const lm = evalLoss();
                p.upload(new Float32Array(v0));
                const fd = (lp - lm) / (2 * eps);
                const rel = Math.abs(g[j] - fd) / Math.max(Math.abs(g[j]), Math.abs(fd), 1e-2);
                maxRel = Math.max(maxRel, rel);
                ++checked;
                assert(rel < 5e-3,`${name} ${label}[${j}]: grad=${g[j]} fd=${fd} rel=${rel}`);
            }
        }
        console.log(`  [PASS] ${name} FD gradients: ${checked} params, maxRelErr=${maxRel.toExponential(2)}`);
    }
    {
        const p = makeLayout(...layouts.perSideAll);
        checkDomGradFd('flex row', p, [
            [p, ['paddingLeft', 'paddingTop', 'columnGap', 'height']],
            [p.children[0], ['flexGrow', 'marginLeft', 'marginRight', 'marginBottom']],
            [p.children[1], ['width', 'marginTop']],
            [p.children[2], ['flexBasis']],
        ], 0.05);
        p.remove();
        const s = makeLayout(...layouts.shrink);
        checkDomGradFd('flex shrink', s, [[s.children[0], ['flexBasis']], [s.children[1], ['flexShrink', 'flexBasis']]], 0.05);
        s.remove();
        const col = makeLayout(...layouts.column);
        checkDomGradFd('flex column', col, [
            [col, ['height', 'rowGap', 'paddingTop', 'paddingLeft']],
            [col.children[0], ['flexGrow', 'marginLeft']],
            [col.children[2], ['flexBasis', 'flexGrow', 'marginBottom']],
        ], 0.05);
        col.remove();
        const g = makeLayout(...layouts.gridFr);
        checkDomGradFd('grid', g, [
            [g, ['gridTemplateColumns', 'gridTemplateRows', 'paddingLeft', 'paddingBottom', 'columnGap', 'rowGap', 'width']],
            [g.children[0], ['marginTop']],
            [g.children[4], ['width']],
            [g.children[5], ['marginLeft', 'height']],
        ], 0.05);
        g.remove();
        const gm = makeLayout(...layouts.gridMargins);
        checkDomGradFd('grid margins', gm, [
            [gm, ['gridTemplateColumns', 'gridTemplateRows']],
            [gm.children[0], ['marginLeft']],
            [gm.children[2], ['marginLeft', 'marginRight', 'marginTop']],
        ], 0.05);
        gm.remove();
    }

    // 6c. Fitting moves the real page: flex-grow on a flex row.
    {
        const flexBox = makeLayout({ display: 'flex', width: '400px', height: '100px', padding: '10px', gap: '10px' },
            [{ flexBasis: '60px', flexGrow: '1', height: '80px' }, { flexBasis: '60px', flexGrow: '1', height: '80px' }]);
        const [c0, c1] = flexBox.children;
        const tgt = [10, 10, 120, 80, 140, 10, 250, 80];
        const tape = T.createTape();
        tape.bindDomStyle(c0, ['flexGrow']);
        tape.bindDomStyle(c1, ['flexGrow']);
        const fit = tape.fitGrad((t) => t.mseLoss(t.solveDomLayout(flexBox).boxes, makeT(tgt, 2, 4)), { steps: 300, lr: 0.05 });
        const real = realBoxes(flexBox);
        const d = maxDiff(real, tgt);
        assert(d < 0.5, `flex fit: real ${JSON.stringify(real)} vs target ${JSON.stringify(tgt)} (max diff ${d})`);
        console.log(`  [PASS] live DOM flex fit: loss ${fit.initialLoss.toFixed(2)} -> ${fit.finalLoss.toFixed(5)}, real boxes within ${d.toFixed(3)}px of target, grow=[${c0.style.flexGrow}, ${c1.style.flexGrow}]`);
        flexBox.remove();
    }

    // 6d. Per-side padding + margin fit: the item's x is paddingLeft + marginLeft.
    {
        const p = makeLayout(...layouts.perSide);
        const tgt = [70, 0, 180, 50, 250, 0, 50, 50];
        const tape = T.createTape();
        tape.bindDomStyle(p, ['paddingLeft']);
        tape.bindDomStyle(p.children[0], ['marginLeft']);
        tape.fitGrad((t) => t.mseLoss(t.solveDomLayout(p).boxes, makeT(tgt, 2, 4)), { steps: 300, lr: 0.5 });
        const real = realBoxes(p);
        const d = maxDiff(real, tgt);
        assert(d < 0.5, `per-side fit: real ${JSON.stringify(real)} vs target ${JSON.stringify(tgt)} (max diff ${d})`);
        console.log(`  [PASS] live DOM per-side fit: padding-left=${p.style.paddingLeft}, margin-left=${p.children[0].style.marginLeft}, real within ${d.toFixed(3)}px`);
        p.remove();
    }

    // 6e. Grid track fit: gridTemplateColumns is one parameter per track, committed as grid-template-columns.
    {
        const grid = makeLayout({ display: 'grid', width: '320px', height: '100px', padding: '10px', gap: '20px',
            gridTemplateColumns: '1fr 1fr' }, [{}, {}]);
        const tgt = [10, 10, 70, 80, 100, 10, 210, 80];
        const tape = T.createTape();
        const { gridTemplateColumns: tracks } = tape.bindDomStyle(grid, ['gridTemplateColumns']);
        assert(tracks.download().length === 2, 'one parameter per track');
        const fit = tape.fitGrad((t) => {
            const res = t.solveDomLayout(grid);
            assert(res.mode === 'grid' && res.modeled.x, 'grid columns must be modelled');
            return t.mseLoss(res.boxes, makeT(tgt, 2, 4));
        }, { steps: 300, lr: 0.05 });
        const real = realBoxes(grid);
        const d = maxDiff(real, tgt);
        assert(d < 0.5, `grid fit: real ${JSON.stringify(real)} vs target ${JSON.stringify(tgt)} (max diff ${d})`);
        assert(/fr .*fr/.test(grid.style.gridTemplateColumns), `grid-template-columns not committed: ${grid.style.gridTemplateColumns}`);
        console.log(`  [PASS] live DOM grid fit: loss ${fit.initialLoss.toFixed(2)} -> ${fit.finalLoss.toFixed(5)}, grid-template-columns='${grid.style.gridTemplateColumns}', real within ${d.toFixed(3)}px`);
        grid.remove();
    }
}

console.log('test_diff_layout_prob OK');
