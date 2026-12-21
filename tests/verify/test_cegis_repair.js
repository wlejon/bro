// Test: CEGIS (Counterexample-Guided Inductive Synthesis) Proof-Guided Repair
// 1. `.bk` kernel `@knob` CEGIS repair (`mod.repairKnobs`) backed by Brass MIR value
//    prover + Brass AD `compile_knob_grads`:
//    a) Division-by-zero hazard repair (`1.0 / (x + denomShift)`)
//    b) `sqrt` negative-domain hazard repair (`sqrt(x + shift)`)
//    c) Output-range certification (`outputBounds: { return: [0, 1] }`) with minimal drift
// 2. Live CSS DOM CEGIS layout repair (`bro.verify.repairLayout(..., { mode: 'cegis' })`):
//    a) Overflowing flex container with coupled gap + padding + min-width
//    b) Overflowing CSS Grid with fixed px + fr tracks -> proven across [340, 1280]

// ---------------------------------------------------------------------------
// 1a. Kernel CEGIS: div-by-zero hazard -> PROVEN
// ---------------------------------------------------------------------------
{
    const src = `
        @knob const denomShift: f32 = 0.2;
        pub fn invShifted(x: f32) -> f32 {
            return 1.0 / (x + denomShift);
        }
    `;
    const mod = bro.kernel.compile(src, { compileAllFunctions: true, runtimeKnobs: true });
    const before = mod.fn('invShifted').prove({ bounds: { x: [-1.0, 1.0] } });
    assert(before.counterexamples > 0, 'expected div-by-zero counterexample before repair');

    const res = mod.repairKnobs('invShifted', {
        bounds: { x: [-1.0, 1.0] },
        knobBounds: { denomShift: [0.0, 4.0] },
        margin: 0.15,
        lr: 0.15,
    });
    assert(res.proven === true, `invShifted CEGIS failed: ${res.diagnostic} (knobs=${JSON.stringify(res.knobs)})`);
    assert(res.counterexamplesSeen >= 1, 'expected at least 1 CEGIS counterexample');
    assert(res.knobs.denomShift > 1.0, `expected denomShift > 1.0, got ${res.knobs.denomShift}`);
    assert(res.proof.counterexamples === 0 && res.proof.unknown === 0, 'final proof must have 0 counterexamples/unknown');

    // Verify live runtime knob was updated automatically and live prove() passes too
    const after = mod.fn('invShifted').prove({ bounds: { x: [-1.0, 1.0] } });
    assert(after.counterexamples === 0 && after.unknown === 0, 'live runtime knob proof failed');
}

// ---------------------------------------------------------------------------
// 1b. Kernel CEGIS: sqrt negative domain hazard -> PROVEN
// ---------------------------------------------------------------------------
{
    const src = `
        @knob const shift: f32 = 0.1;
        pub fn safeSqrt(x: f32) -> f32 {
            return sqrt(x + shift);
        }
    `;
    const mod = bro.kernel.compile(src, { compileAllFunctions: true, runtimeKnobs: true });
    const before = mod.fn('safeSqrt').prove({ bounds: { x: [-0.5, 1.0] } });
    assert(before.counterexamples > 0, 'expected sqrt domain counterexample before repair');

    const res = mod.repairKnobs('safeSqrt', {
        bounds: { x: [-0.5, 1.0] },
        knobBounds: { shift: [0.0, 2.0] },
        margin: 0.05,
        lr: 0.1,
    });
    assert(res.proven === true, `safeSqrt CEGIS failed: ${res.diagnostic}`);
    assert(res.knobs.shift >= 0.5, `expected shift >= 0.5, got ${res.knobs.shift}`);
    assert(res.proof.counterexamples === 0 && res.proof.unknown === 0, 'safeSqrt proof must be clean');
}

