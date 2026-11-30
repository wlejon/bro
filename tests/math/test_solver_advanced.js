// Advanced Solver & Layout Verification (#solver-upgrade):
//   - Custom minimize / maximize objectives on bro.solve / bro.solveWithCert
//   - Weighted MaxSMT (soft constraints) on bro.solveWithCert & bro.layout.solveWithCert
//   - Named UNSAT cores on bro.solveWithCert & bro.layout.solveWithCert
//   - Floating-point ICP (floats: true) SAT & bounded UNSAT
//   - Fixed-size symbolic arrays (arrays: { param: len })
//   - 64-bit / BigInt domains (bitWidth: 64, bigint: true, unsigned: true)
//   - timeoutMs option & bro.solve.toSmt2 export
//   - Async Promise APIs: solveAsync, solveWithCertAsync, solveAllAsync,
//     layout.solveAsync, layout.solveWithCertAsync

assert(typeof bro.solve === 'function', 'bro.solve exists');
assert(typeof bro.solve.toSmt2 === 'function', 'bro.solve.toSmt2 exists');
assert(typeof bro.solveAsync === 'function', 'bro.solveAsync exists');
assert(typeof bro.solveWithCertAsync === 'function', 'bro.solveWithCertAsync exists');
assert(typeof bro.solveAllAsync === 'function', 'bro.solveAllAsync exists');
assert(typeof bro.layout.solveWithCert === 'function', 'bro.layout.solveWithCert exists');
assert(typeof bro.layout.solveAsync === 'function', 'bro.layout.solveAsync exists');
assert(typeof bro.layout.solveWithCertAsync === 'function', 'bro.layout.solveWithCertAsync exists');

// ---- 1. Custom minimize / maximize objectives --------------------------------

{
    const minCert = bro.solveWithCert((x, y) => x >= 2 && y >= 3 && x + y >= 10, {
        bounds: { x: [0, 20], y: [0, 20] },
        minimize: (x, y) => 3 * x + y,
    });
    assert(minCert.sat === true, 'custom minimize is SAT');
    assert(minCert.optimal === true, 'custom minimize reports optimal');
    assert(minCert.objectiveValue === 14,
           'expected min(3x+y)=14 at x=2,y=8; got ' + minCert.objectiveValue);
    assert(minCert.model.x === 2 && minCert.model.y === 8,
           'expected x=2,y=8; got x=' + minCert.model.x + ', y=' + minCert.model.y);

    const maxSol = bro.solve((x, y) => x >= 0 && y >= 0 && x + 2 * y <= 10, {
        bounds: { x: [0, 12], y: [0, 12] },
        maximize: (x, y) => x + 3 * y,
    });
    assert(maxSol !== null, 'custom maximize is SAT');
    // Max of x + 3y subject to x + 2y <= 10, x,y>=0:
    // y=5,x=0 => 15; y=4,x=2 => 14; y=0,x=10 => 10. Optimal is 15 (x=0, y=5).
    assert(maxSol.x === 0 && maxSol.y === 5,
           'expected x=0,y=5 for max(x+3y); got x=' + maxSol.x + ', y=' + maxSol.y);
}

// ---- 2. Weighted MaxSMT soft constraints on bro.solveWithCert ----------------

{
    const cert = bro.solveWithCert((x) => x >= 0 && x <= 10, {
        bounds: { x: [0, 10] },
        soft: [
            { label: 'prefer_eq_3', weight: 5, fn: (x) => x === 3 },
            { label: 'prefer_eq_7', weight: 2, fn: (x) => x === 7 },
            { label: 'prefer_even', weight: 1, fn: (x) => (x & 1) === 0 },
        ],
    });
    assert(cert.sat === true, 'MaxSMT solveWithCert is SAT');
    assert(cert.optimal === true, 'MaxSMT solveWithCert reports optimal');
    // x=3 satisfies weight 5 (violates eq_7 [2] + even [1] = softCost 3), which beats x=7 (cost 6) and even x (cost 7).
    assert(cert.model.x === 3, 'expected MaxSMT x=3; got ' + cert.model.x);
    assert(cert.softCost === 3, 'expected softCost=3; got ' + cert.softCost);
    assert(Array.isArray(cert.satisfiedSoft) && cert.satisfiedSoft.includes('prefer_eq_3'),
           'prefer_eq_3 satisfied');
    assert(Array.isArray(cert.violatedSoft) && cert.violatedSoft.includes('prefer_eq_7') &&
           cert.violatedSoft.includes('prefer_even'),
           'prefer_eq_7 and prefer_even violated');
}

