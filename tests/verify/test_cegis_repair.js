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
    assert(rep.proven === true && rep.ok === true, `CEGIS grid repair failed: ${JSON.stringify(rep)}`);
    const post = bro.verify.proveLayout(grid, proveOpts);
    assert(post.proven === true && post.violations.length === 0, 're-proof after CEGIS grid repair must pass');
    grid.remove();
}

console.log('PASS test_cegis_repair: kernel(div-zero, sqrt, outputBounds) + DOM(flex, grid) all PROVEN');