// ---------------------------------------------------------------------------
// 1c. Kernel CEGIS: certified output bounds via Brass AD (`outputBounds`)
// ---------------------------------------------------------------------------
{
    const src = `
        @knob const scale: f32 = 0.85;
        @knob const bias: f32 = 0.25;
        pub fn affine(x: f32) -> f32 {
            return scale * x + bias;
        }
    `;
    const mod = bro.kernel.compile(src, { compileAllFunctions: true, runtimeKnobs: true });
    const before = mod.fn('affine').prove({ bounds: { x: [0.0, 2.0] } });
    assert(before.outputs[0].hi > 1.0, 'expected output > 1.0 before repair');

    const res = mod.repairKnobs('affine', {
        bounds: { x: [0.0, 2.0] },
        knobBounds: { scale: [0.0, 2.0], bias: [-1.0, 1.0] },
        outputBounds: { return: [0.0, 1.0] },
        margin: 0.02,
        lr: 0.08,
        regularization: 0.01,
    });
    assert(res.proven === true, `affine outputBounds CEGIS failed: ${res.diagnostic}`);
    const out = res.proof.outputs.find(o => o.name === 'return');
    assert(out && !out.mayBeNaN && out.lo >= 0.0 && out.hi <= 1.0,
        `expected certified output in [0,1], got [${out?.lo}, ${out?.hi}]`);
}

// ---------------------------------------------------------------------------
// 1d. Kernel CEGIS: coupled div-zero + outputBounds simultaneously
// ---------------------------------------------------------------------------
{
    const src = `
        @knob const gain: f32 = 1.5;
        @knob const shift: f32 = 0.2;
        pub fn boundedInv(x: f32) -> f32 {
            return gain / (x + shift);
        }
    `;
    const mod = bro.kernel.compile(src, { compileAllFunctions: true, runtimeKnobs: true });
    const res = mod.repairKnobs('boundedInv', {
        bounds: { x: [-1.0, 1.0] },
        knobBounds: { gain: [0.1, 2.0], shift: [0.0, 4.0] },
        outputBounds: { return: [0.0, 1.0] },
        margin: 0.05,
        lr: 0.12,
    });
    assert(res.proven === true, `coupled boundedInv CEGIS failed: ${res.diagnostic} (${JSON.stringify(res.knobs)})`);
    const out = res.proof.outputs.find(o => o.name === 'return');
    assert(out && !out.mayBeNaN && out.lo >= 0.0 && out.hi <= 1.0,
        `coupled boundedInv output out of [0,1]: ${JSON.stringify(out)}`);
    for (let x = -1.0; x <= 1.0001; x += 0.25) {
        const y = mod.fn('boundedInv').eval(Math.min(1.0, x));
        assert(Number.isFinite(y) && y >= -1e-5 && y <= 1.0 + 1e-5, `live eval out of [0,1] at x=${x}: y=${y}`);
    }
}

// ---------------------------------------------------------------------------
// 1e. Kernel CEGIS: apply:false and infeasible knobBounds leave live knobs untouched
// ---------------------------------------------------------------------------
{
    const src = `
        @knob const denomShift: f32 = 0.2;
        pub fn invDry(x: f32) -> f32 {
            return 1.0 / (x + denomShift);
        }
    `;
    const mod = bro.kernel.compile(src, { compileAllFunctions: true, runtimeKnobs: true });
    const dry = mod.repairKnobs('invDry', {
        bounds: { x: [-1.0, 1.0] },
        knobBounds: { denomShift: [0.0, 4.0] },
        margin: 0.15,
        lr: 0.15,
        apply: false,
    });
    assert(dry.proven === true, 'apply:false repair should still prove a valid knob');
    const stillBad = mod.fn('invDry').prove({ bounds: { x: [-1.0, 1.0] } });
    assert(stillBad.counterexamples > 0, 'apply:false must NOT mutate live runtime knobs');

    // Infeasible knobBounds: denomShift <= 0.5 cannot eliminate pole on x in [-1, 1]
    const infeas = mod.repairKnobs('invDry', {
        bounds: { x: [-1.0, 1.0] },
        knobBounds: { denomShift: [0.0, 0.5] },
        maxIters: 3,
        lr: 0.1,
    });
    assert(infeas.proven === false && infeas.ok === false, 'infeasible knobBounds must return proven=false');
    const liveVal = mod.fn('invDry').eval(0.8);
    assert(Math.abs(liveVal - 1.0) < 1e-4, `infeasible repair mutated live knob (invDry(0.8)=${liveVal}, expected 1.0)`);
}