// ---- 3. Named UNSAT cores on bro.solveWithCert -------------------------------

{
    const cert = bro.solveWithCert((x) => x >= 0 && x <= 100, {
        bounds: { x: [0, 100] },
        constraints: [
            { label: 'at_least_10', fn: (x) => x >= 10 },
            { label: 'at_most_5', fn: (x) => x <= 5 },
            { label: 'is_even', fn: (x) => (x & 1) === 0 },
        ],
    });
    assert(cert.unsat === true && cert.status === 'unsat', 'contradictory constraints are UNSAT');
    assert(Array.isArray(cert.unsatCore) && cert.unsatCore.length >= 2,
           'unsatCore non-empty: ' + JSON.stringify(cert.unsatCore));
    assert(cert.unsatCore.includes('at_least_10') && cert.unsatCore.includes('at_most_5'),
           'unsatCore isolates conflicting bounds: ' + JSON.stringify(cert.unsatCore));
    assert(!cert.unsatCore.includes('is_even'),
           'minimal core excludes irrelevant constraint is_even: ' + JSON.stringify(cert.unsatCore));
}

// ---- 4. Floating-point ICP (floats: true) ------------------------------------

{
    const satSol = bro.solve((x, y) => x * x + y * y === 2.25 && x > 0.5 && y === 0, {
        floats: true,
        bounds: { x: [0, 4], y: [-1, 1] },
    });
    assert(satSol !== null, 'float ICP finds solution for x^2 + y^2 === 2.25');
    assert(Math.abs(satSol.x - 1.5) < 1e-4 && Math.abs(satSol.y) < 1e-4,
           'expected x~1.5, y~0; got ' + JSON.stringify(satSol));

    const unsatCert = bro.solveWithCert((x) => x * x + 1 === 0, {
        floats: true,
        bounds: { x: [-10, 10] },
    });
    assert(unsatCert.unsat === true, 'float ICP proves x^2 + 1 === 0 UNSAT on [-10, 10]');
}

// ---- 5. Fixed-size symbolic arrays ------------------------------------------

{
    const arrSol = bro.solve(
        (a) => a[0] + a[1] + a[2] + a[3] === 10 && a[0] >= 1 && a[0] < a[1] && a[1] < a[2] && a[2] < a[3],
        {
            arrays: { a: 4 },
            min: 0,
            max: 10,
        }
    );
    assert(arrSol !== null, 'fixed symbolic array solve is SAT');
    assert(Array.isArray(arrSol.a) && arrSol.a.length === 4,
           'solution contains length-4 array: ' + JSON.stringify(arrSol));
    const s = arrSol.a[0] + arrSol.a[1] + arrSol.a[2] + arrSol.a[3];
    assert(s === 10 && arrSol.a[0] < arrSol.a[1] && arrSol.a[1] < arrSol.a[2] && arrSol.a[2] < arrSol.a[3],
           'array solution satisfies strictly increasing sum=10: ' + JSON.stringify(arrSol.a));
}

// ---- 6. 64-bit / BigInt domains ----------------------------------------------

{
    const sol64 = bro.solve((x) => x, {
        bitWidth: 64,
        unsigned: true,
        bigint: true,
        target: (1n << 50n) + 77n,
        bounds: { x: [1n << 50n, (1n << 50n) + 100n] },
    });
    assert(sol64 !== null, '64-bit BigInt identity/target solve is SAT');
    assert(typeof sol64.x === 'bigint' && sol64.x === (1n << 50n) + 77n,
           'expected exact 64-bit BigInt value; got ' + sol64.x);

    const sol48 = bro.solve((x, y) => x >= 4294967296 && x <= 4294967400 && y === 17 && x > y, {
        bitWidth: 48,
        unsigned: true,
        bigint: true,
        bounds: { x: [4294967296n, 4294967400n], y: [10n, 20n] },
    });
    assert(sol48 !== null && typeof sol48.x === 'bigint' && sol48.x >= 4294967296n && sol48.y === 17n,
           '48-bit unsigned BigInt domain solve works cleanly');
}

// ---- 7. bro.solve.toSmt2 & timeoutMs -----------------------------------------

{
    const smt2 = bro.solve.toSmt2((x, y) => x + y === 42 && x > y, {
        bounds: { x: [0, 50], y: [0, 50] },
    });
    assert(typeof smt2 === 'string' && smt2.includes('(declare-fun') &&
           smt2.includes('(assert') && smt2.includes('(check-sat)'),
           'toSmt2 returns valid SMT-LIB2 script');

    const ok = bro.solve((x) => x * 3 === 21, { min: 0, max: 20, timeoutMs: 2000 });
    assert(ok !== null && ok.x === 7, 'timeoutMs option works cleanly');
}

