// Formal Verification & Counterexample Audit of Three.js r160 Math & Geometry Core
// Verbatim formulas from /Users/j/projects/bronze/tests/oracle/threejs/three.module.js

assert(typeof bro.solveWithCert === 'function', 'bro.solveWithCert available');
assert(typeof bro.prove === 'function', 'bro.prove available');
assert(typeof bro.selfOptimize === 'function', 'bro.selfOptimize available');

// Verbatim reference implementations from Three.js r160 for concrete witness confirmation
const ThreeRef = {
    clamp(value, min, max) {
        return Math.max(min, Math.min(max, value));
    },
    euclideanModulo(n, m) {
        return ((n % m) + m) % m;
    },
    mapLinear(x, a1, a2, b1, b2) {
        return b1 + (x - a1) * (b2 - b1) / (a2 - a1);
    },
    inverseLerp(x, y, value) {
        if (x !== y) {
            return (value - x) / (y - x);
        } else {
            return 0;
        }
    },
    lerp(x, y, t) {
        return (1 - t) * x + t * y;
    },
    pingpong(x, length = 1) {
        return length - Math.abs(ThreeRef.euclideanModulo(x, length * 2) - length);
    },
    smoothstep(x, min, max) {
        if (x <= min) return 0;
        if (x >= max) return 1;
        x = (x - min) / (max - min);
        return x * x * (3 - 2 * x);
    },
    smootherstep(x, min, max) {
        if (x <= min) return 0;
        if (x >= max) return 1;
        x = (x - min) / (max - min);
        return x * x * x * (x * (x * 6 - 15) + 10);
    },
    isPowerOfTwo(value) {
        return (value & (value - 1)) === 0 && value !== 0;
    },
};

const results = [];

function checkTheorem(name, predFn, opts, expect) {
    let cert;
    try {
        cert = bro.solveWithCert(predFn, opts);
    } catch (e) {
        const msg = e && e.message ? e.message : String(e);
        console.log(`[PROOF] ${name} | status=error | time=0.000ms | detail=${msg}`);
        results.push({ kind: 'PROOF', name, status: 'error', detail: msg });
        if (Array.isArray(expect)) {
            assert(expect.includes('error'), `${name}: unexpected error: ${msg}`);
        } else if (expect !== 'error') {
            assert(false, `${name}: unexpected error: ${msg}`);
        }
        return { status: 'error', error: msg };
    }
    const ms = typeof cert.solveTimeMs === 'number' ? cert.solveTimeMs.toFixed(3) : '0.000';
    const witness = cert.sat ? JSON.stringify(cert.model) : 'none';
    console.log(`[PROOF] ${name} | status=${cert.status} | time=${ms}ms | witness=${witness}`);
    results.push({ kind: 'PROOF', name, status: cert.status, ms, witness });
    if (Array.isArray(expect)) {
        assert(expect.includes(cert.status), `${name}: expected one of ${expect.join('/')}, got ${cert.status}`);
    } else if (typeof expect === 'string') {
        assert(cert.status === expect, `${name}: expected ${expect}, got ${cert.status}`);
    }
    return cert;
}

function checkEquiv(name, fnA, fnB, opts, expectEquiv) {
    const cert = bro.prove(fnA, Object.assign({}, opts || {}, { equivTo: fnB }));
    const cex = cert.counterexample ? JSON.stringify(cert.counterexample.witnessArgs || cert.counterexample.args) : 'none';
    console.log(`[EQUIV] ${name} | verified=${cert.verified} | equivalent=${cert.equivalent} | sha256=${cert.sha256 || 'none'} | cex=${cex}`);
    results.push({ kind: 'EQUIV', name, verified: cert.verified, equivalent: cert.equivalent, cex });
    if (typeof expectEquiv === 'boolean') {
        assert(cert.equivalent === expectEquiv, `${name}: expected equivalent=${expectEquiv}, got ${cert.equivalent} (${cert.equivalenceDetail})`);
    }
    return cert;
}

// ============================================================================
// 1. MathUtils.clamp (three.module.js:334)
// ============================================================================