// ---------------------------------------------------------------------------
// 2. Live DOM CEGIS Layout Repair (`bro.verify.repairLayout(..., { mode: 'cegis' })`)
// ---------------------------------------------------------------------------
{
    const host = document.createElement('div');
    host.id = 'cegis-flex-root';
    host.style.cssText = 'display:flex; width:400px; padding:20px; column-gap:24px; box-sizing:border-box;';
    for (let i = 0; i < 3; ++i) {
        const item = document.createElement('div');
        item.id = `cf-item-${i}`;
        item.style.cssText = 'flex-basis:160px; flex-shrink:0; min-width:150px; height:40px; box-sizing:border-box;';
        host.appendChild(item);
    }
    document.body.appendChild(host);

    const proveOpts = { widthRange: [340, 1200], fontScaleRange: [1.0, 1.0], checkMedia: false, minItemWidth: 90 };
    const pre = bro.verify.proveLayout(host, proveOpts);
    assert(pre.proven === false && pre.violations.length > 0, 'flex layout should overflow before CEGIS');

    const rep = bro.verify.repairLayout(host, { ...proveOpts, mode: 'cegis', fidelityWeight: 0.05 });
    assert(rep.proven === true && rep.ok === true, `CEGIS flex repair failed: ${JSON.stringify(rep)}`);
    assert(rep.mode === 'cegis' && rep.counterexamplesSeen >= 1, 'expected CEGIS witness capture');
    assert(rep.edits.length > 0, 'expected minimal inline CSS edits');

    const post = bro.verify.proveLayout(host, proveOpts);
    assert(post.proven === true && post.violations.length === 0, 're-proof after CEGIS flex repair must pass');

    // Live-DOM differential check across sampled widths in [340, 1200]
    for (const w of [340, 400, 600, 900, 1200]) {
        host.style.width = `${w}px`;
        flush();
        const cr = host.getBoundingClientRect();
        for (let i = 0; i < host.children.length; ++i) {
            const ir = host.children[i].getBoundingClientRect();
            assert(ir.right <= cr.right + 1.0, `live flex overflow at W=${w}: child[${i}].right=${ir.right} > container.right=${cr.right}`);
            assert(ir.width >= 90 - 1.0, `live flex minItemWidth violation at W=${w}: child[${i}].width=${ir.width}`);
        }
    }
    host.remove();
}

{
    const grid = document.createElement('div');
    grid.id = 'cegis-grid-root';
    grid.style.cssText = 'display:grid; grid-template-columns: 180px 180px 1fr; column-gap:16px; padding:12px; width:420px; box-sizing:border-box;';
    for (let i = 0; i < 3; ++i) {
        const c = document.createElement('div');
        c.id = `cg-cell-${i}`;
        c.style.cssText = 'height:32px; box-sizing:border-box;';
        grid.appendChild(c);
    }
    document.body.appendChild(grid);

    const proveOpts = { widthRange: [340, 1200], fontScaleRange: [1.0, 1.0], checkMedia: false, minItemWidth: 80 };
    const pre = bro.verify.proveLayout(grid, proveOpts);
    assert(pre.proven === false, 'grid layout should fail at 340px before CEGIS');

    const rep = bro.verify.repairLayout(grid, { ...proveOpts, mode: 'cegis' });
    assert(rep.proven === true && rep.ok === true && rep.status === 'PROVEN', `CEGIS grid repair failed: ${JSON.stringify(rep)}`);
    const post = bro.verify.proveLayout(grid, proveOpts);
    assert(post.proven === true && post.violations.length === 0, 're-proof after CEGIS grid repair must pass');

    for (const w of [340, 420, 720, 1200]) {
        grid.style.width = `${w}px`;
        flush();
        const cr = grid.getBoundingClientRect();
        for (let i = 0; i < grid.children.length; ++i) {
            const ir = grid.children[i].getBoundingClientRect();
            assert(ir.right <= cr.right + 1.0, `live grid overflow at W=${w}: child[${i}].right=${ir.right} > container.right=${cr.right}`);
            assert(ir.width >= 80 - 1.0, `live grid minItemWidth violation at W=${w}: child[${i}].width=${ir.width}`);
        }
    }
    grid.remove();
}

