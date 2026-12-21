// End-to-end test for Pillar 3: bro.timeline content-addressed live world & app engine.
// Verifies live Box3D + SceneGraph + bro.table + JSON/TypedArray state capture & restore,
// BLAKE3 Merkle deduplication, structural diffs, counterfactual branch search, and
// tamper-checked binary delta sync across independent timelines.

assert(bro.timeline && bro.timeline.available === true, 'bro.timeline must be available');

// --- Setup live Box3D world, SceneGraph, bro.table, and JS/TypedArray state ---
const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
world.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.4 });
const crate = world.addBox({ mass: 2.0, position: [0, 2.0, 0], half: [0.5, 0.5, 0.5], friction: 0.4 });

const canvas = document.createElement('canvas');
canvas.width = 64;
canvas.height = 64;
const scene = canvas.getContext('scene');
const hero = scene.createMesh({
    name: 'hero',
    data: bro.mesh.box(1, 1, 1),
    position: [1, 2, 3],
    rotation: [0.1, 0.2, 0.3],
    scale: [1, 1, 1],
    color: [0.2, 0.6, 0.9, 1.0],
    roughness: 0.35,
});
const sun = scene.createLight({
    name: 'sun',
    type: 'directional',
    direction: [-0.3, -0.8, -0.5],
    color: [1.0, 0.95, 0.9],
    intensity: 1.5,
});

const inv = bro.table.create({ id: 'i32', name: 'string', hp: 'f32' });
inv.insertMany([
    { id: 1, name: 'knight', hp: 100 },
    { id: 2, name: 'drone', hp: 60 },
]);

let appState = { turn: 0, score: 10, flags: { shield: true } };
let weights = new Float32Array([1.5, -2.25, 0.75, 4.0]);

const tl = bro.timeline.create();
tl.trackDynamics('phys', world, [crate])
  .trackScene('gfx', scene)
  .trackTable('entities', inv)
  .trackState('app', () => appState, (s) => { appState = s; })
  .trackState('weights', () => weights, (w) => { weights = w; });

// --- 1. Initial checkpoint + BLAKE3 deduplication ---
const h0 = tl.checkpoint('t0');
assert(typeof h0 === 'string' && h0.length === 64, 'commit hash must be 64-char BLAKE3 hex');
const st0 = tl.stats();
assert(st0.commits === 1 && st0.uniqueBlobs === 5 && st0.dedupHits === 0,
    `expected 5 unique blobs at t0, got ${JSON.stringify(st0)}`);

// Second checkpoint with NO mutations: all 5 blobs deduplicated!
const h0dup = tl.checkpoint('t0-idle');
const st1 = tl.stats();
assert(st1.commits === 2 && st1.uniqueBlobs === 5 && st1.dedupHits === 5,
    `expected 100% blob dedup on idle checkpoint, got ${JSON.stringify(st1)}`);

// --- 2. Mutate all 5 tracks, checkpoint, and verify structural diff ---
world.applyImpulse(crate, [6.0, 0, 0], [0, 2.0, 0]);
for (let i = 0; i < 30; ++i) world.step(1 / 60, 4);
const posAfter = world.pose(crate);
assert(posAfter[0] > 0.5 && posAfter[1] < 1.8, `crate should have moved, got ${posAfter}`);

hero.position = [9, -4, 1.5];
hero.roughness = 0.85;
sun.intensity = 3.2;

inv.updateRow(0, { hp: 42 });
inv.insert({ id: 3, name: 'boss', hp: 500 });

appState = { turn: 5, score: 250, flags: { shield: false } };
weights = new Float32Array([9.0, 8.0, 7.0, 6.0]);

const h1 = tl.checkpoint('t1-mutated');
const d01 = tl.diff(h0, h1);
assert(!d01.identical, 'diff(h0, h1) must show changes');
assert(d01.tracks.phys.changed && d01.tracks.phys.changedBodies.length === 1 && d01.tracks.phys.changedBodies[0].posDist > 0.5,
    `expected dynamics structural diff, got ${JSON.stringify(d01.tracks.phys)}`);
assert(d01.tracks.gfx.changed && d01.tracks.gfx.changedNodes.length >= 2,
    `expected >= 2 changed scene nodes, got ${JSON.stringify(d01.tracks.gfx)}`);
assert(d01.tracks.entities.changed && d01.tracks.app.changed && d01.tracks.weights.changed,
    'table, app, and weights tracks must report changed');

// --- 3. Time-travel restore back to t0 (exact restoration across all 5 tracks!) ---
const res0 = tl.restore(h0);
assert(res0.restoredTracks === 5, `expected 5 restored tracks, got ${res0.restoredTracks}`);
const restoredPos = world.pose(crate);
assert(Math.abs(restoredPos[0]) < 1e-6 && Math.abs(restoredPos[1] - 2.0) < 1e-6,
    `crate pose not restored: ${restoredPos}`);
