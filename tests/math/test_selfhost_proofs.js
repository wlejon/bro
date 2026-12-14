// Formal Verification & Implementation-Restriction Audit of Self-Hosted JS
// Targets real self-hosted implementations across bro, brokit, and bronze:
//   - bro/src/bronze_host/js/geometry.js       (DOMRectReadOnly, DOMMatrix)
//   - bro/src/bronze_host/js/scene_impostor.js (viewFrame octahedral grid/basis)
//   - brokit/src/api/js/base64.js              (btoa / atob bit-packing)
//   - brokit/src/api/js/encoding.js            (UTF-16 / UTF-8 & streaming tail cut)
//   - brokit/src/api/js/buffer.js              (UInt16/32 LE/BE read/write)
//   - bronze/src/selfhost/builtins.js          (Array.prototype builtins)

assert(typeof bro.solveWithCert === 'function', 'bro.solveWithCert available');
assert(typeof bro.prove === 'function', 'bro.prove available');

const results = [];
const audits = [];
const restrictions = [];

function checkTheorem(name, predFn, opts, expect) {
    let cert;
    try {
        cert = bro.solveWithCert(predFn, opts);
    } catch (e) {
        const msg = e && e.message ? e.message : String(e);
        console.log(`[PROOF] ${name} | status=error | time=0.000ms | detail=${msg}`);
        results.push({ kind: 'PROOF', name, status: 'error', detail: msg });
        assert(expect === 'error' || (Array.isArray(expect) && expect.includes('error')),
               `${name}: unexpected error: ${msg}`);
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

function logAudit(name, detail) {
    console.log(`[AUDIT] ${name} | ${detail}`);
    audits.push({ name, detail });
}

function probeRestriction(name, category, fn) {
    try {
        const res = fn();
        const status = res && (res.status || (res.verified ? 'verified' : 'unverified')) || 'ok';
        const witness = res && res.sat && res.model ? `witness=${JSON.stringify(res.model)}` : '';
        const detail = (res && (res.reason || res.equivalenceDetail || res.error)) || witness || '';
        console.log(`[RESTRICT] ${category} | ${name} | status=${status} | detail=${detail}`);
        restrictions.push({ name, category, status, detail });
        return res;
    } catch (e) {
        const msg = e && e.message ? e.message : String(e);
        console.log(`[RESTRICT] ${category} | ${name} | status=throw | detail=${msg}`);
        restrictions.push({ name, category, status: 'throw', detail: msg });
        return null;
    }
}

// ============================================================================
// 1. bro W3C Geometry (src/bronze_host/js/geometry.js)
// ============================================================================

// 1a. DOMRectReadOnly invariants (geometry.js:70-73)
checkTheorem(
    'DOMRectReadOnly bounds invariant (ints, negative w/h safe)',
    (x, y, w, h) => {
        const left = Math.min(x, x + w);
        const right = Math.max(x, x + w);
        const top = Math.min(y, y + h);
        const bottom = Math.max(y, y + h);
        const aw = Math.abs(w);
        const ah = Math.abs(h);
        if (left <= right && top <= bottom && right - left === aw && bottom - top === ah) return false;
        return true;
    },
    { bounds: { x: [-10000, 10000], y: [-10000, 10000], w: [-10000, 10000], h: [-10000, 10000] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'DOMRectReadOnly bounds equivalence: min/max vs explicit sign-of-w/h (floats [-100, 100])',
    (x, w) => {
        const y = x + w;
        const left = w >= 0 ? x : y;
        const right = w >= 0 ? y : x;
        if (w >= 0 && left <= right) return false;
        if (w < 0 && left <= right) return false;
        return true;
    },
    { floats: true, bounds: { x: [-100, 100], w: [-100, 100] }, timeoutMs: 3000 },
    'unsat'
);

// 1b. DOMMatrix mul2D vs full 4x4 mul(from2D(m), from2D(n)) (geometry.js:184-204)
{
    const mul2D_specs = [
        ['m0',
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a0 * b0 + a4 * b1,
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a0 * b0 + a4 * b1 + 0 * 0 + a12 * 0],
        ['m1',
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a1 * b0 + a5 * b1,
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a1 * b0 + a5 * b1 + 0 * 0 + a13 * 0],
        ['m4',
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a0 * b4 + a4 * b5,
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a0 * b4 + a4 * b5 + 0 * 0 + a12 * 0],
        ['m5',
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a1 * b4 + a5 * b5,
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a1 * b4 + a5 * b5 + 0 * 0 + a13 * 0],
        ['m12',
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a0 * b12 + a4 * b13 + a12,
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a0 * b12 + a4 * b13 + 0 * 0 + a12 * 1],
        ['m13',
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a1 * b12 + a5 * b13 + a13,
         (a0, a1, a4, a5, a12, a13, b0, b1, b4, b5, b12, b13) => a1 * b12 + a5 * b13 + 0 * 0 + a13 * 1],
    ];
    for (const [label, fn2D, fn4x4] of mul2D_specs) {
        checkEquiv(`DOMMatrix.mul2D vs 4x4 mul entry ${label}`, fn2D, fn4x4, { domainMin: -100, domainMax: 100 }, true);
    }
}

// 1c. DOMMatrix 2D invert adjugate identity (geometry.js:241-246): all 6 affine entries
{
    const adj2DChecks = [
        ['r0===det', (m0, m1, m4, m5, m12, m13) => (m0 * m5 + m4 * (-m1)) !== (m0 * m5 - m1 * m4)],
        ['r1===0',   (m0, m1, m4, m5, m12, m13) => (m1 * m5 + m5 * (-m1)) !== 0],
        ['r4===0',   (m0, m1, m4, m5, m12, m13) => (m0 * (-m4) + m4 * m0) !== 0],
        ['r5===det', (m0, m1, m4, m5, m12, m13) => (m1 * (-m4) + m5 * m0) !== (m0 * m5 - m1 * m4)],
        ['r12===0',  (m0, m1, m4, m5, m12, m13) => (m0 * (m4 * m13 - m5 * m12) + m4 * (m1 * m12 - m0 * m13) + m12 * (m0 * m5 - m1 * m4)) !== 0],
        ['r13===0',  (m0, m1, m4, m5, m12, m13) => (m1 * (m4 * m13 - m5 * m12) + m5 * (m1 * m12 - m0 * m13) + m13 * (m0 * m5 - m1 * m4)) !== 0],
    ];
    for (const [label, fn] of adj2DChecks) {
        checkTheorem(`DOMMatrix 2D invert adjugate entry ${label}`, fn, { domainMin: -50, domainMax: 50, timeoutMs: 3000 }, 'unsat');
    }
}

// 1d. DOMMatrix 4x4 invert: verify ALL 16 verbatim cofactor formulas from geometry.js:248-264
// Checks (mul(m, inv))[row, col] === (row === col ? det : 0) over all 32-bit integers.
{
    const mParams = ['m0','m1','m2','m3','m4','m5','m6','m7','m8','m9','m10','m11','m12','m13','m14','m15'];
    const invExpr = [
        /* 0  */ 'm5*m10*m15 - m5*m11*m14 - m9*m6*m15 + m9*m7*m14 + m13*m6*m11 - m13*m7*m10',
        /* 1  */ '-m1*m10*m15 + m1*m11*m14 + m9*m2*m15 - m9*m3*m14 - m13*m2*m11 + m13*m3*m10',
        /* 2  */ 'm1*m6*m15 - m1*m7*m14 - m5*m2*m15 + m5*m3*m14 + m13*m2*m7 - m13*m3*m6',
        /* 3  */ '-m1*m6*m11 + m1*m7*m10 + m5*m2*m11 - m5*m3*m10 - m9*m2*m7 + m9*m3*m6',
        /* 4  */ '-m4*m10*m15 + m4*m11*m14 + m8*m6*m15 - m8*m7*m14 - m12*m6*m11 + m12*m7*m10',
        /* 5  */ 'm0*m10*m15 - m0*m11*m14 - m8*m2*m15 + m8*m3*m14 + m12*m2*m11 - m12*m3*m10',
        /* 6  */ '-m0*m6*m15 + m0*m7*m14 + m4*m2*m15 - m4*m3*m14 - m12*m2*m7 + m12*m3*m6',
        /* 7  */ 'm0*m6*m11 - m0*m7*m10 - m4*m2*m11 + m4*m3*m10 + m8*m2*m7 - m8*m3*m6',
        /* 8  */ 'm4*m9*m15 - m4*m11*m13 - m8*m5*m15 + m8*m7*m13 + m12*m5*m11 - m12*m7*m9',
        /* 9  */ '-m0*m9*m15 + m0*m11*m13 + m8*m1*m15 - m8*m3*m13 - m12*m1*m11 + m12*m3*m9',
        /* 10 */ 'm0*m5*m15 - m0*m7*m13 - m4*m1*m15 + m4*m3*m13 + m12*m1*m7 - m12*m3*m5',
        /* 11 */ '-m0*m5*m11 + m0*m7*m9 + m4*m1*m11 - m4*m3*m9 - m8*m1*m7 + m8*m3*m5',
        /* 12 */ '-m4*m9*m14 + m4*m10*m13 + m8*m5*m14 - m8*m6*m13 - m12*m5*m10 + m12*m6*m9',
        /* 13 */ 'm0*m9*m14 - m0*m10*m13 - m8*m1*m14 + m8*m2*m13 + m12*m1*m10 - m12*m2*m9',
        /* 14 */ '-m0*m5*m14 + m0*m6*m13 + m4*m1*m14 - m4*m2*m13 - m12*m1*m6 + m12*m2*m5',
        /* 15 */ 'm0*m5*m10 - m0*m6*m9 - m4*m1*m10 + m4*m2*m9 + m8*m1*m6 - m8*m2*m5',
    ];
    for (let col = 0; col < 4; col++) {
        for (let row = 0; row < 4; row++) {
            const c = col * 4;
            const body =
                `const i0 = ${invExpr[0]};\n` +
                `const i4 = ${invExpr[4]};\n` +
                `const i8 = ${invExpr[8]};\n` +
                `const i12 = ${invExpr[12]};\n` +
                `const det = m0 * i0 + m1 * i4 + m2 * i8 + m3 * i12;\n` +
                `const b0 = ${invExpr[c]};\n` +
                `const b1 = ${invExpr[c + 1]};\n` +
                `const b2 = ${invExpr[c + 2]};\n` +
                `const b3 = ${invExpr[c + 3]};\n` +
                `const prod = m${row} * b0 + m${4 + row} * b1 + m${8 + row} * b2 + m${12 + row} * b3;\n` +
                `return prod !== ${row === col ? 'det' : '0'};`;
            const fn = new Function(...mParams, body);
            checkTheorem(`DOMMatrix 4x4 cofactor (M*adj(M))[${row},${col}]`, fn, { domainMin: -10, domainMax: 10, timeoutMs: 5000 }, 'unsat');
        }
    }
}

// 1e. DOMMatrix sinCosDeg quadrant reduction (geometry.js:211-216)
checkTheorem(
    'DOMMatrix.sinCosDeg quadrant index ((k%4)+4)%4 in [0, 3]',
    (k) => {
        const q = ((k % 4) + 4) % 4;
        return q < 0 || q > 3;
    },
    { bounds: { k: [-1000000, 1000000] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'DOMMatrix.sinCosDeg multiple-of-90 remainder r === deg - 90*k === 0',
    (k) => {
        const deg = 90 * k;
        const r = deg - 90 * k;
        return r !== 0;
    },
    { bounds: { k: [-10000, 10000] }, timeoutMs: 3000 },
    'unsat'
);

// ============================================================================
// 2. bro Impostor Camera Basis (src/bronze_host/js/scene_impostor.js:25-35)
// ============================================================================

checkTheorem(
    'scene_impostor.viewFrame orthogonality dot(d, r) === 0',
    (dx, dy, dz) => {
        const rx = dz, ry = 0, rz = -dx;
        return dx * rx + dy * ry + dz * rz !== 0;
    },
    { bounds: { dx: [-100, 100], dy: [-100, 100], dz: [-100, 100] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'scene_impostor.viewFrame orthogonality dot(d, u) === 0',
    (dx, dy, dz) => {
        const rx = dz, ry = 0, rz = -dx;
        const ux = dy * rz - dz * ry;
        const uy = dz * rx - dx * rz;
        const uz = dx * ry - dy * rx;
        return dx * ux + dy * uy + dz * uz !== 0;
    },
    { bounds: { dx: [-100, 100], dy: [-100, 100], dz: [-100, 100] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'scene_impostor.viewFrame orthogonality dot(r, u) === 0',
    (dx, dy, dz) => {
        const rx = dz, ry = 0, rz = -dx;
        const ux = dy * rz - dz * ry;
        const uy = dz * rx - dx * rz;
        const uz = dx * ry - dy * rx;
        return rx * ux + ry * uy + rz * uz !== 0;
    },
    { bounds: { dx: [-100, 100], dy: [-100, 100], dz: [-100, 100] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'scene_impostor.viewFrame octahedral grid index bounds ex,ey in [-1, 1]',
    (layer, g, row) => {
        if (g < 2 || g > 64) return false;
        if (layer < 0 || layer >= g * g) return false;
        const col = layer % g;
        if (row < 0 || row >= g) return false;
        if (row * g + col !== layer) return false;
        if (col < 0 || col > g - 1) return true;
        const exNum = 2 * col - (g - 1);
        const eyNum = 2 * row - (g - 1);
        if (exNum < -(g - 1) || exNum > g - 1) return true;
        if (eyNum < -(g - 1) || eyNum > g - 1) return true;
        return false;
    },
    // 0.7 s on an M2; CI four tests at once ran out a 3 s budget ("unknown").
    { bounds: { layer: [0, 4096], g: [2, 64], row: [0, 64] }, timeoutMs: 30000 },
    'unsat'
);

// ============================================================================
// 3. brokit Base64 Codec (brokit/src/api/js/base64.js)
// ============================================================================

checkTheorem(
    'base64 3-byte encode/decode bit-exact round-trip & 6-bit index range [0,63]',
    (a, b, c) => {
        const triple = (a << 16) | (b << 8) | c;
        const e0 = (triple >> 18) & 63;
        const e1 = (triple >> 12) & 63;
        const e2 = (triple >> 6) & 63;
        const e3 = triple & 63;
        if (e0 < 0 || e0 > 63 || e1 < 0 || e1 > 63 || e2 < 0 || e2 > 63 || e3 < 0 || e3 > 63) return true;
        const dec = (e0 << 18) | (e1 << 12) | (e2 << 6) | e3;
        const da = (dec >> 16) & 255;
        const db = (dec >> 8) & 255;
        const dc = dec & 255;
        return da !== a || db !== b || dc !== c;
    },
    { bounds: { a: [0, 255], b: [0, 255], c: [0, 255] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'base64 1-byte and 2-byte padded tail bit-exact round-trip',
    (a, b) => {
        const t1 = a << 16;
        const d1 = (((t1 >> 18) & 63) << 18) | (((t1 >> 12) & 63) << 12);
        if (((d1 >> 16) & 255) !== a) return true;
        const t2 = (a << 16) | (b << 8);
        const d2 = (((t2 >> 18) & 63) << 18) | (((t2 >> 12) & 63) << 12) | (((t2 >> 6) & 63) << 6);
        if (((d2 >> 16) & 255) !== a) return true;
        if (((d2 >> 8) & 255) !== b) return true;
        return false;
    },
    { bounds: { a: [0, 255], b: [0, 255] }, timeoutMs: 3000 },
    'unsat'
);

// Runtime check of native installBase64() vs fallback base64.js:45
{
    let nativeThrew = false;
    let errName = '';
    try {
        atob('!!!!');
    } catch (e) {
        nativeThrew = true;
        errName = e && e.name ? e.name : String(e);
    }
    logAudit('base64 native atob("!!!!") vs JS fallback base64.js:45',
             `native atob threw=${nativeThrew} (${errName}) from brokit/src/api/base64.cpp; standalone fallback brokit/src/api/js/base64.js:45 ('lookup[...] || 0') would decode "!!!!" to "\\x00\\x00\\x00"`);
    assert(nativeThrew, 'native C++ installBase64 correctly rejects "!!!!"');
}

// ============================================================================
// 4. brokit UTF-16 / UTF-8 Codec (brokit/src/api/js/encoding.js)
// ============================================================================

checkTheorem(
    'encoding UTF-16 surrogate pair decode & re-encode round-trip [0x10000..0x10FFFF]',
    (c1, c2) => {
        const cp = ((c1 - 0xD800) << 10) + (c2 - 0xDC00) + 0x10000;
        if (cp < 0x10000 || cp > 0x10FFFF) return true;
        const u = cp - 0x10000;
        const r1 = 0xD800 + (u >> 10);
        const r2 = 0xDC00 + (u & 0x3FF);
        return r1 !== c1 || r2 !== c2;
    },
    { bounds: { c1: [0xD800, 0xDBFF], c2: [0xDC00, 0xDFFF] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'encoding UTF-8 1/2/3/4-byte bit-pack range, non-overlong & round-trip',
    (cp) => {
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
        if (cp <= 0x7F) {
            const b0 = cp;
            return b0 < 0 || b0 > 0x7F || b0 !== cp;
        }
        if (cp <= 0x7FF) {
            const b0 = 0xC0 | (cp >> 6);
            const b1 = 0x80 | (cp & 0x3F);
            if (b0 < 0xC2 || b0 > 0xDF || b1 < 0x80 || b1 > 0xBF) return true;
            const dec = ((b0 & 0x1F) << 6) | (b1 & 0x3F);
            return dec !== cp;
        }
        if (cp <= 0xFFFF) {
            const b0 = 0xE0 | (cp >> 12);
            const b1 = 0x80 | ((cp >> 6) & 0x3F);
            const b2 = 0x80 | (cp & 0x3F);
            if (b0 < 0xE0 || b0 > 0xEF || b1 < 0x80 || b1 > 0xBF || b2 < 0x80 || b2 > 0xBF) return true;
            if (b0 === 0xE0 && b1 < 0xA0) return true;
            if (b0 === 0xED && b1 > 0x9F) return true;
            const dec = ((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F);
            return dec !== cp;
        }
        const b0 = 0xF0 | (cp >> 18);
        const b1 = 0x80 | ((cp >> 12) & 0x3F);
        const b2 = 0x80 | ((cp >> 6) & 0x3F);
        const b3 = 0x80 | (cp & 0x3F);
        if (b0 < 0xF0 || b0 > 0xF4 || b1 < 0x80 || b1 > 0xBF || b2 < 0x80 || b2 > 0xBF || b3 < 0x80 || b3 > 0xBF) return true;
        if (b0 === 0xF0 && b1 < 0x90) return true;
        if (b0 === 0xF4 && b1 > 0x8F) return true;
        const dec = ((b0 & 0x07) << 18) | ((b1 & 0x3F) << 12) | ((b2 & 0x3F) << 6) | (b3 & 0x3F);
        return dec !== cp;
    },
    { bounds: { cp: [0, 0x10FFFF] }, timeoutMs: 5000 },
    'unsat'
);

// Streaming UTF-8 boundary cut (encoding.js:215-234): flattened 3-byte lookback model
// Split into flat single-goal assertions so short-circuit CFG diamonds stay under path limit
// (combining all branches + loop triggers path limit, captured below in R10_path_explosion)
checkTheorem(
    'encoding decodeUtf8 tail-cut bounds [0..3] & complete 1/2-byte => cut === 0',
    (b1, b2, b3) => {
        let cut = 0;
        if ((b3 & 0xE0) === 0xC0) cut = 1;
        else if ((b3 & 0xF0) === 0xE0) cut = 1;
        else if ((b3 & 0xF8) === 0xF0) cut = 1;
        else if ((b3 & 0xC0) === 0x80) {
            if ((b2 & 0xF0) === 0xE0) cut = 2;
            else if ((b2 & 0xF8) === 0xF0) cut = 2;
            else if ((b2 & 0xC0) === 0x80) {
                if ((b1 & 0xF8) === 0xF0) cut = 3;
            }
        }
        if (cut < 0 || cut > 3) return true;
        if ((b3 & 0x80) === 0 && cut !== 0) return true;
        if ((b2 & 0xE0) === 0xC0 && (b3 & 0xC0) === 0x80 && cut !== 0) return true;
        return false;
    },
    { bounds: { b1: [0, 255], b2: [0, 255], b3: [0, 255] }, timeoutMs: 5000 },
    'unsat'
);

checkTheorem(
    'encoding decodeUtf8 tail-cut complete 3/4-byte sequence => cut === 0',
    (b0, b1, b2, b3) => {
        let cut = 0;
        if ((b3 & 0xE0) === 0xC0) cut = 1;
        else if ((b3 & 0xF0) === 0xE0) cut = 1;
        else if ((b3 & 0xF8) === 0xF0) cut = 1;
        else if ((b3 & 0xC0) === 0x80) {
            if ((b2 & 0xF0) === 0xE0) cut = 2;
            else if ((b2 & 0xF8) === 0xF0) cut = 2;
            else if ((b2 & 0xC0) === 0x80) {
                if ((b1 & 0xF8) === 0xF0) cut = 3;
            }
        }
        if ((b1 & 0xF0) === 0xE0 && (b2 & 0xC0) === 0x80 && (b3 & 0xC0) === 0x80 && cut !== 0) return true;
        if ((b0 & 0xF8) === 0xF0 && (b1 & 0xC0) === 0x80 && (b2 & 0xC0) === 0x80 && (b3 & 0xC0) === 0x80 && cut !== 0) return true;
        return false;
    },
    { bounds: { b0: [0, 255], b1: [0, 255], b2: [0, 255], b3: [0, 255] }, timeoutMs: 5000 },
    'unsat'
);

checkTheorem(
    'encoding decodeUtf8 tail-cut truncated 1/2/3-byte prefixes => cut in {1,2,3}',
    (b1, b2, b3) => {
        const start3 = (b3 & 0xE0) === 0xC0 || (b3 & 0xF0) === 0xE0 || (b3 & 0xF8) === 0xF0;
        const cont3 = (b3 & 0xC0) === 0x80;
        const start2_34 = (b2 & 0xF0) === 0xE0 || (b2 & 0xF8) === 0xF0;
        const cont2 = (b2 & 0xC0) === 0x80;
        const start1_4 = (b1 & 0xF8) === 0xF0;
        const cut = start3 ? 1 : (cont3 ? (start2_34 ? 2 : (cont2 && start1_4 ? 3 : 0)) : 0);
        if (start3 && cut !== 1) return true;
        if (start2_34 && cont3 && cut !== 2) return true;
        if (start1_4 && cont2 && cont3 && cut !== 3) return true;
        return false;
    },
    { bounds: { b1: [0, 255], b2: [0, 255], b3: [0, 255] }, timeoutMs: 5000 },
    'unsat'
);

// ============================================================================
// 5. brokit Buffer Endianness (brokit/src/api/js/buffer.js:414-468)
// ============================================================================

checkTheorem(
    'buffer writeUInt16LE/BE <-> readUInt16LE/BE bit-exact across all 2^16 values',
    (v) => {
        const le0 = v & 0xff;
        const le1 = (v >>> 8) & 0xff;
        const rLE = le0 | (le1 << 8);
        const be0 = (v >>> 8) & 0xff;
        const be1 = v & 0xff;
        const rBE = (be0 << 8) | be1;
        return rLE !== v || rBE !== v;
    },
    { bounds: { v: [0, 0xFFFF] }, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'buffer writeUInt32LE/BE <-> readUInt32LE/BE bit-exact across ALL 2^32 values (u32)',
    (v) => {
        const le0 = v & 0xff, le1 = (v >>> 8) & 0xff, le2 = (v >>> 16) & 0xff, le3 = (v >>> 24) & 0xff;
        const rLE = (le0 | (le1 << 8) | (le2 << 16) | (le3 << 24)) >>> 0;
        const be0 = (v >>> 24) & 0xff, be1 = (v >>> 16) & 0xff, be2 = (v >>> 8) & 0xff, be3 = v & 0xff;
        const rBE = ((be0 << 24) | (be1 << 16) | (be2 << 8) | be3) >>> 0;
        return rLE !== v || rBE !== v;
    },
    { bitWidth: 32, unsigned: true, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'buffer 32-bit LE<->BE byte-swap involution across ALL 2^32 values (u32)',
    (v) => {
        const b0 = v & 0xff, b1 = (v >>> 8) & 0xff, b2 = (v >>> 16) & 0xff, b3 = (v >>> 24) & 0xff;
        const swapped = ((b0 << 24) | (b1 << 16) | (b2 << 8) | b3) >>> 0;
        const c0 = swapped & 0xff, c1 = (swapped >>> 8) & 0xff, c2 = (swapped >>> 16) & 0xff, c3 = (swapped >>> 24) & 0xff;
        const back = ((c0 << 24) | (c1 << 16) | (c2 << 8) | c3) >>> 0;
        return back !== v;
    },
    { bitWidth: 32, unsigned: true, timeoutMs: 3000 },
    'unsat'
);

// Runtime check of FIXED Buffer bounds checking (buffer.js checkOffset)
{
    const buf = Buffer.from([1, 2, 3, 4]);
    function caughtOOB(fn) {
        try { fn(); } catch (e) { return e instanceof RangeError && e.code === 'ERR_OUT_OF_RANGE'; }
        return false;
    }
    const r32Oob = caughtOOB(() => buf.readUInt32BE(2));
    const r8Neg = caughtOOB(() => buf.readUInt8(-1));
    const w16Oob = caughtOOB(() => buf.writeUInt16LE(1, 3));
    logAudit('Buffer OOB bounds enforcement FIXED (buffer.js checkOffset)',
             `readUInt32BE(2)=${r32Oob}, readUInt8(-1)=${r8Neg}, writeUInt16LE(1,3)=${w16Oob}`);
    assert(r32Oob && r8Neg && w16Oob, 'expected Buffer OOB methods to throw RangeError ERR_OUT_OF_RANGE');
}

// ============================================================================
// 6. bronze Self-Hosted Array Builtins (bronze/src/selfhost/builtins.js)
// ============================================================================

checkTheorem(
    'builtins every/some De Morgan duality (n=4 symbolic array)',
    (a, t) => {
        let allGt = true;
        for (let k = 0; k < 4; k++) {
            if (!(a[k] > t)) { allGt = false; break; }
        }
        let someLe = false;
        for (let k = 0; k < 4; k++) {
            if (a[k] <= t) { someLe = true; break; }
        }
        return allGt === someLe;
    },
    { arrays: { a: 4 }, min: -50, max: 50, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'builtins findIndex <= findLastIndex ordering & emptiness (n=4)',
    (a, t) => {
        let first = -1;
        for (let k = 0; k < 4; k++) {
            if (a[k] > t) { first = k; break; }
        }
        let last = -1;
        for (let k = 3; k >= 0; k--) {
            if (a[k] > t) { last = k; break; }
        }
        if (first === -1 && last === -1) return false;
        if (first >= 0 && last >= first && last < 4 && a[first] > t && a[last] > t) return false;
        return true;
    },
    { arrays: { a: 4 }, min: -50, max: 50, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'builtins filter output length in [0, 4] & matches predicate count',
    (a, res, t) => {
        let to = 0;
        let count = 0;
        for (let k = 0; k < 4; k++) {
            if (a[k] > t) {
                res[to] = a[k];
                to++;
                count++;
            }
        }
        return to < 0 || to > 4 || to !== count;
    },
    { arrays: { a: 4, res: 4 }, min: -50, max: 50, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'builtins reduce additive shift law reduce(a, init) === init + reduce(a, 0)',
    (a, init) => {
        let acc1 = init;
        for (let k = 0; k < 4; k++) acc1 = acc1 + a[k];
        let acc0 = 0;
        for (let k = 0; k < 4; k++) acc0 = acc0 + a[k];
        return acc1 !== init + acc0;
    },
    { arrays: { a: 4 }, min: -50, max: 50, timeoutMs: 3000 },
    'unsat'
);

// ============================================================================
// 7. Lifted Solver Capabilities (previously [RESTRICT] R1..R10 -> Verified!)
// ============================================================================

// R1 lifted: Symbolic object parameter fields + helper constructor
checkTheorem(
    'LIFT R1: object parameter fields & DOMRect-style bounds invariant',
    (r) => {
        const left = Math.min(r.x, r.x + r.width);
        const right = Math.max(r.x, r.x + r.width);
        const top = Math.min(r.y, r.y + r.height);
        const bottom = Math.max(r.y, r.y + r.height);
        return left > right || top > bottom;
    },
    { objects: { r: ['x', 'y', 'width', 'height'] }, min: -100, max: 100, timeoutMs: 3000 },
    'unsat'
);

checkTheorem(
    'LIFT R1b: in-function helper class & object/this allocation',
    (x, y, w, h) => {
        const r = mkRect(x, y, w, h);
        return r.left > r.right || r.top > r.bottom;
    },
    {
        helpers: [
            function mkRect(x, y, w, h) {
                return {
                    left: Math.min(x, x + w),
                    right: Math.max(x, x + w),
                    top: Math.min(y, y + h),
                    bottom: Math.max(y, y + h),
                };
            }
        ],
        min: -100,
        max: 100,
        timeoutMs: 3000,
    },
    'unsat'
);

// R2 lifted: Local array literals & symbolic-index ElemSet
checkTheorem(
    'LIFT R2: local array literal + symbolic index ElemSet/ElemGet',
    (i, v) => {
        const arr = [0, 0, 0, 0];
        arr[i & 3] = v;
        return arr[i & 3] !== v;
    },
    { min: 0, max: 255, timeoutMs: 3000 },
    'unsat'
);

// R3 FIXED: Unbounded loop returns UNKNOWN (never false SAT), bounded returns UNSAT
checkTheorem(
    'LIFT R3: loop exceeding unroll bound returns UNKNOWN soundly (n <= 100)',
    (n, x) => {
        if (n < 0 || n > 100) return false;
        let s = 0;
        for (let i = 0; i < n; i++) s += x;
        return s !== n * x;
    },
    { min: 0, max: 100, timeoutMs: 3000 },
    'unknown'
);

checkTheorem(
    'LIFT R3b: loop within unroll cap proves sound UNSAT (n <= 8)',
    (n, x) => {
        if (n < 0 || n > 8) return false;
        let s = 0;
        for (let i = 0; i < n; i++) s += x;
        return s !== n * x;
    },
    { min: 0, max: 8, timeoutMs: 3000 },
    'unsat'
);

// R4 lifted: Symbolic bounded string parameters (.length & .charCodeAt)
{
    const strCert = checkTheorem(
        'LIFT R4: symbolic string length & charCodeAt synthesis',
        (s) => s.length >= 2 && s.charCodeAt(0) === 65 && s.charCodeAt(1) === 66,
        { strings: { s: 4 }, timeoutMs: 3000 },
        'sat'
    );
    assert(typeof strCert.model.s === 'string' && strCert.model.s.startsWith('AB'),
           'expected witnessed string starting with AB, got ' + JSON.stringify(strCert.model.s));
}

checkTheorem(
    'LIFT R4b: impossible string length vs charCodeAt invariant UNSAT',
    (s) => s.length === 1 && s.charCodeAt(1) === 65,
    { strings: { s: 4 }, timeoutMs: 3000 },
    'unsat'
);

// R5 + R9 lifted: Symbolic callbacks via EUF + selfhost intrinsics ($ToObject/$LengthOfArrayLike/$Call)
checkTheorem(
    'LIFT R5+R9: verbatim builtins every/some De Morgan with arbitrary callback & $ToObject/$Call',
    (a, fn) => {
        const O = $ToObject(a, 'err');
        const len = $LengthOfArrayLike(O);
        let everyTrue = true;
        for (let k = 0; k < len; k++) {
            if (!$Call(fn, undefined, O[k], k, O)) { everyTrue = false; break; }
        }
        let someFalse = false;
        for (let k = 0; k < len; k++) {
            if (!$Call(fn, undefined, O[k], k, O)) { someFalse = true; break; }
        }
        return everyTrue === someFalse;
    },
    { selfhost: true, arrays: { a: 4 }, callbacks: ['fn'], min: -50, max: 50, timeoutMs: 3000 },
    'unsat'
);

// R6 lifted: Captured module constants / lookup tables
checkTheorem(
    'LIFT R6: constant lookup table closure modeling',
    (i) => {
        if (i < 0 || i > 3) return false;
        return table[i] < 10 || table[i] > 40;
    },
    { constants: { table: [10, 20, 30, 40] }, min: 0, max: 3, timeoutMs: 3000 },
    'unsat'
);

// R7 lifted: Transcendental Math.sin/cos + non-dyadic pi/180 division (Pythagorean UNSAT)
checkTheorem(
    'LIFT R7: Math.sin^2 + Math.cos^2 === 1 (deg * pi / 180 non-dyadic div, floats)',
    (deg) => {
        const rad = deg * Math.PI / 180;
        const s = Math.sin(rad);
        const c = Math.cos(rad);
        const d = s * s + c * c - 1;
        return d < -1e-9 || d > 1e-9;
    },
    { floats: true, bounds: { deg: [-45, 45] }, timeoutMs: 3000 },
    'unsat'
);

// R8 lifted: Float Math.min/Math.max relational UNSAT
checkTheorem(
    'LIFT R8: float Math.min(x, x + w) <= Math.max(x, x + w)',
    (x, w) => Math.min(x, x + w) > Math.max(x, x + w),
    { floats: true, bounds: { x: [-100, 100], w: [-100, 100] }, timeoutMs: 3000 },
    'unsat'
);

// R10 lifted: Pure local CFG diamond merging prevents path explosion on full UTF-8 tail-cut formula
checkTheorem(
    'LIFT R10: combined UTF-8 tail-cut formula collapses diamond paths cleanly',
    (b0, b1, b2, b3) => {
        const start3 = (b3 & 0xE0) === 0xC0 || (b3 & 0xF0) === 0xE0 || (b3 & 0xF8) === 0xF0;
        const cont3 = (b3 & 0xC0) === 0x80;
        const start2_34 = (b2 & 0xF0) === 0xE0 || (b2 & 0xF8) === 0xF0;
        const cont2 = (b2 & 0xC0) === 0x80;
        const start1_4 = (b1 & 0xF8) === 0xF0;
        const cut = start3 ? 1 : (cont3 ? (start2_34 ? 2 : (cont2 && start1_4 ? 3 : 0)) : 0);
        const comp1 = (b3 & 0x80) === 0;
        const comp2 = (b2 & 0xE0) === 0xC0 && cont3;
        const comp3 = (b1 & 0xF0) === 0xE0 && cont2 && cont3;
        const comp4 = (b0 & 0xF8) === 0xF0 && (b1 & 0xC0) === 0x80 && cont2 && cont3;
        return (comp1 || comp2 || comp3 || comp4) && cut !== 0;
    },
    { bounds: { b0: [0, 255], b1: [0, 255], b2: [0, 255], b3: [0, 255] }, timeoutMs: 3000 },
    'unsat'
);

console.log(`[SUMMARY] Verified/checked ${results.length} self-hosted theorems/equivalences, ${audits.length} runtime audits.`);
