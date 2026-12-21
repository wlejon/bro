// Test: bro.timeline 3-Way Merkle DAG Merge, Incremental Peer Sync via `knownHashes()`,
// and Rollback-Integrated `optimizeBranch()` with Live Box3D Analytical MPC!

const D = bro.dynamics;
const world = D.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
world.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.35 });
const puck = world.addBox({ mass: 1.0, position: [0, 0.4, 0], half: [0.4, 0.4, 0.4], friction: 0.35 });

let uiState = { theme: 'dark', score: 10 };
document.body.innerHTML = '<div id="hud"><span id="msg">Ready</span></div>';
const hud = document.getElementById('hud');

const tl = bro.timeline.create();
tl.trackDynamics('phys', world, [puck])
  .trackState('ui', () => uiState, (s) => { uiState = s; })
  .trackDom('hud', hud);

const hBase = tl.checkpoint('base');

// 1. Clean 3-way merge of disjoint tracks:
//    - Branch `phys_branch` steps physics only
//    - Branch `main` updates UI + DOM only
tl.branch('phys_branch', hBase);
tl.checkout('phys_branch');
world.applyImpulse(puck, [5.0, 0, 0]);
for (let i = 0; i < 20; ++i) world.step(1 / 60);
const physX = world.pose(puck)[0];
assert(physX > 0.5, `puck should have moved on phys_branch, got x=${physX}`);
const hPhys = tl.checkpoint('puck_pushed');

tl.checkout('main');
assert(Math.abs(world.pose(puck)[0]) < 1e-4, 'checkout main must reset puck to 0');
uiState = { theme: 'solar', score: 99 };
hud.querySelector('#msg').textContent = 'Merged HUD';
const hUi = tl.checkpoint('ui_updated');

const m1 = tl.merge('phys_branch');
assert(m1.merged === true && m1.fastForward === false && m1.conflicts.length === 0,
    `expected clean 3-way merge: ${JSON.stringify(m1)}`);
assert(m1.baseHash === hBase, `expected LCA ${hBase}, got ${m1.baseHash}`);
assert(m1.takenFromTheirs.includes('phys'), `expected phys taken from theirs: ${JSON.stringify(m1)}`);
// Live world MUST now have BOTH the moved puck AND the updated UI/DOM!
assert(Math.abs(world.pose(puck)[0] - physX) < 1e-5, 'merged world lost physics branch state');
assert(uiState.theme === 'solar' && uiState.score === 99, 'merged world lost main UI state');
assert(hud.querySelector('#msg').textContent === 'Merged HUD', 'merged world lost main DOM state');

// 2. Conflict detection (`strategy: 'fail'`) leaves live world untouched, then custom resolver wins!
const hMerged = m1.hash;
tl.branch('alt_ui', hMerged);
tl.checkout('alt_ui');
uiState = { theme: 'forest', score: 200 };
tl.checkpoint('alt_ui_change');

tl.checkout('main');
uiState = { theme: 'ocean', score: 150 };
const hMainOcean = tl.checkpoint('main_ui_change');

const conf = tl.merge('alt_ui', { strategy: 'fail' });
assert(conf.merged === false && conf.conflicts.length === 1 && conf.conflicts[0] === 'ui',
    `expected ui conflict: ${JSON.stringify(conf)}`);
assert(uiState.theme === 'ocean' && tl.head().hash === hMainOcean, 'failed merge must not mutate timeline');

let resolverSaw = '';
const resolved = tl.merge('alt_ui', {
    resolver(trackName, info) {
        resolverSaw = trackName;
        assert(info.baseHash && info.oursHash && info.theirsHash, 'resolver info missing hashes');
        return 'theirs';
    }
});
assert(resolved.merged === true && resolverSaw === 'ui' && uiState.theme === 'forest' && uiState.score === 200,
    `custom resolver merge failed: ${JSON.stringify(resolved)}`);

// 3. Incremental peer sync using `knownHashes()`
const peer = bro.timeline.create();
const fullPacket = tl.exportDelta();
peer.applyDelta(fullPacket);
const peerKnown = peer.knownHashes();
assert(peerKnown.length >= tl.stats().commits + tl.stats().uniqueBlobs,
    'peer.knownHashes() should include all synced commits and blobs');

