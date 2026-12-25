// bro.linalg on sparse matrices: factorisations against dense ones, iterations
// against factorisations, eigenvalues against the ones of a square drum.

const L = bro.linalg;
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
let seed = 5;
const random = () => (seed = (seed * 48271) % 2147483647) / 2147483647 - 0.5;
const fails = (f, kind, what) => {
    let got = null;
    try { f(); } catch (e) { got = e; }
    assert(got && got.kind === kind, `${what}: expected kind '${kind}', got ${got ? `${got.kind}: ${got.message}` : 'an answer'}`);
};
const most = (a, b) => a.reduce((s, v, i) => Math.max(s, Math.abs(v - b[i])), 0);

// Five points on a w by h grid; `wind` makes it unsymmetric.
function grid(w, h, wind) {
    const i = [], j = [], x = [], put = (a, b, v) => { i.push(a), j.push(b), x.push(v); };
    for (let y = 0; y < h; y++) {
        for (let c = 0; c < w; c++) {
            const k = y * w + c;
            put(k, k, 4);
            if (c) put(k, k - 1, -1 - wind), put(k - 1, k, -1 + wind);
            if (y) put(k, k - w, -1), put(k - w, k, -1);
        }
    }
    return L.sparse(w * h, w * h, i, j, x);
}
// Entries anywhere, with a diagonal that is no pivot.
function scattered(n, each) {
    const i = [], j = [], x = [];
    for (let c = 0; c < n; c++) {
        i.push((c + 1) % n), j.push(c), x.push(2 + random());
        for (let k = 0; k < each; k++) i.push(Math.floor((random() + 0.5) * n) % n), j.push(c), x.push(random());
    }
    return L.sparse(n, n, i, j, x);
}

// The matrix itself.
const s = L.sparse(3, 2, [2, 0, 2, 1], [0, 0, 0, 1], [1, 5, 2, 7]);
assert(s.entries === 3 && s.at(2, 0) === 3 && s.at(0, 0) === 5 && s.at(1, 1) === 7 && s.at(0, 1) === 0, 'entries of one place are added up');
assert(s.p.join() === '0,2,3' && s.i.join() === '0,2,1', 'rows rise in each column');
assert(s.transpose().toDense().toRows().join('|') === '5,0,3|0,7,0', 'transpose');
assert(s.multiply([1, 2]).join() === '5,14,3', 'times a vector');
assert(L.multiply(s, [1, 1, 1], { transposeA: true }).join() === '8,7', 'transposed, times a vector');
const byRows = L.multiply({ rows: 2, cols: 2, p: new Int32Array([0, 2, 3]), i: new Int32Array([0, 1, 1]), x: new Float64Array([1, 2, 3]), byRows: true }, [1, 1]);
assert(byRows.join() === '3,3', `by rows: ${byRows.join()}`);
const a = scattered(60, 3), b = scattered(60, 3), dense = L.multiply(a.toDense(), b.toDense());
assert(most(L.multiply(a, b).toDense().data, dense.data) < 1e-13, 'sparse times sparse');
assert(most(L.multiply(a, b.toDense()).data, dense.data) < 1e-13, 'sparse times dense');
assert(most(L.multiply(a.toDense(), b).data, dense.data) < 1e-13, 'dense times sparse');
assert(most(a.add(b, -2).toDense().data, L.add(a.toDense(), b.toDense(), -2).data) < 1e-15, 'a sum');
fails(() => L.multiply(new L.Sparse(2, 2, [0, 1, 2], [0, 9], [1, 1]), [1, 1]), 'input', 'an entry outside the matrix');
fails(() => L.multiply(new L.Sparse(2, 2, [0, 5, 2], [0, 1], [1, 1]), [1, 1]), 'input', 'p that falls');

