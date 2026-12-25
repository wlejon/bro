// bro.linalg on dense matrices, against answers known beforehand and by putting
// factors back together.

const L = bro.linalg;
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
let seed = 11;
const random = () => (seed = (seed * 48271) % 2147483647) / 2147483647 - 0.5;
const make = (m, n) => L.matrix(m, n, Float64Array.from({ length: m * n }, random));
const gap = (a, b) => a.data.reduce((s, v, i) => Math.max(s, Math.abs(v - b.data[i])), 0);
const same = (a, b, by, what) => {
    assert(a.rows === b.rows && a.cols === b.cols, `${what}: ${a.rows} by ${a.cols}, not ${b.rows} by ${b.cols}`);
    assert(gap(a, b) <= by, `${what}: off by ${gap(a, b)}`);
};
const fails = (f, kind, what) => {
    let got = null;
    try { f(); } catch (e) { got = e; }
    assert(got && got.kind === kind, `${what}: expected kind '${kind}', got ${got ? `${got.kind}: ${got.message}` : 'an answer'}`);
    return got;
};
// Three loops, to compare with.
const plain = (a, b) => {
    const c = L.matrix(a.rows, b.cols);
    for (let i = 0; i < a.rows; i++) for (let j = 0; j < b.cols; j++) for (let k = 0; k < a.cols; k++) c.data[i * b.cols + j] += a.at(i, k) * b.at(k, j);
    return c;
};

// Products of awkward sizes, round the edges of the blocks.
for (const [m, k, n] of [[1, 1, 1], [3, 5, 2], [12, 7, 4], [13, 9, 5], [25, 33, 17], [70, 300, 41]]) {
    const a = make(m, k), b = make(k, n), c = plain(a, b);
    same(L.multiply(a, b), c, 1e-12, `${m}x${k}x${n}`);
    same(L.multiply(a.transpose(), b, { transposeA: true }), c, 1e-12, `${m}x${k}x${n}, A turned`);
    same(L.multiply(a, b.transpose(), { transposeB: true }), c, 1e-12, `${m}x${k}x${n}, B turned`);
}
assert(L.multiply([[1, 2], [3, 4]], [1, 1]).join() === '3,7', 'a matrix times a vector');

// Systems, of sizes on both sides of a block.
for (const n of [1, 2, 7, 64, 65, 200]) {
    const a = make(n, n), x = Float64Array.from({ length: n }, (_, i) => i + 1), r = L.solve(a, L.multiply(a, x));
    assert(r.trust.ok && r.trust.backwardError < 1e-14, `solve ${n}: ${JSON.stringify(r.trust)}`);
    x.forEach((v, i) => near(r.x[i], v, n * 1e-7, `solve ${n}, x[${i}]`));
    const s = L.multiply(a, a, { transposeA: true });
    for (let i = 0; i < n; i++) s.data[i * (n + 1)] += 1;
    const f = L.factor(s);
    assert(f.method === 'cholesky', `A'A + I of ${n} by ${f.method}`);
    same(L.multiply(s, f.solve(L.identity(n)).x), L.identity(n), 1e-10, `Cholesky ${n}`);
    const h = L.add(s, L.identity(n), -1.5 * s.at(0, 0)), l = L.factor(h, { method: 'ldlt' });
    assert(l.positive + l.negative === n, `LDLT ${n}: ${l.positive} above and ${l.negative} below zero`);
    const below = L.eigSymmetric(h).values.filter((w) => w < 0).length;
    assert(l.negative === below, `LDLT ${n}: ${l.negative} below zero, by eigenvalues ${below}`);
    assert(l.solve(L.multiply(h, x)).trust.backwardError < 1e-14, `LDLT ${n} solves`);
}
const turned = L.factor([[1, 2], [3, 5]]).solve([1, 0], { transpose: true });
near(turned.x[0], -5, 1e-12, "A' x = b"), near(turned.x[1], 2, 1e-12, "A' x = b");

// Hilbert's matrix: its answer has no figures, and it says so.
const hilbert = (n) => L.matrix(n, n, Float64Array.from({ length: n * n }, (_, k) => 1 / (Math.floor(k / n) + k % n + 1)));
const c5 = L.condition(hilbert(5));
assert(c5 > 943656 / 3 && c5 < 943656 * 1.01, `the condition of Hilbert's 5: ${c5}, not 943656`);
const h12 = L.solve(hilbert(12), new Float64Array(12).fill(1), { method: 'lu' });
assert(h12.trust.digits < 3 && (!h12.trust.ok || h12.trust.digits > 0), `Hilbert's 12: ${JSON.stringify(h12.trust)}`);
fails(() => L.solve([[1, 2], [2, 4]], [1, 1], { method: 'lu' }), 'singular', 'a singular matrix');
fails(() => L.factor([[1, 2], [2, 1]], { method: 'cholesky' }), 'indefinite', 'an indefinite matrix');
fails(() => L.solve([[1, NaN], [2, 1]], [1, 1]), 'input', 'NaN');

near(L.determinant([[1, 2, 3], [4, 5, 6], [7, 8, 10]]).value, -3, 1e-12, 'determinant');
assert(L.determinant([[1, 2], [2, 4]]).value === 0, 'the determinant of a singular matrix');
same(L.inverse([[2, 0], [0, 4]]).x, L.matrix([[0.5, 0], [0, 0.25]]), 1e-15, 'inverse');