// Add 1 more commit on sender -> incremental delta against peer.knownHashes() sends ONLY the new delta!
uiState = { theme: 'midnight', score: 300 };
const hLatest = tl.checkpoint('latest');
const incPacket = tl.exportDelta({ knownHashes: peerKnown });
assert(incPacket.byteLength < fullPacket.byteLength * 0.5,
    `incremental delta (${incPacket.byteLength}B) should be much smaller than full (${fullPacket.byteLength}B)`);
const incRes = peer.applyDelta(incPacket);
assert(incRes.commitsAdded === 1 && incRes.blobsAdded === 1 && incRes.headHash === hLatest,
    `incremental apply mismatch: ${JSON.stringify(incRes)}`);

// 4. Rollback-integrated `optimizeBranch` with live Box3D analytical MPC!
const opt = tl.optimizeBranch(hBase, 'mpc_push', () => {
    for (let i = 0; i < 6; ++i) world.step(1 / 60, 4);
    world.setVelocity(puck, [0.5, 0, 0], [0, 0, 0]);
    const mpc = bro.prob.createMpcFromWorld(
        world,
        [puck],
        (x, u) => 5 * ((x[0] - 0.9) * (x[0] - 0.9) + x[2] * x[2]) + 0.002 * (u[0] * u[0] + u[1] * u[1] + u[2] * u[2]),
        (x) => 40 * ((x[0] - 0.9) * (x[0] - 0.9) + x[2] * x[2]),
        {
            horizon: 14,
            dt: 1 / 30,
            substeps: 4,
            controlMode: 'force',
            uMin: [-25, 0, -25],
            uMax: [25, 0, 25],
        }
    );
    const sol = mpc.solve({ maxIters: 12 });
    for (let t = 0; t < sol.controls.length; ++t) {
        const u = sol.controls[t];
        world.applyForce(puck, [u[0], u[1], u[2]]);
        world.step(1 / 30, 4);
    }
    return { finalX: world.pose(puck)[0], initCost: sol.initialCost, finalCost: sol.finalCost };
}, { commit: true });

assert(opt.committed === true && opt.branch === 'mpc_push' &&
    Math.abs(opt.result.finalX - 0.9) < 0.08 && opt.result.finalCost < opt.result.initCost * 0.4,
    `optimizeBranch MPC did not reach target x=0.9: ${JSON.stringify(opt)}`);
assert(Math.abs(world.pose(puck)[0] - opt.result.finalX) < 1e-5, 'committed optimizeBranch must stay on optimized pose');