assert(Math.abs(hero.position[0] - 1) < 1e-6 && Math.abs(hero.roughness - 0.35) < 1e-6,
    `hero scene node not restored: pos=${hero.position} rough=${hero.roughness}`);
assert(Math.abs(sun.intensity - 1.5) < 1e-6, `sun intensity not restored: ${sun.intensity}`);
const rowsRestored = inv.query().toArray();
assert(rowsRestored.length === 2 && rowsRestored[0].hp === 100 && rowsRestored[1].name === 'drone',
    `bro.table not restored: ${JSON.stringify(rowsRestored)}`);
assert(appState.turn === 0 && appState.flags.shield === true, `appState not restored: ${JSON.stringify(appState)}`);
assert(weights instanceof Float32Array && weights.length === 4 && Math.abs(weights[1] - (-2.25)) < 1e-6,
    `TypedArray weights not restored: ${Array.from(weights)}`);

// Re-step from restored t0 with same impulse -> deterministic replay matches h1!
world.applyImpulse(crate, [6.0, 0, 0], [0, 2.0, 0]);
for (let i = 0; i < 30; ++i) world.step(1 / 60, 4);
const replayPos = world.pose(crate);
assert(Math.hypot(replayPos[0] - posAfter[0], replayPos[1] - posAfter[1], replayPos[2] - posAfter[2]) < 1e-4,
    `deterministic replay mismatch: ${replayPos} vs ${posAfter}`);

// --- 4. Counterfactual branch search (`exploreBranches`) over live Box3D ---
const targetX = 3.0;
const impulses = [2.0, 5.5, 9.0, 14.0];
const exp = tl.exploreBranches(h0, impulses.map((imp) => ({
    name: `imp_${imp}`,
    run() {
        world.applyImpulse(crate, [imp, 0, 0], [0, 2.0, 0]);
        for (let i = 0; i < 60; ++i) world.step(1 / 60, 4);
        const px = world.pose(crate)[0];
        return { score: Math.abs(px - targetX), meta: { finalX: px, imp } };
    },
})), { minimize: true, commitBest: true });

assert(exp.results.length === 4, 'expected 4 branch results');
assert(exp.best.score <= exp.results[1].score, 'best branch must have minimal error');
assert(Math.abs(world.pose(crate)[0] - exp.best.meta.finalX) < 1e-5,
    'commitBest:true must leave live world in winning branch state');

// Verify error propagation inside exploreBranches callback
let sawErr = false;
try {
    tl.exploreBranches(h0, [{ name: 'boom', run() { throw new RangeError('counterfactual_boom'); } }]);
} catch (e) {
    sawErr = (e instanceof RangeError && String(e.message).includes('counterfactual_boom'));
}
assert(sawErr, 'exploreBranches must propagate exceptions thrown in run()');

// --- 5. Wire delta sync (`exportDelta` / `applyDelta`) & BLAKE3 tamper rejection ---
const delta = tl.exportDelta({ target: exp.best.hash });
assert(delta instanceof Uint8Array && delta.byteLength > 100, 'delta must be non-empty Uint8Array');

const world2 = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
world2.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.4 });
const crate2 = world2.addBox({ mass: 2.0, position: [0, 2.0, 0], half: [0.5, 0.5, 0.5], friction: 0.4 });
let appState2 = {};
const tl2 = bro.timeline.create();
tl2.trackDynamics('phys', world2, [crate2])
   .trackState('app', () => appState2, (s) => { appState2 = s; });

// Tamper 1 byte in payload -> MUST reject and leave tl2 untouched!
const tampered = new Uint8Array(delta);
tampered[Math.floor(tampered.length * 0.35)] ^= 0x01;
let rejected = false;
try {
    tl2.applyDelta(tampered);
} catch (e) {
    rejected = String(e.message || e).toLowerCase().includes('mismatch') ||
               String(e.message || e).toLowerCase().includes('tamper') ||
               String(e.message || e).toLowerCase().includes('truncated');
}
assert(rejected, 'applyDelta MUST reject tampered delta packet');
assert(tl2.stats().commits === 0 && tl2.stats().uniqueBlobs === 0,
    'rejected tampered delta must not mutate destination timeline');

// Apply genuine delta -> restore winning branch onto replica world!
const applied = tl2.applyDelta(delta);
assert(applied.commitsAdded >= 2 && applied.blobsAdded >= 5, `unexpected applyDelta: ${JSON.stringify(applied)}`);
tl2.restore(exp.best.hash);
const replicaX = world2.pose(crate2)[0];
assert(Math.abs(replicaX - exp.best.meta.finalX) < 1e-5,
    `replica world X mismatch after delta sync: ${replicaX} vs ${exp.best.meta.finalX}`);

