// Whole-Library Three.js r160 Compositional Proof Ledger, Call Graph & SIMD-JIT Frontier Sweeper
// Powered by bro.table + GraphIndex + TableTimeline + Arrow IPC + bro.solveWithCert/bro.prove

const fs = require('fs');
const q = bro.table;

assert(typeof q === 'object' && typeof q.create === 'function', 'bro.table available');
assert(typeof q.createGraph === 'function', 'bro.table.createGraph available');
assert(typeof q.createTimeline === 'function', 'bro.table.createTimeline available');

// bronze's oracle copy (bench/realworld/vendor/three.module.js links to it),
// read from the sibling checkout: a build that fetched bronze has none.
const THREE_PATH = require('path').resolve(bro.appDir, '../../../bronze/tests/oracle/threejs/three.module.js');
if (!fs.existsSync(THREE_PATH)) skipTest('no ../bronze checkout with tests/oracle/threejs/three.module.js');
else runLedger();

function runLedger() {
const srcText = fs.readFileSync(THREE_PATH, 'utf-8');
const lines = srcText.split('\n');
assert(lines.length > 50000, 'loaded full Three.js r160 bundle: ' + lines.length + ' lines');

function fnv1a32(str) {
    let h = 0x811c9dc5;
    for (let i = 0; i < str.length; i++) {
        h ^= str.charCodeAt(i);
        h = Math.imul(h, 0x01000193);
    }
    return h >>> 0;
}

function classifySymbol(owner, name) {
    const k = (owner + '.' + name).toLowerCase();
    if (owner === 'global' && (name === 'clamp' || name === 'euclideanModulo' || name === 'lerp' ||
        name === 'smoothstep' || name === 'smootherstep' || name === 'isPowerOfTwo' ||
        name === 'mapLinear' || name === 'inverseLerp' || name === 'pingpong' || name === 'damp')) {
        return 'math_utils';
    }
    if (/vector|matrix|quaternion|euler|color|spherical|cylindrical|math/.test(k)) return 'math';
    if (/box3|box2|sphere|plane|ray|frustum|triangle|line3|geometry/.test(k)) return 'geometry';
    if (/webgl|shader|material|renderer|light|shadow|camera/.test(k)) return 'render';
    return 'other';
}

// ============================================================================
// Part A: Index all functions/classes & intra-library call graph of three.module.js
// ============================================================================

const tIndex0 = Date.now();
const fnRows = [];
const symToId = new Map();
let currentClass = 'global';
let braceDepth = 0;
let classDepth = -1;

for (let i = 0; i < lines.length; i++) {
    const ln = lines[i];
    const trimmed = ln.trim();
    if (!trimmed || trimmed.startsWith('//') || trimmed.startsWith('*') || trimmed.startsWith('/*')) {
        continue;
    }

    const clsM = /^class\s+([A-Za-z_$][A-Za-z0-9_$]*)/.exec(trimmed);
    if (clsM && braceDepth === 0) {
        currentClass = clsM[1];
        classDepth = braceDepth + 1;
    }

    if (braceDepth === 0) {
        const fnM = /^function\s+([A-Za-z_$][A-Za-z0-9_$]*)\s*\(([^)]*)\)/.exec(trimmed);
        if (fnM) {
            const name = fnM[1];
            const params = fnM[2].trim() ? fnM[2].split(',').length : 0;
            const id = fnRows.length;
            const cat = classifySymbol('global', name);
            const snippet = lines.slice(i, Math.min(i + 20, lines.length)).join('\n');
            fnRows.push({
                id,
                name,
                owner: 'global',
                kind: 'function',
                line: i + 1,
                lines: 0,
                params,
                sourceHash: fnv1a32(snippet),
                category: cat,
                _start: i,
                _end: Math.min(i + 20, lines.length),
            });
            if (!symToId.has(name)) symToId.set(name, id);
        }
    } else if (currentClass !== 'global' && braceDepth === classDepth) {
        const methM = /^(?:static\s+)?([A-Za-z_$][A-Za-z0-9_$]*)\s*\(([^)]*)\)\s*\{$/.exec(trimmed);
        if (methM && methM[1] !== 'if' && methM[1] !== 'for' && methM[1] !== 'while' &&
            methM[1] !== 'switch' && methM[1] !== 'catch' && methM[1] !== 'constructor') {
            const name = methM[1];
            const qual = currentClass + '.' + name;
            const params = methM[2].trim() ? methM[2].split(',').length : 0;
            const id = fnRows.length;
            const cat = classifySymbol(currentClass, name);
            const snippet = lines.slice(i, Math.min(i + 15, lines.length)).join('\n');
            fnRows.push({
                id,
                name: qual,
                owner: currentClass,
                kind: 'method',
                line: i + 1,
                lines: 0,
                params,
                sourceHash: fnv1a32(snippet),
                category: cat,
                _start: i,
                _end: Math.min(i + 15, lines.length),
            });
            if (!symToId.has(name)) symToId.set(name, id);
            if (!symToId.has(qual)) symToId.set(qual, id);
        }
    }

    for (let k = 0; k < ln.length; k++) {
        const ch = ln[k];
        if (ch === '{') braceDepth++;
        else if (ch === '}') {
            braceDepth = Math.max(0, braceDepth - 1);
            if (currentClass !== 'global' && braceDepth < classDepth) {
                currentClass = 'global';
                classDepth = -1;
            }
        }
    }
}