// QR and least squares, of full rank and less.
for (const [m, n] of [[5, 3], [3, 5], [90, 40]]) {
    const a = make(m, n);
    for (const pivot of [false, true]) {
        const { q, r, order, rank } = L.qr(a, { pivot }), back = L.multiply(q, r);
        assert(rank === Math.min(m, n), `QR ${m}x${n}: rank ${rank}`);
        same(L.multiply(q, q, { transposeA: true }), L.identity(Math.min(m, n)), 1e-13, 'Q is orthonormal');
        order.forEach((c, k) => { for (let i = 0; i < m; i++) near(back.at(i, k), a.at(i, c), 1e-13, `QR ${m}x${n}`); });
    }
}
const line = L.leastSquares([[1, 0], [1, 1], [1, 2], [1, 3]], [1, 3, 5, 8]);
near(line.x[0], 0.8, 1e-13, 'a line: height'), near(line.x[1], 2.3, 1e-13, 'a line: slope');
near(line.residuals[0], Math.sqrt(0.3), 1e-12, 'a line: residual');
const poor = L.leastSquares([[1, 1], [1, 1], [1, 1]], [2, 2, 2]);
assert(poor.rank === 1, `rank ${poor.rank}`);
near(poor.x[0], 1, 1e-13, 'the shortest answer'), near(poor.x[1], 1, 1e-13, 'the shortest answer');

// Eigenvalues: a chain's are 2 - 2 cos(k pi / (n + 1)).
for (const n of [2, 30, 150]) {
    const chain = L.matrix(n, n);
    for (let i = 0; i < n; i++) {
        chain.set(i, i, 2);
        if (i) chain.set(i, i - 1, -1).set(i - 1, i, -1);
    }
    const e = L.eigSymmetric(chain);
    e.values.forEach((w, k) => near(w, 2 - 2 * Math.cos((k + 1) * Math.PI / (n + 1)), 1e-12, `chain ${n}, ${k}`));
    same(L.multiply(e.vectors, e.vectors, { transposeA: true }), L.identity(n), 1e-12, 'eigenvectors are orthonormal');
    assert(e.residual < 1e-13, `chain ${n}: residual ${e.residual}`);
}
const turn = L.eig([[0, -1, 0], [1, 0, 0], [0, 0, 3]]);
const found = Array.from(turn.re, (r, i) => [r, turn.im[i]]).sort((a, b) => a[0] - b[0] || a[1] - b[1]);
[[0, -1], [0, 1], [3, 0]].forEach(([r, i], k) => { near(found[k][0], r, 1e-14, 'a turn, real'), near(found[k][1], i, 1e-14, 'a turn, imaginary'); });
for (const n of [6, 80]) {
    const a = make(n, n), e = L.eig(a);
    assert(e.residual < 1e-12, `eig ${n}: residual ${e.residual}`);
    near(e.re.reduce((s, v) => s + v, 0), Array.from({ length: n }, (_, i) => a.at(i, i)).reduce((s, v) => s + v, 0), 1e-11, `eig ${n}: the trace`);
    // A V = V W, in complex numbers.
    const vr = e.vectors.re, vi = e.vectors.im, ar = L.multiply(a, vr), ai = L.multiply(a, vi);
    for (let i = 0; i < n; i++) {
        for (let j = 0; j < n; j++) {
            near(ar.at(i, j), vr.at(i, j) * e.re[j] - vi.at(i, j) * e.im[j], 1e-11, `eig ${n}: real part`);
            near(ai.at(i, j), vr.at(i, j) * e.im[j] + vi.at(i, j) * e.re[j], 1e-11, `eig ${n}: imaginary part`);
        }
    }
}

// Singular values.
const golden = L.svd([[1, 1], [0, 1]]).s;
near(golden[0], (1 + Math.sqrt(5)) / 2, 1e-14, 'the golden ratio');
near(golden[1], (Math.sqrt(5) - 1) / 2, 1e-14, 'and its inverse');
for (const [m, n] of [[20, 8], [8, 20], [60, 60]]) {
    const a = make(m, n), { u, s, v, residual } = L.svd(a), us = u.clone();
    for (let i = 0; i < m; i++) for (let k = 0; k < s.length; k++) us.data[i * s.length + k] *= s[k];
    same(L.multiply(us, v, { transposeB: true }), a, 1e-12, `svd ${m}x${n}`);
    assert(residual < 1e-13 && s.every((x, i) => !i || x <= s[i - 1]), `svd ${m}x${n}: residual ${residual}`);
}

// Exponentials: a turn, and a nilpotent one.
const quarter = L.expm([[0, -Math.PI / 2], [Math.PI / 2, 0]]);
same(quarter, L.matrix([[0, -1], [1, 0]]), 1e-14, 'a quarter turn');
same(L.expm([[0, 1, 0], [0, 0, 1], [0, 0, 0]]), L.matrix([[1, 1, 0.5], [0, 1, 1], [0, 0, 1]]), 1e-15, 'nilpotent');

// The same by promises, together.
const wide = make(120, 120), side = Float64Array.from({ length: 120 }, random);
let settled = null;
Promise.all([
    L.async.solve(wide, side), L.async.multiply(wide, wide), L.async.eigSymmetric([[2, 1], [1, 2]]),
    L.async.solve([[1, 2], [2, 4]], [1, 1], { method: 'lu' }).then(() => null, (e) => e), L.async.multiply('no', wide).then(() => null, (e) => e),
]).then((r) => { settled = r; }, (e) => { settled = e; });
assert(waitUntil(() => settled !== null), 'the promises are not settled');
assert(Array.isArray(settled), `async: ${settled}`);
const direct = L.solve(wide, side).x;
settled[0].x.forEach((v, i) => near(v, direct[i], 1e-9, 'async solve'));
same(settled[1], L.multiply(wide, wide), 1e-13, 'async multiply');
near(settled[2].values[1], 3, 1e-14, 'async eigenvalue');
assert(settled[3] instanceof Error && settled[3].kind === 'singular', `async singular: ${settled[3]}`);
assert(settled[4] instanceof TypeError, `async wrong argument: ${settled[4]}`);