// --- 6. A delta made against history the receiver does not have is refused whole ---
{
    const tl3 = bro.timeline.create();
    const refused = (bytes, what) => {
        let msg = '';
        try { tl3.applyDelta(bytes); } catch (e) { msg = String(e.message || e); }
        assert(msg.includes(what), `applyDelta must refuse a delta whose ${what}: got '${msg}'`);
        assert(tl3.stats().commits === 0 && tl3.stats().uniqueBlobs === 0 && Object.keys(tl3.branches()).length <= 1,
            `a refused delta must not change the timeline: ${JSON.stringify(tl3.stats())}`);
    };
    // Commits whose parent the sender assumed the receiver knows.
    refused(tl.exportDelta({ target: exp.best.hash, knownHashes: [h0] }), 'neither the delta nor this timeline');
    // Commits whose blobs the sender assumed the receiver knows.
    const blobsAtH0 = Object.values(tl.diff(h0, h0).tracks).map((t) => t.hashA);
    assert(blobsAtH0.length >= 3, `expected the tracks' blob hashes: ${JSON.stringify(blobsAtH0)}`);
    refused(tl.exportDelta({ target: exp.best.hash, knownHashes: blobsAtH0, includeBranches: false }), 'needs blob');
    // tl2 has all of it, so the same incremental delta applies there.
    const inc = tl2.applyDelta(tl.exportDelta({ target: exp.best.hash, knownHashes: [h0] }));
    assert(inc.headHash === exp.best.hash, `incremental delta onto a replica that has h0: ${JSON.stringify(inc)}`);

    // An empty timeline (main branch tip "") exports a valid empty delta that applies
    // cleanly and leaves the receiver's history alone.
    let n3 = 1;
    tl3.trackState('n', () => ({ n: n3 }), (v) => { n3 = v.n; });
    const t3 = tl3.checkpoint('t3');
    const emptyDelta = bro.timeline.create().exportDelta();
    const appliedEmpty = tl3.applyDelta(emptyDelta);
    assert(appliedEmpty.commitsAdded === 0 && appliedEmpty.blobsAdded === 0,
        `empty delta round-trip failed: ${JSON.stringify(appliedEmpty)}`);
    assert(tl3.branches().main === t3 && tl3.head().hash === t3 && appliedEmpty.headHash === t3,
        `an empty delta must not reset main: ${JSON.stringify(tl3.branches())} head=${tl3.head().hash}`);
}

// --- 7. Branch updates from a delta only fast-forward ---
{
    let a = 0;
    const ta = bro.timeline.create();
    ta.trackState('a', () => ({ a }), (v) => { a = v.a; });
    const a1 = ta.checkpoint('a1');
    const tb = bro.timeline.create();
    tb.applyDelta(ta.exportDelta());
    assert(tb.branches().main === a1 && tb.head().hash === a1, `replica must take a1: ${JSON.stringify(tb.branches())}`);

    a = 2;
    const a2 = ta.checkpoint('a2');
    // tb is behind: its delta must not rewind ta's main or head.
    const stale = ta.applyDelta(tb.exportDelta());
    assert(ta.branches().main === a2 && ta.head().hash === a2 && stale.headHash === a2,
        `a stale delta rewound main: ${JSON.stringify(ta.branches())} head=${ta.head().hash}`);
    assert(Array.isArray(stale.branchesKept) && stale.branchesKept.length === 1 && stale.branchesKept[0] === 'main',
        `a stale tip that was not taken must be reported: ${JSON.stringify(stale)}`);
    // ta is ahead: its delta fast-forwards tb.
    const ff = tb.applyDelta(ta.exportDelta());
    assert(tb.branches().main === a2 && tb.head().hash === a2 && ff.branchesKept.length === 0,
        `fast-forward failed: ${JSON.stringify(ff)}`);

    // Diverged: each side keeps its own main and reports it.
    a = 3;
    const a3 = ta.checkpoint('a3');
    let b = 0;
    tb.trackState('b', () => ({ b }), (v) => { b = v.b; });
    b = 4;
    const b3 = tb.checkpoint('b3');
    const div = ta.applyDelta(tb.exportDelta());
    assert(ta.branches().main === a3 && ta.head().hash === a3 && div.branchesKept.includes('main'),
        `diverged main must be kept: ${JSON.stringify(div)} ${JSON.stringify(ta.branches())}`);
    assert(ta.knownHashes().includes(b3), 'the diverged commits are still stored');
}

console.log(`PASS test_timeline_world: dedupHits=${st1.dedupHits}, bestBranch=${exp.best.name} (x=${exp.best.meta.finalX.toFixed(3)}), deltaBytes=${delta.byteLength}, replicaX=${replicaX.toFixed(3)}`);