// ---------------------------------------------------------------------------
// 2c. UNSUPPORTED layout must report UNSUPPORTED and NEVER mutate inline styles
// ---------------------------------------------------------------------------
{
    const unsup = document.createElement('div');
    unsup.id = 'cegis-unsup-root';
    unsup.style.cssText = 'display:flex; width:400px; padding-left:5%; padding-right:5%; box-sizing:border-box;';
    for (let i = 0; i < 2; ++i) {
        const ch = document.createElement('div');
        ch.style.cssText = 'flex-basis:150px; height:30px;';
        unsup.appendChild(ch);
    }
    document.body.appendChild(unsup);
    const styleBefore = unsup.style.cssText;
    const rep = bro.verify.repairLayout(unsup, { widthRange: [340, 1200], fontScaleRange: [1.0, 1.0], checkMedia: false, mode: 'cegis' });
    assert(rep.status === 'UNSUPPORTED' && rep.proven === false && rep.edits.length === 0,
        `expected UNSUPPORTED with 0 edits, got ${JSON.stringify({ status: rep.status, proven: rep.proven, edits: rep.edits.length })}`);
    assert(unsup.style.cssText === styleBefore, 'UNSUPPORTED repairLayout mutated inline styles');
    unsup.remove();
}

// ---------------------------------------------------------------------------
// 2d. flex-direction: column CEGIS layout repair + live verification
// ---------------------------------------------------------------------------
{
    const col = document.createElement('div');
    col.id = 'cegis-col-root';
    col.style.cssText = 'display:flex; flex-direction:column; width:400px; padding:16px; box-sizing:border-box;';
    for (let i = 0; i < 2; ++i) {
        const ch = document.createElement('div');
        ch.id = `cc-item-${i}`;
        ch.style.cssText = 'width:380px; min-width:340px; height:28px; box-sizing:border-box;';
        col.appendChild(ch);
    }
    document.body.appendChild(col);

    const proveOpts = { widthRange: [300, 1000], fontScaleRange: [1.0, 1.0], checkMedia: false, minItemWidth: 100 };
    const pre = bro.verify.proveLayout(col, proveOpts);
    assert(pre.status === 'COUNTEREXAMPLE' && pre.violations.length > 0, `column layout should overflow before CEGIS: ${JSON.stringify(pre)}`);

    const rep = bro.verify.repairLayout(col, { ...proveOpts, mode: 'cegis', fidelityWeight: 0.05 });
    assert(rep.proven === true && rep.ok === true && rep.status === 'PROVEN', `CEGIS column repair failed: ${JSON.stringify(rep)}`);

    const post = bro.verify.proveLayout(col, proveOpts);
    assert(post.proven === true && post.violations.length === 0, 're-proof after CEGIS column repair must pass');

    for (const w of [300, 360, 640, 1000]) {
        col.style.width = `${w}px`;
        flush();
        const cr = col.getBoundingClientRect();
        for (let i = 0; i < col.children.length; ++i) {
            const ir = col.children[i].getBoundingClientRect();
            assert(ir.right <= cr.right + 1.0, `live column overflow at W=${w}: child[${i}].right=${ir.right} > container.right=${cr.right}`);
            assert(ir.width >= 100 - 1.0, `live column minItemWidth violation at W=${w}: child[${i}].width=${ir.width}`);
        }
    }
    col.remove();

    // [M2] content-box CEGIS repair must subtract pbX when writing CSS width (no over-shrinking).
    const cbCol = document.createElement('div');
    cbCol.style.cssText = 'display:flex; flex-direction:column; width:400px; box-sizing:border-box;';
    const cbItem = document.createElement('div');
    cbItem.style.cssText = 'width:360px; padding:0 30px; height:24px; box-sizing:content-box;';
    cbCol.appendChild(cbItem);
    document.body.appendChild(cbCol);
    const repCb = bro.verify.repairLayout(cbCol, { widthRange: [320, 800], checkMedia: false, mode: 'cegis' });
    assert(repCb.proven === true && repCb.status === 'PROVEN', `content-box CEGIS failed: ${JSON.stringify(repCb)}`);
    cbCol.style.width = '320px';
    flush();
    const cbW = cbItem.getBoundingClientRect().width;
    assert(cbW <= 320.5 && cbW >= 295, `content-box item border-box width should be ~319px (not over-shrunk), got ${cbW}`);
    cbCol.remove();
}

console.log('PASS test_cegis_repair: kernel(div-zero, sqrt, outputBounds, coupled, dry/infeas) + DOM(flex+grid+column live-verified, unsupported non-mutating) all PASS');