// 5. A merge records theirs as a second parent, so merging the same branch again
//    after it advanced uses the previous merge as the base and does not re-raise
//    conflicts already resolved.
{
    let X = 0, Y = 0;
    const storeDir = bro.app.cacheDir + '/test_timeline_merge_' + Date.now();
    const mt = bro.timeline.create({ storePath: storeDir });
    mt.trackState('x', () => ({ v: X }), (s) => { X = s.v; })
      .trackState('y', () => ({ v: Y }), (s) => { Y = s.v; });
    const mb = mt.checkpoint('base');
    mt.branch('feat', mb);
    mt.checkout('feat');
    X = 1;
    const f1 = mt.checkpoint('feat1');
    mt.checkout('main');
    Y = 1;
    mt.checkpoint('main1');
    const r1 = mt.merge('feat');
    assert(r1.merged && r1.takenFromTheirs.includes('x') && X === 1 && Y === 1, `first merge: ${JSON.stringify(r1)}`);
    assert(mt.history()[0].mergeParent === f1, `merge commit must record theirs: ${JSON.stringify(mt.history()[0])}`);
    assert(mt.merge('feat').upToDate === true, 'merging an already merged branch must be up to date');

    Y = 2;
    mt.checkpoint('main2');
    mt.checkout('feat');
    X = 2;
    const f2 = mt.checkpoint('feat2');
    mt.checkout('main');
    assert(X === 1 && Y === 2, `checkout main: X=${X} Y=${Y}`);
    const r2 = mt.merge('feat', { strategy: 'fail' });
    assert(r2.merged === true && r2.conflicts.length === 0 && r2.baseHash === f1,
        `second merge must use the first merge's theirs as base: ${JSON.stringify(r2)}`);
    assert(X === 2 && Y === 2, `second merge result: X=${X} Y=${Y}`);
    const mHead = mt.head().hash;

    // The export walks both parents, so a first-parent-only target still carries feat's commits.
    const fresh = bro.timeline.create();
    fresh.applyDelta(mt.exportDelta({ includeBranches: false }));
    assert(fresh.stats().commits === mt.stats().commits,
        `export must follow merge parents: ${fresh.stats().commits} vs ${mt.stats().commits}`);
    // A delta whose merge parent the receiver lacks is refused.
    let msg = '';
    try {
        bro.timeline.create().applyDelta(mt.exportDelta({ includeBranches: false, knownHashes: [f2] }));
    } catch (e) { msg = String(e.message || e); }
    assert(msg.includes('neither the delta nor this timeline'), `missing merge parent must be refused: '${msg}'`);

    // Merge commits persist and reload with their second parent.
    const reopened = bro.timeline.create({ storePath: storeDir });
    assert(reopened.stats().commits === mt.stats().commits, `reopened commits: ${JSON.stringify(reopened.stats())}`);
    const rh = reopened.history(mHead, 1)[0];
    assert(rh && rh.mergeParent === f2, `reopened merge commit lost its second parent: ${JSON.stringify(rh)}`);
}

// 6. exploreBranches / optimizeBranch never overwrite an existing branch that has moved,
//    and a throwing candidate leaves the caller's branch and state at fromRef.
{
    let S = 0;
    const et = bro.timeline.create();
    et.trackState('s', () => ({ v: S }), (v) => { S = v.v; });
    const e0 = et.checkpoint('e0');
    S = 5;
    const e1 = et.checkpoint('e1');
    let msg = '';
    try {
        et.exploreBranches(e0, [{ name: 'main', run() { S = 9; return 0; } }]);
    } catch (e) { msg = String(e.message || e); }
    assert(msg.includes('main'), `exploreBranches must refuse to reset branch main: '${msg}'`);
    assert(et.branches().main === e1 && et.head().hash === e1 && S === 5, 'refused exploreBranches must not mutate');
    msg = '';
    try {
        et.optimizeBranch(e0, 'main', () => { S = 9; });
    } catch (e) { msg = String(e.message || e); }
    assert(msg.includes('main'), `optimizeBranch must refuse to reset branch main: '${msg}'`);
    assert(et.branches().main === e1 && et.head().hash === e1 && S === 5, 'refused optimizeBranch must not mutate');
    msg = '';
    try {
        et.exploreBranches(e0, [{ name: 'a', run() { return 1; } }, { name: 'a', run() { return 2; } }]);
    } catch (e) { msg = String(e.message || e); }
    assert(msg.includes('a'), `duplicate candidate names must be refused: '${msg}'`);

    msg = '';
    try {
        et.exploreBranches(e0, [{ name: 'ok', run() { S = 1; return 1; } },
                                { name: 'bad', run() { S = 7; throw new Error('cand_boom'); } }]);
    } catch (e) { msg = String(e.message || e); }
    assert(msg.includes('cand_boom'), `run() exception must propagate: '${msg}'`);
    assert(et.head().branch === 'main' && et.head().hash === e0 && S === 0,
        `a throwing candidate must restore the caller's branch and fromRef: ${JSON.stringify(et.head())} S=${S}`);
    assert(et.branches().main === e1, 'a throwing candidate must not move main');
}

console.log(
    `PASS test_timeline_merge_sync: merge3Way=ok, conflictResolved=ok, ` +
    `delta(${fullPacket.byteLength}B -> inc ${incPacket.byteLength}B), ` +
    `optimizeBranch(x=${opt.result.finalX.toFixed(3)})`
);