// Cholesky, from tiny to supernodes of some size.
for (const [w, h] of [[1, 1], [2, 1], [5, 4], [30, 30], [90, 70]]) {
    const m = grid(w, h, 0), x = Float64Array.from({ length: w * h }, random), f = L.factor(m), r = f.solve(m.multiply(x));
    assert(f.method === 'cholesky', `grid ${w}x${h} by ${f.method}`);
    assert(r.trust.ok && most(r.x, x) < 1e-11, `grid ${w}x${h}: off by ${most(r.x, x)}, ${JSON.stringify(r.trust)}`);
    if (w * h <= 900) near(f.logDeterminant, L.factor(m.toDense()).logDeterminant, 1e-8, `grid ${w}x${h}: determinant`);
}
const big = grid(90, 70, 0), chol = L.factor(big);
assert(chol.entries < 6300 * 60, `the order leaves ${chol.entries} entries in the factor`);
const heavier = L.add(big, L.sparse(6300, 6300,Array.from({ length: 6300 }, (_, k) => k), Array.from({ length: 6300 }, (_, k) => k), new Float64Array(6300).fill(1)));
assert(chol.refactor(heavier) === chol, 'refactor gives the factor');
const ones = new Float64Array(6300).fill(1);
assert(most(heavier.multiply(chol.solve(ones).x), ones) < 1e-12, 'refactored, it solves the new system');
fails(() => chol.refactor(big.x.map((v) => -v)), 'indefinite', 'values without a factor');
fails(() => chol.solve(ones), 'singular', 'a factor that failed');
chol.refactor(big);
assert(chol.solve(ones).trust.ok, 'and works again after good ones');

// LU: with wind, and where the diagonal is no pivot.
for (const m of [grid(40, 30, 0.6), scattered(300, 2), scattered(1, 0), scattered(50, 12)]) {
    const n = m.rows, x = Float64Array.from({ length: n }, random), f = L.factor(m, { method: 'lu' });
    const r = f.solve(m.multiply(x)), t = f.solve(L.multiply(m, x, { transposeA: true }), { transpose: true });
    assert(r.trust.backwardError < 1e-14 && most(r.x, x) < 1e-7, `LU ${n}: off by ${most(r.x, x)}, ${JSON.stringify(r.trust)}`);
    assert(t.trust.backwardError < 1e-14 && most(t.x, x) < 1e-7, `LU ${n}, turned: off by ${most(t.x, x)}`);
    f.refactor(m.x.map((v) => v * 1.01));
    assert(f.kept, `LU ${n}: nearly the same values keep the pivots`);
    assert(most(f.solve(m.multiply(x)).x.map((v) => v * 1.01), x) < 1e-7, `LU ${n}, refactored`);
}
fails(() => L.factor(L.sparse(2, 2, [0, 1], [0, 0], [1, 1]), { method: 'lu' }), 'singular', 'an empty column');

// Least squares, as the dense one has it.
const tall = L.sparse(40, 5, Array.from({ length: 120 }, (_, k) => k % 40), Array.from({ length: 120 }, (_, k) => (k * 7 + Math.floor(k / 40)) % 5), Array.from({ length: 120 }, random));
const target = Float64Array.from({ length: 40 }, random), least = L.leastSquares(tall, target);
assert(least.trust.ok && most(least.x, L.leastSquares(tall.toDense(), target).x) < 1e-10, `sparse least squares: ${JSON.stringify(least.trust)}`);

// Within bounds: two unknowns by hand, then against the free answer.
{
    const r = L.leastSquares([[1, 0], [0, 1]], [3, -2], { lower: 0, upper: [1, 5] });
    assert(r.converged && r.x[0] === 1 && r.x[1] === 0 && r.active.join() === '1,-1', `bounds: ${r.x}, ${r.active}`);
    near(r.residual, Math.sqrt(8), 1e-12, 'bounds: residual');
    // Minimise (x + y - 2)^2 + (x - y)^2 with x <= 0.5: y is 1.
    const line = L.leastSquares([[1, 1], [1, -1]], [2, 0], { upper: [0.5, Infinity] });
    assert(line.converged && line.x[0] === 0.5, `one bound: ${line.x}`);
    near(line.x[1], 1, 1e-9, 'one bound: the other unknown');
    const loose = L.leastSquares(tall, target, { lower: -100, upper: 100 });
    assert(loose.converged && most(loose.x, least.x) < 1e-8, `bounds out of reach: off by ${most(loose.x, least.x)}`);
    near(L.leastSquares([[1]], [2], { damp: 1 }).x[0], 1, 1e-12, 'damped');
    fails(() => L.leastSquares([[1]], [2], { lower: 3, upper: 1 }), 'input', 'an empty range');
}