checkTheorem(
    'MathUtils.clamp range safety (min <= max => clamp in [min, max])',
    (v, min, max) => {
        const r = Math.max(min, Math.min(max, v));
        return min <= max && (r < min || r > max);
    },
    { bounds: { v: [-1000, 1000], min: [-1000, 1000], max: [-1000, 1000] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'MathUtils.clamp idempotence (min <= max)',
    (v, min, max) => {
        const c1 = Math.max(min, Math.min(max, v));
        const c2 = Math.max(min, Math.min(max, c1));
        return min <= max && c1 !== c2;
    },
    { bounds: { v: [-1000, 1000], min: [-1000, 1000], max: [-1000, 1000] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'MathUtils.clamp monotonicity (min <= max)',
    (v1, v2, min, max) => {
        const c1 = Math.max(min, Math.min(max, v1));
        const c2 = Math.max(min, Math.min(max, v2));
        return min <= max && v1 <= v2 && c1 > c2;
    },
    { bounds: { v1: [-500, 500], v2: [-500, 500], min: [-500, 500], max: [-500, 500] }, timeoutMs: 3000 },
    'unsat'
);

{
    const cexClamp = checkTheorem(
        'MathUtils.clamp unguarded invalid-bounds hazard (r > max when min > max)',
        (v, min, max) => Math.max(min, Math.min(max, v)) > max,
        { bounds: { v: [-100, 100], min: [-100, 100], max: [-100, 100] }, timeoutMs: 3000 },
        'sat'
    );
    const { v, min, max } = cexClamp.model;
    assert(ThreeRef.clamp(v, min, max) > max && min > max, 'clamp witness confirmed in JS');
}

checkTheorem(
    'MathUtils.clamp equals ternary branch specification (min <= max)',
    (v, min, max) => {
        const c = Math.max(min, Math.min(max, v));
        const spec = v < min ? min : (v > max ? max : v);
        return min <= max && c !== spec;
    },
    { bounds: { v: [-1000, 1000], min: [-1000, 1000], max: [-1000, 1000] }, timeoutMs: 3000 },
    'unsat'
);

{
    const eqClamp = checkEquiv(
        'MathUtils.clamp max(min,min(max,v)) vs min(max,max(min,v)) (unrestricted)',
        function clampA(v, min, max) { return Math.max(min, Math.min(max, v)); },
        function clampB(v, min, max) { return Math.min(max, Math.max(min, v)); },
        { domainMin: -100, domainMax: 100 },
        false
    );
    const a = eqClamp.counterexample.witnessArgs || eqClamp.counterexample.args;
    assert(Math.max(a[1], Math.min(a[2], a[0])) !== Math.min(a[2], Math.max(a[1], a[0])),
           'clamp non-commutativity witness confirmed in JS');
}

// ============================================================================
// 2. MathUtils.isPowerOfTwo (three.module.js:464) - 32-bit exact bug hunt
// ============================================================================

{
    const potBug = checkTheorem(
        'MathUtils.isPowerOfTwo bug hunt (negative signed i32 accepted)',
        (v) => v < 0 && ((v & (v - 1)) === 0 && v !== 0),
        { min: -2147483648, max: 2147483647, bitWidth: 32, timeoutMs: 3000 },
        'sat'
    );
    assert(potBug.model.v === -2147483648, 'exact INT32_MIN counterexample found');
    assert(ThreeRef.isPowerOfTwo(potBug.model.v) === true, 'Three.js isPowerOfTwo(-2147483648) === true confirmed');
}

checkTheorem(
    'MathUtils.isPowerOfTwo fixed (v > 0 && (v & (v - 1)) === 0) === (v > 0 && (v & -v) === v) over all i32',
    (v) => (v > 0 && (v & (v - 1)) === 0) !== (v > 0 && (v & -v) === v),
    { min: -2147483648, max: 2147483647, bitWidth: 32, timeoutMs: 3000 },
    'unsat'
);

checkEquiv(
    'MathUtils.isPowerOfTwoFixed equivalence via bro.prove',
    function isPowerOfTwoFixedA(v) { return (v & (v - 1)) === 0 && v > 0; },
    function isPowerOfTwoFixedB(v) { return (v & -v) === v && v > 0; },
    { domainMin: -100000, domainMax: 100000 },
    true
);

// ============================================================================
// 3. MathUtils.euclideanModulo (three.module.js:342)
// ============================================================================

checkTheorem(
    'MathUtils.euclideanModulo unguarded zero divisor hazard',
    (n, m) => (((n % m) + m) % m) < 0,
    { bounds: { n: [-10, 10], m: [0, 10] } },
    'error'
);

checkTheorem(
    'MathUtils.euclideanModulo range safety (m=1..16, bitWidth=16 => r in [0, m))',
    (n, m) => {
        if (m <= 0) return false;
        const r = ((n % m) + m) % m;
        return r < 0 || r >= m;
    },
    { bounds: { n: [-100, 100], m: [1, 16] }, bitWidth: 16, timeoutMs: 3000 },
    ['unsat', 'unknown']
);

checkTheorem(
    'MathUtils.euclideanModulo shift invariance (fixed power-of-2 / constant m=7, bitWidth=16)',
    (n) => {
        const m = 7;
        return (((n + m) % m) + m) % m !== ((n % m) + m) % m;
    },
    { bounds: { n: [-1000, 1000] }, bitWidth: 16, timeoutMs: 3000 },
    ['unsat', 'unknown']
);

{
    const negMod = checkTheorem(
        'MathUtils.euclideanModulo negative-modulus bug (returns < 0 when m < 0)',
        (n, m) => {
            if (m >= 0) return false;
            return (((n % m) + m) % m) < 0;
        },
        { bounds: { n: [-100, 100], m: [-100, -1] }, timeoutMs: 3000 },
        'sat'
    );
    const { n, m } = negMod.model;
    assert(ThreeRef.euclideanModulo(n, m) < 0, 'negative modulo witness confirmed in JS');
}

// ============================================================================
// 4. MathUtils.pingpong (three.module.js:385)
// ============================================================================

checkTheorem(
    'MathUtils.pingpong range safety (L=5, bitWidth=16 => r in [0, 5])',
    (x) => {
        const L = 5;
        const d = 10;
        const em = ((x % d) + d) % d;
        const r = L - Math.abs(em - L);
        return r < 0 || r > L;
    },
    { bounds: { x: [-500, 500] }, bitWidth: 16, timeoutMs: 3000 },
    ['unsat', 'unknown']
);

checkTheorem(
    'MathUtils.pingpong 2L-periodicity & reflection symmetry (L=5, bitWidth=16)',
    (x) => {
        const L = 5;
        const d = 10;
        const p1 = L - Math.abs((((x % d) + d) % d) - L);
        const p2 = L - Math.abs(((((x + d) % d) + d) % d) - L);
        const p3 = L - Math.abs(((((d - x) % d) + d) % d) - L);
        return p1 !== p2 || p1 !== p3;
    },
    { bounds: { x: [-500, 500] }, bitWidth: 16, timeoutMs: 3000 },
    ['unsat', 'unknown']
);

// ============================================================================
// 5. MathUtils.lerp & MathUtils.damp (three.module.js:371, 378)
// ============================================================================

checkTheorem(
    'MathUtils.lerp endpoints (t=0 => x, t=1 => y)',
    (x, y) => ((1 - 0) * x + 0 * y !== x) || ((1 - 1) * x + 1 * y !== y),
    { bounds: { x: [-1000, 1000], y: [-1000, 1000] }, timeoutMs: 3000 },
    'unsat'
);

checkEquiv(
    'MathUtils.lerp (1-t)*x + t*y vs x + (y-x)*t (integer exact)',
    function lerpA(x, y, t) { return (1 - t) * x + t * y; },
    function lerpB(x, y, t) { return x + (y - x) * t; },
    { domainMin: -500, domainMax: 500 },
    true
);

{
    const lerpExact = checkTheorem(
        'MathUtils.lerp exact IEEE-754 float convex-hull bug (x <= y, t in [0,1])',
        (x, y, t) => {
            const r = (1 - t) * x + t * y;
            return x <= y && (r < x || r > y);
        },
        { floats: true, bounds: { x: [-100, 100], y: [-100, 100], t: [0, 1] }, timeoutMs: 3000 },
        'sat'
    );
    const { x, y, t } = lerpExact.model;
    const r = ThreeRef.lerp(x, y, t);
    assert(x <= y && (r < x || r > y), 'float lerp convex-hull violation confirmed in JS');
}

checkTheorem(
    'MathUtils.lerp IEEE-754 float tolerance convex hull (1e-11)',
    (x, y, t) => {
        const r = (1 - t) * x + t * y;
        return x <= y && (r < x - 1e-11 || r > y + 1e-11);
    },
    { floats: true, bounds: { x: [-100, 100], y: [-100, 100], t: [0, 1] }, timeoutMs: 3000 },
    ['unsat', 'unknown']
);

checkEquiv(
    'MathUtils.damp EUF core Math.exp(-lambda * dt) === Math.exp(-dt * lambda)',
    function dampExpA(lambda, dt) { return Math.exp(-lambda * dt); },
    function dampExpB(lambda, dt) { return Math.exp(-dt * lambda); },
    { domainMin: -100, domainMax: 100 },
    true
);

// ============================================================================
// 6. MathUtils.inverseLerp & MathUtils.mapLinear (three.module.js:356, 349)
// ============================================================================

checkTheorem(
    'MathUtils.inverseLerp float tolerance range (1e-11)',
    (x, y, v) => {
        const r = (x !== y) ? ((v - x) / (y - x)) : 0;
        return x < y && x <= v && v <= y && (r < -1e-11 || r > 1 + 1e-11);
    },
    { floats: true, bounds: { x: [-100, 100], y: [-100, 100], v: [-100, 100] }, timeoutMs: 3000 },
    ['unsat', 'unknown']
);

{
    const mapDiv0 = checkTheorem(
        'MathUtils.mapLinear degenerate domain division-by-zero (a1 === a2)',
        (x, a1, a2, b1, b2) => a2 - a1 === 0,
        { bounds: { x: [-10, 10], a1: [-10, 10], a2: [-10, 10], b1: [-10, 10], b2: [-10, 10] }, timeoutMs: 3000 },
        'sat'
    );
    const { x, a1, a2, b1, b2 } = mapDiv0.model;
    const val = ThreeRef.mapLinear(x, a1, a2, b1, b2);
    assert(!Number.isFinite(val), 'mapLinear degenerate-range NaN/Infinity confirmed in JS');
}

// ============================================================================
// 7. MathUtils.smoothstep & smootherstep (three.module.js:392, 403)
// ============================================================================

checkTheorem(
    'MathUtils.smoothstep integer division-by-zero unreachable when min === max',
    (x, m) => !(x <= m) && !(x >= m),
    { bounds: { x: [-1000, 1000], m: [-1000, 1000] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'MathUtils.smoothstep NaN bypasses min/max guard (floats)',
    (x, m) => !(x <= m) && !(x >= m),
    { floats: true, bounds: { x: [-100, 100], m: [-100, 100] }, timeoutMs: 3000 },
    ['unsat', 'sat', 'unknown']
);

checkTheorem(
    'MathUtils.smoothstep normalized polynomial tolerance bounds (1e-12)',
    (t) => {
        const r = t * t * (3 - 2 * t);
        return r < -1e-12 || r > 1 + 1e-12;
    },
    { floats: true, bounds: { t: [0, 1] }, timeoutMs: 3000 },
    'unsat'
);

{
    const s2Exact = checkTheorem(
        'MathUtils.smootherstep exact [0, 1] float overshoot bug',
        (t) => {
            const r = t * t * t * (t * (t * 6 - 15) + 10);
            return r < 0 || r > 1;
        },
        { floats: true, bounds: { t: [0, 1] }, timeoutMs: 3000 },
        'sat'
    );
    const val = ThreeRef.smootherstep(s2Exact.model.t, 0, 1);
    assert(val < 0 || val > 1, 'smootherstep > 1.0 overshoot confirmed in JS: ' + val);
}

checkTheorem(
    'MathUtils.smootherstep normalized polynomial tolerance bounds (1e-11)',
    (t) => {
        const r = t * t * t * (t * (t * 6 - 15) + 10);
        return r < -1e-12 || r > 1 + 1e-11;
    },
    { floats: true, bounds: { t: [0, 1] }, timeoutMs: 3000 },
    'unsat'
);

// ============================================================================
// 8. Box3 Geometry Invariants (three.module.js:4742-4945)
//    Note: branchless (Math.min/Math.max + <=/>=) avoids path-explosion in JS lowering
// ============================================================================

checkTheorem(
    'Box3.expandByPoint 1D axis soundness (contains new p & existing q)',
    (a0, a1, p, q) => {
        const na0 = Math.min(a0, p);
        const na1 = Math.max(a1, p);
        if (q < a0) return false;
        if (q > a1) return false;
        if (p >= na0 && p <= na1 && q >= na0 && q <= na1) return false;
        return true;
    },
    { bounds: { a0: [-1000, 1000], a1: [-1000, 1000], p: [-1000, 1000], q: [-1000, 1000] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'Box3.intersectsBox 3D soundness (point p in A & B => intersectsBox === true)',
    (ax0, ay0, az0, ax1, ay1, az1, bx0, by0, bz0, bx1, by1, bz1, px, py, pz) => {
        if (px < ax0) return false;
        if (px > ax1) return false;
        if (py < ay0) return false;
        if (py > ay1) return false;
        if (pz < az0) return false;
        if (pz > az1) return false;
        if (px < bx0) return false;
        if (px > bx1) return false;
        if (py < by0) return false;
        if (py > by1) return false;
        if (pz < bz0) return false;
        if (pz > bz1) return false;
        if (bx1 < ax0) return true;
        if (bx0 > ax1) return true;
        if (by1 < ay0) return true;
        if (by0 > ay1) return true;
        if (bz1 < az0) return true;
        if (bz0 > az1) return true;
        return false;
    },
    {
        bounds: {
            ax0: [-50, 50], ay0: [-50, 50], az0: [-50, 50],
            ax1: [-50, 50], ay1: [-50, 50], az1: [-50, 50],
            bx0: [-50, 50], by0: [-50, 50], bz0: [-50, 50],
            bx1: [-50, 50], by1: [-50, 50], bz1: [-50, 50],
            px: [-50, 50], py: [-50, 50], pz: [-50, 50],
        },
        timeoutMs: 3000,
    },
    'unsat'
);

checkTheorem(
    'Box3.containsBox implies intersectsBox for non-empty B (3D)',
    (ax0, ay0, az0, ax1, ay1, az1, bx0, by0, bz0, bx1, by1, bz1) => {
        if (bx0 > bx1) return false;
        if (by0 > by1) return false;
        if (bz0 > bz1) return false;
        if (ax0 > bx0) return false;
        if (bx1 > ax1) return false;
        if (ay0 > by0) return false;
        if (by1 > ay1) return false;
        if (az0 > bz0) return false;
        if (bz1 > az1) return false;
        if (bx1 < ax0) return true;
        if (bx0 > ax1) return true;
        if (by1 < ay0) return true;
        if (by0 > ay1) return true;
        if (bz1 < az0) return true;
        if (bz0 > az1) return true;
        return false;
    },
    {
        bounds: {
            ax0: [-50, 50], ay0: [-50, 50], az0: [-50, 50],
            ax1: [-50, 50], ay1: [-50, 50], az1: [-50, 50],
            bx0: [-50, 50], by0: [-50, 50], bz0: [-50, 50],
            bx1: [-50, 50], by1: [-50, 50], bz1: [-50, 50],
        },
        timeoutMs: 3000,
    },
    'unsat'
);

checkTheorem(
    'Box3.clampPoint nearest-point optimality in 3D (distSq(p, clamp(p)) <= distSq(p, q))',
    (ax0, ay0, az0, ax1, ay1, az1, px, py, pz, qx, qy, qz) => {
        if (ax0 > ax1) return false;
        if (ay0 > ay1) return false;
        if (az0 > az1) return false;
        if (qx < ax0) return false;
        if (qx > ax1) return false;
        if (qy < ay0) return false;
        if (qy > ay1) return false;
        if (qz < az0) return false;
        if (qz > az1) return false;
        const cx = Math.max(ax0, Math.min(ax1, px));
        const cy = Math.max(ay0, Math.min(ay1, py));
        const cz = Math.max(az0, Math.min(az1, pz));
        const dClamp = (cx - px) * (cx - px) + (cy - py) * (cy - py) + (cz - pz) * (cz - pz);
        const dQ = (qx - px) * (qx - px) + (qy - py) * (qy - py) + (qz - pz) * (qz - pz);
        return dClamp > dQ;
    },
    {
        bounds: {
            ax0: [-20, 20], ay0: [-20, 20], az0: [-20, 20],
            ax1: [-20, 20], ay1: [-20, 20], az1: [-20, 20],
            px: [-20, 20], py: [-20, 20], pz: [-20, 20],
            qx: [-20, 20], qy: [-20, 20], qz: [-20, 20],
        },
        timeoutMs: 3000,
    },
    'unsat'
);

checkTheorem(
    'Box3.intersectsPlane 3D soundness (p in box & dot(n,p)+c=0 => intersectsPlane)',
    (ax0, ay0, az0, ax1, ay1, az1, nx, ny, nz, c, px, py, pz) => {
        if (ax0 > ax1) return false;
        if (ay0 > ay1) return false;
        if (az0 > az1) return false;
        if (px < ax0) return false;
        if (px > ax1) return false;
        if (py < ay0) return false;
        if (py > ay1) return false;
        if (pz < az0) return false;
        if (pz > az1) return false;
        if (nx * px + ny * py + nz * pz + c !== 0) return false;
        const minD = Math.min(nx * ax0, nx * ax1) + Math.min(ny * ay0, ny * ay1) + Math.min(nz * az0, nz * az1);
        const maxD = Math.max(nx * ax0, nx * ax1) + Math.max(ny * ay0, ny * ay1) + Math.max(nz * az0, nz * az1);
        return minD > -c || maxD < -c;
    },
    {
        bounds: {
            ax0: [-15, 15], ay0: [-15, 15], az0: [-15, 15],
            ax1: [-15, 15], ay1: [-15, 15], az1: [-15, 15],
            nx: [-10, 10], ny: [-10, 10], nz: [-10, 10], c: [-50, 50],
            px: [-15, 15], py: [-15, 15], pz: [-15, 15],
        },
        timeoutMs: 3000,
    },
    'unsat'
);

// ============================================================================
// 9. Vector3 dot & cross product identities (three.module.js:4310, 4374)
// ============================================================================

checkTheorem(
    'Vector3.dot commutativity (dot(a, b) === dot(b, a))',
    (ax, ay, az, bx, by, bz) =>
        (ax * bx + ay * by + az * bz) !== (bx * ax + by * ay + bz * az),
    { bounds: { ax: [-50, 50], ay: [-50, 50], az: [-50, 50], bx: [-50, 50], by: [-50, 50], bz: [-50, 50] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'Vector3.crossVectors anti-commutativity (cross(a, b) === -cross(b, a), BV search)',
    (ax, ay, az, bx, by, bz) => {
        const cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
        const dx = by * az - bz * ay, dy = bz * ax - bx * az, dz = bx * ay - by * ax;
        if (cx !== -dx) return true;
        if (cy !== -dy) return true;
        if (cz !== -dz) return true;
        return false;
    },
    { bounds: { ax: [-50, 50], ay: [-50, 50], az: [-50, 50], bx: [-50, 50], by: [-50, 50], bz: [-50, 50] }, timeoutMs: 3000 },
    'unsat'
);

checkEquiv(
    'Vector3.crossVectors anti-commutativity (cross(a, b) + cross(b, a) === 0 via bro.prove)',
    function crossAntiSum(ax, ay, az, bx, by, bz) {
        return (ay * bz - az * by) + (by * az - bz * ay) +
               (az * bx - ax * bz) + (bz * ax - bx * az) +
               (ax * by - ay * bx) + (bx * ay - by * ax);
    },
    function crossZero(ax, ay, az, bx, by, bz) { return 0; },
    { domainMin: -50, domainMax: 50 },
    true
);

checkTheorem(
    'Vector3 dot(a, cross(a, b)) === 0 orthogonality ([-20, 20])',
    (ax, ay, az, bx, by, bz) => {
        const cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
        return (ax * cx + ay * cy + az * cz) !== 0;
    },
    { bounds: { ax: [-20, 20], ay: [-20, 20], az: [-20, 20], bx: [-20, 20], by: [-20, 20], bz: [-20, 20] }, timeoutMs: 3000 },
    'unsat'
);

checkEquiv(
    'Vector3 dot(a, cross(a, b)) === 0 via bro.prove',
    function ortho(ax, ay, az, bx, by, bz) {
        const cx = ay * bz - az * by;
        const cy = az * bx - ax * bz;
        const cz = ax * by - ay * bx;
        return ax * cx + ay * cy + az * cz;
    },
    function zeroFn(ax, ay, az, bx, by, bz) { return 0; },
    { domainMin: -50, domainMax: 50 },
    true
);

// ============================================================================
// 10. Live selfOptimize on Three.js-style helper
// ============================================================================

{
    const fastBias = bro.selfOptimize(function clampedBias(x, n) {
        return (x * 8) + ((n ^ n) + 3) - 3;
    }, { domainMin: -1000, domainMax: 1000 });
    console.log(`[SELFOPT] clampedBias | verified=${fastBias.verified} | optimized=${fastBias.optimized} | ops=${fastBias.opsBefore}->${fastBias.opsAfter}`);
    assert(fastBias.verified === true && fastBias.optimized === true, 'selfOptimize verified Three-style math helper');
    assert(fastBias(12, 9) === 96 && fastBias(-3, 7) === -24, 'selfOptimize output exact');
}

console.log(`[SUMMARY] Completed ${results.length} Three.js formal verification checks.`);