// ---- 8. bro.layout.solveWithCert (MaxSMT, optimize, unsatCore) --------------

{
    const layoutCert = bro.layout.solveWithCert({
        container: { width: 400, height: 200 },
        boxes: {
            left: {},
            right: {},
        },
        constraints: [
            'left.x == 0',
            'left.y == 0',
            'right.y == 0',
            'left.width >= 100',
            'right.width >= 100',
            'left.width + right.width <= 400',
            'right.x == left.width',
            'left.height == 200',
            'right.height == 200',
        ],
        soft: [
            { label: 'prefer_left_300', weight: 4, expr: 'left.width == 300' },
            { label: 'prefer_equal', weight: 1, expr: 'left.width == right.width' },
        ],
    });
    assert(layoutCert.sat === true, 'layout.solveWithCert MaxSMT is SAT');
    assert(layoutCert.optimal === true, 'layout.solveWithCert MaxSMT is optimal');
    assert(layoutCert.boxes && layoutCert.left && layoutCert.left.width === 300 &&
           layoutCert.boxes.left.width === 300,
           'expected left.width=300; got ' + JSON.stringify(layoutCert.boxes));
    assert(layoutCert.softCost === 1, 'expected layout softCost=1; got ' + layoutCert.softCost);
    assert(layoutCert.satisfiedSoft.includes('prefer_left_300'), 'prefer_left_300 satisfied');
    assert(layoutCert.violatedSoft.includes('prefer_equal'), 'prefer_equal violated');

    const optCert = bro.layout.solveWithCert({
        container: { width: 300, height: 100 },
        boxes: { a: {} },
        constraints: ['a.x == 0', 'a.y == 0', 'a.height == 100', 'a.width >= 40', 'a.width <= 260'],
        maximize: 'a.width',
    });
    assert(optCert.sat === true && optCert.optimal === true && optCert.objectiveValue === 260,
           'layout.solveWithCert maximize a.width === 260; got ' + JSON.stringify(optCert));

    const unsatLayout = bro.layout.solveWithCert({
        container: { width: 200, height: 100 },
        boxes: { b: {} },
        constraints: [
            'b.width >= 150',
            'b.width <= 100',
            'b.height == 50',
        ],
    });
    assert(unsatLayout.unsat === true && unsatLayout.status === 'unsat',
           'unsat layout reports unsat status');
    assert(unsatLayout.boxes === null && unsatLayout.vars === null,
           'unsat layout sets boxes/vars to null');
    assert(Array.isArray(unsatLayout.unsatCore) && unsatLayout.unsatCore.length >= 2,
           'unsat layout reports unsatCore: ' + JSON.stringify(unsatLayout.unsatCore));
}

// ---- 9. Non-blocking *Async Promise APIs -------------------------------------

{
    const [s1, cert1, all1, l1, lcert1] = await Promise.all([
        bro.solveAsync((x, y) => x + y === 9 && x - y === 3, { min: 0, max: 20 }),
        bro.solveWithCertAsync((a) => a >= 4 && a <= 8, { bounds: { a: [0, 10] }, minimize: (a) => a * 2 }),
        bro.solveAllAsync((k) => k >= 1 && k <= 3, { min: 0, max: 5 }),
        bro.layout.solveAsync({
            container: { width: 100, height: 100 },
            boxes: { box: {} },
            constraints: ['box.x == 10', 'box.y == 20', 'box.width == 30', 'box.height == 40'],
        }),
        bro.layout.solveWithCertAsync({
            container: { width: 100, height: 100 },
            boxes: { box: {} },
            constraints: ['box.width >= 60', 'box.width <= 40'],
        }),
    ]);

    assert(s1 !== null && s1.x === 6 && s1.y === 3, 'solveAsync works');
    assert(cert1.sat === true && cert1.objectiveValue === 8 && cert1.model.a === 4,
           'solveWithCertAsync works');
    assert(Array.isArray(all1) && all1.length === 3, 'solveAllAsync works');
    assert(l1 !== null && l1.boxes.box.x === 10 && l1.boxes.box.width === 30,
           'layout.solveAsync works');
    assert(lcert1.unsat === true && Array.isArray(lcert1.unsatCore) && lcert1.unsatCore.length === 2,
           'layout.solveWithCertAsync unsatCore works');
}