for (let i = 0; i < fnRows.length; i++) {
    const nextLine = (i + 1 < fnRows.length) ? fnRows[i + 1].line : lines.length;
    const span = Math.max(1, Math.min(nextLine - fnRows[i].line, 120));
    fnRows[i].lines = span;
    fnRows[i]._end = Math.min(fnRows[i]._start + span, lines.length);
}

const functionsTbl = q.create({
    id: 'i32',
    name: 'string',
    owner: 'dict',
    kind: 'dict',
    line: 'i32',
    lines: 'i32',
    params: 'i32',
    sourceHash: 'u32',
    category: 'dict',
});

functionsTbl.insertMany(fnRows.map((r) => ({
    id: r.id,
    name: r.name,
    owner: r.owner,
    kind: r.kind,
    line: r.line,
    lines: r.lines,
    params: r.params,
    sourceHash: r.sourceHash,
    category: r.category,
})));
functionsTbl.createIndex('id');

// Extract intra-library call edges (calls among indexed symbols & methods)
const edgeSrc = [];
const edgeDst = [];
const edgeW = [];
const edgeSeen = new Set();
const callRe = /\b([A-Za-z_$][A-Za-z0-9_$]*)\s*\(/g;

for (let i = 0; i < fnRows.length; i++) {
    const r = fnRows[i];
    const body = lines.slice(r._start + 1, r._end).join('\n');
    callRe.lastIndex = 0;
    let m;
    while ((m = callRe.exec(body)) !== null) {
        const callee = m[1];
        if (callee === r.name || callee === 'if' || callee === 'for' || callee === 'while' ||
            callee === 'return' || callee === 'Math') {
            continue;
        }
        const targetId = (r.owner !== 'global' && symToId.has(r.owner + '.' + callee))
            ? symToId.get(r.owner + '.' + callee)
            : symToId.get(callee);
        if (targetId !== undefined && targetId !== r.id) {
            const key = r.id * 100000 + targetId;
            if (!edgeSeen.has(key)) {
                edgeSeen.add(key);
                edgeSrc.push(r.id);
                edgeDst.push(targetId);
                edgeW.push(1.0);
            }
        }
    }
}

const edgesTbl = q.create({ src: 'i32', dst: 'i32', w: 'f32' });
edgesTbl.insertMany({
    src: new Int32Array(edgeSrc),
    dst: new Int32Array(edgeDst),
    w: new Float32Array(edgeW),
});

const graph = q.createGraph(edgesTbl, {
    srcCol: 'src',
    dstCol: 'dst',
    weightCol: 'w',
    directed: true,
    buildReverse: true,
});

const sccTbl = graph.connectedComponents({ weak: false });
const sccGroups = sccTbl.query().groupBy('component_id').agg({ sz: q.count() }).toArray();
const clampId = symToId.get('clamp');
assert(clampId !== undefined, 'clamp symbol indexed in Three.js');
const clampCallers = graph.bfs([clampId], { reverse: true, maxDepth: 4 });
const indexMs = Date.now() - tIndex0;

console.log(`[LEDGER-GRAPH] lines=${lines.length} | symbols=${functionsTbl.stats().rowCount} | edges=${edgesTbl.stats().rowCount} | graphNodes=${graph.nodeCount} | sccs=${sccGroups.length} | clampReverseCone=${clampCallers.stats().rowCount} | ms=${indexMs}`);
assert(functionsTbl.stats().rowCount >= 500, 'indexed 500+ Three.js functions/methods');
assert(edgesTbl.stats().rowCount >= 500, 'extracted 500+ intra-library call edges');
assert(clampCallers.stats().rowCount >= 2, 'clamp has reverse callers in call graph');

// ============================================================================
// Part B: Compositional Proof Ledger + Arrow IPC / .brotable + Timeline Diff
// ============================================================================

const proofsTbl = q.create({
    proofId: 'i32',
    fnId: 'i32',
    fnName: 'string',
    theorem: 'string',
    status: 'dict',
    solveMs: 'f64',
    witness: 'string',
    certHash: 'string',
    sourceHash: 'u32',
});

const ledgerSpecs = [
    {
        sym: 'clamp',
        theorem: 'min <= max => result in [min, max]',
        fn: (v, min, max) => min <= max && (Math.max(min, Math.min(max, v)) < min || Math.max(min, Math.min(max, v)) > max),
        opts: { bounds: { v: [-1000, 1000], min: [-1000, 1000], max: [-1000, 1000] }, timeoutMs: 2000 },
    },
    {
        sym: 'isPowerOfTwo',
        theorem: 'negative signed i32 counterexample',
        fn: (v) => v < 0 && ((v & (v - 1)) === 0 && v !== 0),
        opts: { min: -2147483648, max: 2147483647, bitWidth: 32, timeoutMs: 2000 },
    },
    {
        sym: 'euclideanModulo',
        theorem: 'm > 0 (1..16, 16-bit) => r in [0, m)',
        fn: (n, m) => { if (m <= 0) return false; const r = ((n % m) + m) % m; return r < 0 || r >= m; },
        opts: { bounds: { n: [-100, 100], m: [1, 16] }, bitWidth: 16, timeoutMs: 2000 },
    },
    {
        sym: 'pingpong',
        theorem: 'L = 5, 16-bit => result in [0, 5]',
        fn: (x) => { const L = 5, d = 10; const r = L - Math.abs((((x % d) + d) % d) - L); return r < 0 || r > L; },
        opts: { bounds: { x: [-500, 500] }, bitWidth: 16, timeoutMs: 2000 },
    },
    {
        sym: 'lerp',
        theorem: 'float exact convex hull (x <= y, t in [0,1])',
        fn: (x, y, t) => x <= y && (((1 - t) * x + t * y) < x || ((1 - t) * x + t * y) > y),
        opts: { floats: true, bounds: { x: [-100, 100], y: [-100, 100], t: [0, 1] }, timeoutMs: 2000 },
    },
    {
        sym: 'smootherstep',
        theorem: 'float poly in [-1e-12, 1+1e-11] on [0,1]',
        fn: (t) => { const r = t * t * t * (t * (t * 6 - 15) + 10); return r < -1e-12 || r > 1 + 1e-11; },
        opts: { floats: true, bounds: { t: [0, 1] }, timeoutMs: 2000 },
    },
    {
        sym: 'Box3.clampPoint',
        theorem: '3D nearest-point optimality',
        fn: (ax0, ay0, az0, ax1, ay1, az1, px, py, pz, qx, qy, qz) => {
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
            return ((cx - px) * (cx - px) + (cy - py) * (cy - py) + (cz - pz) * (cz - pz)) >
                   ((qx - px) * (qx - px) + (qy - py) * (qy - py) + (qz - pz) * (qz - pz));
        },
        opts: {
            bounds: {
                ax0: [-20, 20], ay0: [-20, 20], az0: [-20, 20],
                ax1: [-20, 20], ay1: [-20, 20], az1: [-20, 20],
                px: [-20, 20], py: [-20, 20], pz: [-20, 20],
                qx: [-20, 20], qy: [-20, 20], qz: [-20, 20],
            },
            timeoutMs: 2000,
        },
    },
    {
        sym: 'Vector3.crossVectors',
        theorem: 'cross(a, b) === -cross(b, a)',
        fn: (ax, ay, az, bx, by, bz) => {
            const cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
            const dx = by * az - bz * ay, dy = bz * ax - bx * az, dz = bx * ay - by * ax;
            if (cx !== -dx) return true;
            if (cy !== -dy) return true;
            if (cz !== -dz) return true;
            return false;
        },
        opts: { bounds: { ax: [-50, 50], ay: [-50, 50], az: [-50, 50], bx: [-50, 50], by: [-50, 50], bz: [-50, 50] }, timeoutMs: 2000 },
    },
];

for (let i = 0; i < ledgerSpecs.length; i++) {
    const sp = ledgerSpecs[i];
    const fnId = symToId.has(sp.sym) ? symToId.get(sp.sym) : -1;
    const cert = bro.solveWithCert(sp.fn, sp.opts);
    const sHash = fnId >= 0 ? fnRows[fnId].sourceHash : 0;
    const w = cert.sat ? JSON.stringify(cert.model) : '';
    const ch = fnv1a32(sp.sym + ':' + sp.theorem + ':' + cert.status + ':' + w).toString(16);
    proofsTbl.insert({
        proofId: i,
        fnId,
        fnName: sp.sym,
        theorem: sp.theorem,
        status: cert.status,
        solveMs: cert.solveTimeMs || 0,
        witness: w,
        certHash: '0x' + ch,
        sourceHash: sHash,
    });
}

const statusSummary = proofsTbl.query().groupBy('status').agg({
    cnt: q.count(),
    totalMs: q.sum('solveMs'),
}).toArray();
console.log('[LEDGER-SUMMARY] ' + JSON.stringify(statusSummary));

// Round-trip via Arrow IPC and native .brotable bytes
const arrowBytes = proofsTbl.toArrowIpc();
const arrowBack = q.fromArrowIpc(arrowBytes);
assert(arrowBack.stats().rowCount === ledgerSpecs.length, 'Arrow IPC proof ledger round-trip exact');
const broBytes = proofsTbl.toBytes({ compress: true });
const broBack = q.fromBytes(broBytes);
assert(broBack.stats().rowCount === ledgerSpecs.length, 'Compressed .brotable proof ledger round-trip exact');

// Incremental timeline + reverse-cone invalidation (editing euclideanModulo invalidates it + pingpong)
const euclidId = symToId.get('euclideanModulo');
assert(euclidId !== undefined, 'euclideanModulo indexed');
const euclidCallers = graph.bfs([euclidId], { reverse: true, maxDepth: 4 });
const tl = q.createTimeline(proofsTbl, { keyframeInterval: 16 });
tl.commitSnapshot(1);
const invalidatedSet = new Set();
for (const nid of euclidCallers.columnArray('node_id')) invalidatedSet.add(Number(nid));
invalidatedSet.add(euclidId);
for (let i = 0; i < ledgerSpecs.length; i++) {
    const fnId = symToId.has(ledgerSpecs[i].sym) ? symToId.get(ledgerSpecs[i].sym) : -1;
    if (invalidatedSet.has(fnId)) {
        proofsTbl.updateRow(i, { status: 'stale' });
    }
}
tl.commitSnapshot(2);
const diff = tl.diff(1, 2);
assert(diff.modified.length === 2, 'incremental invalidation hit exact 2-node cone (euclideanModulo + pingpong); got ' + diff.modified.length);
assert(diff.modified.length < ledgerSpecs.length, 'unaffected proofs preserved cleanly in cache');
console.log(`[LEDGER-CACHE] arrowBytes=${arrowBytes.byteLength} | broBytes=${broBytes.byteLength} | invalidated=${diff.modified.length}/${ledgerSpecs.length}`);

// ============================================================================
// Part C: 65,536-Box SIMD-JIT Float Frontier Sweeper (bro.table -> SMT)
// ============================================================================

const N_BOXES = 65536; // 16 full 4096-row bro.table chunks
const loArr = new Float64Array(N_BOXES);
const hiArr = new Float64Array(N_BOXES);
const idxArr = new Int32Array(N_BOXES);
for (let i = 0; i < N_BOXES; i++) {
    idxArr[i] = i;
    loArr[i] = i / N_BOXES;
    hiArr[i] = (i + 1) / N_BOXES;
}

const frontierTbl = q.create({ id: 'i32', lo: 'f64', hi: 'f64' });
frontierTbl.insertMany({ id: idxArr, lo: loArr, hi: hiArr });

const tSweep0 = Date.now();
// Conservative polynomial interval enclosure on t in [lo, hi] subset [0, 1] for
// smootherstep(t) = t^3 * (6*t^2 - 15*t + 10):
// Since 6*t^2 - 15*t + 10 >= 1 when t in [0, 1], sound upper enclosure is:
//   hi^3 * (6 * hi^2 - 15 * lo + 10) + 1e-14
const loC = q.col('lo');
const hiC = q.col('hi');
const outLoExpr = loC.mul(loC).mul(loC).mul(loC.mul(loC).mul(6).sub(hiC.mul(15)).add(10)).sub(1e-14);
const outHiExpr = hiC.mul(hiC).mul(hiC).mul(hiC.mul(hiC).mul(6).sub(loC.mul(15)).add(10)).add(1e-14);

const derived = frontierTbl.materializeDerived([
    { name: 'outLo', type: 'f64', expr: outLoExpr },
    { name: 'outHi', type: 'f64', expr: outHiExpr },
], { jit: true });

const suspects = derived.query().where(q.or(q.lt('outLo', 0), q.gt('outHi', 1))).run();
const sweepMs = Date.now() - tSweep0;
const suspectCount = suspects.stats().rowCount;
const prunedPct = ((1.0 - suspectCount / N_BOXES) * 100.0).toFixed(2);
console.log(`[FRONTIER-SIMD] boxes=${N_BOXES} | suspects=${suspectCount} | pruned=${prunedPct}% | sweepMs=${sweepMs}`);
assert(suspectCount > 0 && suspectCount < N_BOXES * 0.05, 'SIMD-JIT pruned >95% of 65536 boxes');

// Escalate last surviving boundary box to SMT solver (catches exact overshoot bug!)
const lastSuspectRows = suspects.query().orderBy('id', 'desc').limit(1).toArray();
const topBox = lastSuspectRows[0];
const escalated = bro.solveWithCert(
    (t) => t * t * t * (t * (t * 6 - 15) + 10) > 1,
    { floats: true, bounds: { t: [topBox.lo, topBox.hi] }, timeoutMs: 2000 }
);
console.log(`[FRONTIER-SMT] escalatedBox=[${topBox.lo}, ${topBox.hi}] | status=${escalated.status} | witness=${JSON.stringify(escalated.model)}`);
assert(escalated.sat === true, 'SMT escalation nailed IEEE-754 overshoot inside surviving box');
}
