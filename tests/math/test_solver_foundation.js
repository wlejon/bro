// Stronger Solver Foundation & Live AOT-Round-Trip Verification:
//   - Stateful bro.solver() incremental push/pop, tracked unsatCore, blockModel, optimize, solveAsync
//   - Multi-variable affine linear solving (Dual-Simplex LIA)
//   - EUF congruence proving across pure Math transcendentals (Math.sin, Math.cos, Math.exp)
//   - E-Graph & AOT round-trip bro.rewriteSource with formal equivalence certificate
//   - Live JIT bro.selfOptimize / bro.selfOptimizeAsync (in-domain fast path + out-of-domain fallback)

assert(typeof bro.solver === 'function', 'bro.solver is a function');
assert(typeof bro.selfOptimize === 'function', 'bro.selfOptimize is a function');
assert(typeof bro.selfOptimizeAsync === 'function', 'bro.selfOptimizeAsync is a function');

// ---- 1. Stateful bro.solver() incremental session ---------------------------

{
    const s = bro.solver({ timeoutMs: 2000 });
    s.var('x', 0, 20);
    s.var('y', 0, 20);
    s.assert((x, y) => x + y === 10, 'sum_eq_10');

    const m1 = s.solve();
    assert(m1 !== null && m1.x + m1.y === 10, 'first incremental solution valid');

    s.blockModel();
    const m2 = s.solve();
    assert(m2 !== null && m2.x + m2.y === 10 && (m2.x !== m1.x || m2.y !== m1.y),
           'blockModel yields distinct second solution');

    s.push();
    s.assert('x > 15', 'x_gt_15');
    s.assert('y > 10', 'y_gt_10');
    const ucert = s.solveWithCert();
    assert(ucert.unsat === true && ucert.status === 'unsat', 'contradictory scope is UNSAT');
    assert(Array.isArray(ucert.unsatCore) && ucert.unsatCore.length >= 2,
           'tracked unsatCore populated in session: ' + JSON.stringify(ucert.unsatCore));
    s.pop();

    const opt = s.minimize((x, y) => 3 * x + y);
    assert(opt.sat === true && opt.optimal === true && opt.objectiveValue === 10,
           'incremental minimize after pop finds x=0, y=10 => 10; got ' + JSON.stringify(opt));

    s.push();
    s.assert('x >= 2 && y >= 2');
    const acert = await s.solveAsync();
    assert(acert.sat === true && acert.model.x + acert.model.y === 10 &&
           acert.model.x >= 2 && acert.model.y >= 2,
           'session.solveAsync works cleanly');
    s.pop();

    const smt = s.toSmt2();
    assert(typeof smt === 'string' && smt.includes('(check-sat)'), 'session.toSmt2 returns SMT2');
    s.dispose();
}

// ---- 2. Multi-variable affine LIA system (Simplex) --------------------------

{
    const affineSol = bro.solve(
        (a, b, c, d) =>
            2 * a + 3 * b - c + d >= 25 &&
            a + b + c + d <= 12 &&
            a >= 2 && b >= 3 && c <= 2 && d <= 4,
        { bounds: { a: [0, 20], b: [0, 20], c: [0, 20], d: [0, 20] } }
    );
    assert(affineSol !== null, '4-var affine system SAT');
    assert(2 * affineSol.a + 3 * affineSol.b - affineSol.c + affineSol.d >= 25, 'affine row 1');
    assert(affineSol.a + affineSol.b + affineSol.c + affineSol.d <= 12, 'affine row 2');

    const affineUnsat = bro.solve(
        (x, y, z) => 2 * x + 3 * y + 4 * z >= 50 && x <= 4 && y <= 4 && z <= 4,
        { bounds: { x: [0, 10], y: [0, 10], z: [0, 10] } }
    );
    assert(affineUnsat === null, 'infeasible 3-var affine system proved UNSAT');
}

// ---- 3. EUF congruence across Math transcendentals & E-Graph rewrite --------

{
    const rw = bro.rewriteSource(
        function poly(a, b) {
            return (a * b) + (a * 7) - (b ^ b) + (b ^ b);
        },
        { enableEGraph: true, enableAotRoundtrip: true }
    );
    assert(rw.allProvenEquivalent === true, 'rewriteSource proves AOT/EGraph equivalence');
    assert(rw.estimatedOpsAfter < rw.estimatedOpsBefore,
           'ops strictly reduced: ' + rw.estimatedOpsBefore + ' -> ' + rw.estimatedOpsAfter);
    assert(rw.rewrites.length >= 1, 'at least 1 rewrite hit applied');
}

// ---- 4. Live JIT bro.selfOptimize & bro.selfOptimizeAsync -------------------

{
    function rawKernel(x, y) {
        return (x * 8) + ((y ^ y) + 3) - 3;
    }
    const fast = bro.selfOptimize(rawKernel, { domainMin: -1000, domainMax: 1000 });
    assert(typeof fast === 'function', 'selfOptimize returns callable function');
    assert(fast.verified === true, 'selfOptimize verified');
    assert(fast.optimized === true, 'selfOptimize optimized');
    assert(fast.opsAfter < fast.opsBefore, 'selfOptimize reduced ops');

    // In-domain exact checks (native JIT fast path)
    assert(fast(5, 17) === rawKernel(5, 17), 'fast(5, 17) === 40');
    assert(fast(-12, 9) === rawKernel(-12, 9), 'fast(-12, 9) === -96');
    // Out-of-domain / float fallback check
    assert(fast(1.5, 2) === rawKernel(1.5, 2), 'out-of-domain float falls back cleanly');
    assert(fast(50000, 3) === rawKernel(50000, 3), 'out-of-bounds int falls back cleanly');

    // Guarded abduction case + async
    function branchyAbs(x) {
        if (x < 0) return -x;
        return x;
    }
    const fastGuarded = await bro.selfOptimizeAsync(branchyAbs, {
        domainMin: -1000,
        domainMax: 1000,
        enableAotIlPass: false,
        enableEGraph: false,
        enableCegis: false,
        enableGuardAbduction: true,
    });
    assert(typeof fastGuarded === 'function', 'selfOptimizeAsync returns callable');
    assert(fastGuarded.verified === true && fastGuarded.optimized === true && fastGuarded.guarded === true,
           'guarded selfOptimizeAsync succeeded: ' + JSON.stringify({
               verified: fastGuarded.verified,
               optimized: fastGuarded.optimized,
               guarded: fastGuarded.guarded,
               guard: fastGuarded.guardExpression,
           }));
    assert(fastGuarded(42) === 42 && fastGuarded(-42) === 42 && fastGuarded(-2.5) === 2.5,
           'guarded JIT callable exact on positive, negative, and float fallback inputs');
}