// Iterations.
const field = grid(60, 50, 0), rhs = Float64Array.from({ length: 3000 }, random), exact = L.solve(field, rhs).x, steps = {};
for (const [method, preconditioner] of [['cg'], ['cg', 'jacobi'], ['cg', 'ic'], ['cg', 'amg'], ['minres'], ['minres', 'ic'], ['gmres', 'ilu'], ['bicgstab', 'ilu'], ['bicgstab']]) {
    const r = L.solve(field, rhs, { method, preconditioner }), what = `${method} ${preconditioner || ''}`;
    assert(r.converged && r.trust.ok && r.trust.residual <= 1e-9, `${what}: ${r.iterations} steps, ${JSON.stringify(r.trust)}`);
    assert(most(r.x, exact) < 1e-6, `${what}: off by ${most(r.x, exact)}`);
    steps[what] = r.iterations;
}
assert(steps['cg ic'] < steps['cg '] && steps['cg amg'] < steps['cg ic'], `steps: ${JSON.stringify(steps)}`);
const windy = grid(60, 50, 0.6), blown = L.solve(windy, rhs).x;
for (const method of ['gmres', 'bicgstab']) {
    const r = L.solve(windy, rhs, { method, preconditioner: 'ilu' });
    assert(r.converged && most(r.x, blown) < 1e-6, `${method} with wind: off by ${most(r.x, blown)}`);
}
const short = L.solve(field, rhs, { method: 'cg', iterations: 3 });
assert(!short.converged && !short.trust.ok && short.trust.why.includes('3 steps'), `stopped early: ${JSON.stringify(short.trust)}`);
assert(L.solve(field, rhs, { method: 'cg', x0: exact }).iterations <= 5, 'from the answer it is not far');
fails(() => L.solve(L.sparse([[1, 0], [0, -1]]), [1, 1], { method: 'cg' }), 'indefinite', 'cg on an indefinite matrix');
near(L.solve(L.sparse([[1, 0], [0, -1]]), [1, 1], { method: 'minres' }).x[1], -1, 1e-9, 'minres on an indefinite matrix');

// A drum of 30 by 20: 4 - 2 cos(p pi / 31) - 2 cos(q pi / 21).
const drum = grid(30, 20, 0), tones = [];
for (let p = 1; p <= 30; p++) for (let q = 1; q <= 20; q++) tones.push(4 - 2 * Math.cos(p * Math.PI / 31) - 2 * Math.cos(q * Math.PI / 21));
tones.sort((x, y) => x - y);
const expect = (r, want, what) => {
    assert(r.converged, `${what}: residuals ${Array.from(r.residuals)}`);
    want.forEach((w, k) => near(r.values[k], w, 1e-7, `${what}, ${k}`));
    const v = r.vectors.col(0), av = drum.multiply(v);
    assert(most(av, v.map((c) => c * r.values[0])) < 1e-6, `${what}: the vector`);
};
expect(L.eigs(drum, { count: 5 }), tones.slice(0, 5), 'smallest');
expect(L.eigs(drum, { count: 4, which: 'largest' }), tones.slice(-4), 'largest');
expect(L.eigs(drum, { count: 4, method: 'lobpcg', preconditioner: 'ic', tolerance: 1e-10 }), tones.slice(0, 4), 'lobpcg');
const next = tones.slice().sort((x, y) => Math.abs(x - 3.03) - Math.abs(y - 3.03)).slice(0, 3).sort((x, y) => x - y);
expect(L.eigs(drum, { count: 3, near: 3.03 }), next, 'near 3.03');
const mass = L.sparse(600, 600, Array.from({ length: 600 }, (_, k) => k), Array.from({ length: 600 }, (_, k) => k), new Float64Array(600).fill(4));
const slow = L.eigs(drum, { count: 3, b: mass });
tones.slice(0, 3).forEach((w, k) => near(slow.values[k], w / 4, 1e-9, `with a mass of 4, ${k}`));

// Numbers that no shift or halving gets the better of.
for (const huge of [1e300, 1e-320]) {
    const m = L.sparse(3, 3, [0, 1, 2, 0, 1], [0, 1, 2, 1, 0], [-huge, huge, huge, huge, huge]);
    try { L.eigs(m, { count: 1, which: 'smallest' }); } catch (e) { assert(typeof e.kind === 'string', `eigs of ${huge}: ${e}`); }
}
fails(() => L.expm([[1.7e308, 1.7e308], [1.7e308, 1.7e308]]), 'input', 'expm of what is too large');

// By promises.
let settled = null;
(async () => {
    const f = await L.async.factor(field), r = await f.solveAsync(rhs);
    await f.refactorAsync(field.x.map((v) => 2 * v));
    const half = await f.solveAsync(rhs), it = await L.async.solve(field, rhs, { method: 'cg', preconditioner: 'amg' });
    settled = [r.x, half.x.map((v) => 2 * v), it.x];
})().catch((e) => { settled = e; });
assert(waitUntil(() => settled !== null), 'the promises are not settled');
assert(Array.isArray(settled), `async: ${settled}`);
settled.forEach((x, k) => assert(most(x, exact) < 1e-6, `async ${k}: off by ${most(x, exact)}`));
