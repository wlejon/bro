// Test: Unified Content-Addressed Rollback Networking (`timeline.createRollbackSession`)
// 1. Two Box3D + UI + Entity peers run 20 frames with delayed/mispredicted remote
//    inputs -> CAS rollback + resimulation -> exact BLAKE3 Merkle convergence + dedupHits
// 2. O(log N) Cryptographic Desync Bisection (`bisectDesync`) pinpointing exact frame
//    AND structural `timeline.diff()` pinpointing exact diverged physics body!
// 3. Tamper-checked incremental mid-match late join (`exportJoinDelta` / `applyJoinDelta`)
// 4. Non-conflicting 3-way track reconciliation (`reconcileBranch`)

function makePeer(localPlayerId) {
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], deterministic: true });
    world.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.3 });
    const p0 = world.addBox({ mass: 1.0, position: [-1.0, 0.4, 0], half: [0.4, 0.4, 0.4], friction: 0.3 });
    const p1 = world.addBox({ mass: 1.0, position: [ 1.0, 0.4, 0], half: [0.4, 0.4, 0.4], friction: 0.3 });
    let hud = { score: 0, msg: 'match' };

    const tl = bro.timeline.create();
    tl.trackDynamics('phys', world, [p0, p1])
      .trackState('hud', () => hud, (v) => { hud = v; });

    const tick = (inputs, frame) => {
        if (inputs[0] === 1) world.applyImpulse(p0, [0.8, 0, 0]);
        else if (inputs[0] === -1) world.applyImpulse(p0, [-0.8, 0, 0]);
        if (inputs[1] === 1) world.applyImpulse(p1, [0.8, 0, 0]);
        else if (inputs[1] === -1) world.applyImpulse(p1, [-0.8, 0, 0]);
        world.step(1 / 60);
    };

    const rb = tl.createRollbackSession(tick, { playerCount: 2, localPlayerId, maxRollbackFrames: 64 });
    return { world, p0, p1, tl, rb, getHud: () => hud, setHud: (v) => { hud = v; } };
}

// ---------------------------------------------------------------------------
// 1. Mispredicted Remote Input -> CAS Rollback & Exact BLAKE3 Convergence
// ---------------------------------------------------------------------------
const peerA = makePeer(0);
const peerB = makePeer(1);
assert(peerA.rb.frameHash(0) === peerB.rb.frameHash(0), 'frame 0 BLAKE3 hash must match');

const inputsP0 = Array.from({ length: 20 }, (_, i) => (i >= 3 && i <= 9) ? 1 : (i >= 14 ? -1 : 0));
const inputsP1 = Array.from({ length: 20 }, (_, i) => (i >= 5 && i <= 11) ? -1 : (i >= 15 ? 1 : 0));

// Simulate with 3-frame network latency between peers
const delay = 3;
for (let f = 1; f <= 20; ++f) {
    peerA.rb.advanceFrame(inputsP0[f - 1]);
    peerB.rb.advanceFrame(inputsP1[f - 1]);
    if (f > delay) {
        const df = f - delay;
        peerA.rb.receiveRemoteInput(df, 1, inputsP1[df - 1]);
        peerB.rb.receiveRemoteInput(df, 0, inputsP0[df - 1]);
    }
}
// Deliver final delayed packets
for (let df = 20 - delay + 1; df <= 20; ++df) {
    peerA.rb.receiveRemoteInput(df, 1, inputsP1[df - 1]);
    peerB.rb.receiveRemoteInput(df, 0, inputsP0[df - 1]);
}

const stA = peerA.rb.stats();
const stB = peerB.rb.stats();
assert(stA.rollbackCount >= 1 && stB.rollbackCount >= 1, 'expected rollbacks from delayed inputs');
assert(stA.dedupHits > 10, `expected BLAKE3 CAS blob deduplication on unchanged hud track, got ${stA.dedupHits}`);
assert(peerA.rb.frameHash(20) === peerB.rb.frameHash(20),
    `Peers failed to converge after rollback: A=${peerA.rb.frameHash(20)} vs B=${peerB.rb.frameHash(20)}`);
assert(Math.abs(peerA.world.pose(peerA.p0)[0] - peerB.world.pose(peerB.p0)[0]) < 1e-6, 'p0 pose must match');

// ---------------------------------------------------------------------------
// 2. O(log N) Cryptographic Desync Bisection + Structural Body Diff
// ---------------------------------------------------------------------------
const desyncA = makePeer(0);
const desyncB = makePeer(1);
for (let f = 1; f <= 20; ++f) {
    const ins = [f % 3 === 0 ? 1 : 0, f % 4 === 0 ? -1 : 0];
    desyncA.rb.advanceFrame(ins);
    if (f === 12) {
        // Inject a silent 1-body desync ONLY on Peer B at frame 12!
        desyncB.world.applyImpulse(desyncB.p1, [0.0, 0.0, 2.5]);
    }
    desyncB.rb.advanceFrame(ins);
}

const bisect = desyncA.rb.bisectDesync((f) => desyncB.rb.frameHash(f));
assert(bisect.desynced === true && bisect.firstBadFrame === 12 && bisect.lastGoodFrame === 11,
    `bisectDesync missed exact frame 12: ${JSON.stringify(bisect)}`);
assert(bisect.queriesUsed <= 7, `expected O(log N) <= 7 queries, used ${bisect.queriesUsed}`);

// Pull Peer B's divergent commit into Peer A's timeline to run exact structural diff!
const bDelta = desyncB.tl.exportDelta({ knownHashes: desyncA.tl.knownHashes(), target: bisect.peerHash, includeBranches: false });
desyncA.tl.applyDelta(bDelta);
const diff = desyncA.tl.diff(bisect.localHash, bisect.peerHash);
assert(diff.identical === false && diff.tracks.phys.changed === true && diff.tracks.hud.changed === false,
    'diff must isolate phys track as changed and hud as unchanged');
assert(diff.tracks.phys.changedBodies.length === 1 && diff.tracks.phys.changedBodies[0].bodyId === desyncA.p1,
    `diff must pinpoint exact diverged body p1 (${desyncA.p1}), got ${JSON.stringify(diff.tracks.phys.changedBodies)}`);

// ---------------------------------------------------------------------------
// 3. Mid-Match Late Join (`exportJoinDelta` / `applyJoinDelta`) + Tamper Rejection
// ---------------------------------------------------------------------------
const latePeer = makePeer(0);
const joinPkt = peerA.rb.exportJoinDelta(latePeer.tl.knownHashes());

// Tamper test: flipping 1 byte in delta must throw and leave latePeer untouched
const badBytes = new Uint8Array(joinPkt.delta);
badBytes[badBytes.length - 12] ^= 0xFF;
let tamperCaught = false;
try {
    latePeer.rb.applyJoinDelta({ ...joinPkt, delta: badBytes });
} catch (e) {
    tamperCaught = true;
}
assert(tamperCaught === true, 'tampered join delta MUST be rejected');
assert(latePeer.rb.stats().currentFrame === 0, 'failed join delta must not mutate destination');

// Clean late join
const joined = latePeer.rb.applyJoinDelta(joinPkt);
assert(joined.currentFrame === 20 && joined.headHash === peerA.rb.frameHash(20), 'latePeer head hash must match');
assert(Math.abs(latePeer.world.pose(latePeer.p0)[0] - peerA.world.pose(peerA.p0)[0]) < 1e-6, 'latePeer live Box3D pose must match');

// Continue lockstep from frame 21
const a21 = peerA.rb.advanceFrame([1, -1]);
const c21 = latePeer.rb.advanceFrame([1, -1]);
assert(a21.hash === c21.hash, 'latePeer must stay bit-exact in lockstep after join');

// ---------------------------------------------------------------------------
// 4. Non-Conflicting 3-Way Track Reconciliation (`reconcileBranch`)
// ---------------------------------------------------------------------------
const baseH = peerA.rb.frameHash(21);
peerA.tl.branch('remote_hud', baseH);
peerA.tl.checkout('remote_hud');
peerA.setHud({ score: 500, msg: 'remote_chat' });
peerA.tl.checkpoint('hud_edit');

peerA.tl.checkout('main');
peerA.rb.advanceFrame([1, 0]); // advances physics only on main
const merged = peerA.rb.reconcileBranch('remote_hud');
assert(merged.merged === true && merged.conflicts.length === 0, `expected clean 3-way reconcile: ${JSON.stringify(merged)}`);
assert(peerA.getHud().score === 500 && peerA.getHud().msg === 'remote_chat', 'reconciled HUD state missing');

// ---------------------------------------------------------------------------
// 5. Peer hashes are compared only once a frame and every frame before it are
//    confirmed for all players (3 players: one input still predicted must not
//    flag a desync), and rejected calls leave the session unchanged.
// ---------------------------------------------------------------------------
function makeCounterSession(localPlayerId) {
    let st = { v: [0, 0, 0] };
    const t = bro.timeline.create();
    t.trackState('st', () => st, (v) => { st = v; });
    const tick = (inputs) => {
        st = { v: st.v.map((x, p) => x * 3 + inputs[p] + p) };
    };
    return t.createRollbackSession(tick, { playerCount: 3, localPlayerId, maxRollbackFrames: 16 });
}
{
    const ins = [[1, 2, 3], [0, -1, 2], [4, 4, 4], [1, 0, 1]];
    const oracle = makeCounterSession(0);
    const ref = ins.map((row) => oracle.advanceFrame(row).hash);

    const s = makeCounterSession(0);
    for (let f = 1; f <= ins.length; ++f) s.advanceFrame(ins[f - 1][0]);
    // Player 1's inputs arrive with the sender's (fully confirmed) hashes while
    // player 2's are still predicted: no comparison yet, so no desync.
    for (let f = 1; f <= ins.length; ++f) {
        const r = s.receiveRemoteInput(f, 1, ins[f - 1][1], ref[f - 1]);
        assert(r.desyncDetected === false, `false desync at frame ${f} with player 2 unconfirmed: ${JSON.stringify(r)}`);
    }
    for (let f = 1; f <= ins.length; ++f) s.receiveRemoteInput(f, 2, ins[f - 1][2]);
    assert(s.stats().desyncDetected === false, 'matching peer hashes must not flag a desync once confirmed');
    assert(s.frameHash(ins.length) === ref[ins.length - 1], 'confirmed session must match the oracle');

    // A genuinely wrong peer hash is flagged once the frame is confirmed.
    const w = makeCounterSession(0);
    w.advanceFrame(ins[0][0]);
    w.advanceFrame(ins[1][0]);
    w.receiveRemoteInput(2, 1, ins[1][1], ref[0]); // wrong hash for frame 2
    assert(w.stats().desyncDetected === false, 'frame 2 is not yet confirmed');
    w.receiveRemoteInput(1, 1, ins[0][1]);
    w.receiveRemoteInput(1, 2, ins[0][2]);
    assert(w.stats().desyncDetected === false, 'frame 2 still lacks player 2');
    const wr = w.receiveRemoteInput(2, 2, ins[1][2]);
    assert(wr.desyncDetected === true, `a wrong peer hash must be flagged once confirmed: ${JSON.stringify(wr)}`);

    // Two peers report different hashes for one frame: the wrong one is still compared.
    const two3 = makeCounterSession(0);
    two3.advanceFrame(ins[0][0]);
    two3.receiveRemoteInput(1, 1, ins[0][1], ref[1]); // wrong
    two3.receiveRemoteInput(1, 2, ins[0][2], ref[0]); // right
    assert(two3.stats().desyncDetected === true, 'every peer hash for a frame must be compared');

    // A late joiner keeps the host's unconfirmed frames unconfirmed: a peer hash for
    // such a frame waits for the missing input instead of flagging a desync.
    const host3 = makeCounterSession(0);
    host3.advanceFrame(ins[0][0]); // players 1 and 2 predicted
    const joiner = makeCounterSession(1);
    joiner.applyJoinDelta(host3.exportJoinDelta(joiner.timeline.knownHashes()));
    joiner.receiveRemoteInput(1, 0, ins[0][0], ref[0]);
    assert(joiner.stats().desyncDetected === false, 'joined frame 1 is not confirmed for players 1 and 2 yet');
    joiner.receiveRemoteInput(1, 1, ins[0][1]);
    joiner.receiveRemoteInput(1, 2, ins[0][2]);
    assert(joiner.stats().desyncDetected === false && joiner.frameHash(1) === ref[0],
        `joiner must converge without a false desync: ${joiner.frameHash(1)} vs ${ref[0]}`);

    // A peer hash buffered for a future frame is checked once that frame is simulated and confirmed.
    const fu = makeCounterSession(0);
    fu.receiveRemoteInput(1, 1, ins[0][1], ref[0]);
    fu.receiveRemoteInput(1, 2, ins[0][2]);
    fu.advanceFrame(ins[0][0]);
    assert(fu.frameHash(1) === ref[0] && fu.stats().desyncDetected === false, 'buffered peer hash must match');
    const fu2 = makeCounterSession(0);
    fu2.receiveRemoteInput(1, 1, ins[0][1], ref[1]);
    fu2.receiveRemoteInput(1, 2, ins[0][2]);
    fu2.advanceFrame(ins[0][0]);
    assert(fu2.stats().desyncDetected === true, 'a wrong buffered peer hash must be flagged');

    // A rejected receiveRemoteInput (frame outside the window) must not change predictions.
    const v = makeCounterSession(0);
    v.advanceFrame(0);
    let threw = false;
    try { v.receiveRemoteInput(0, 1, 77); } catch (e) { threw = e instanceof RangeError; }
    assert(threw, 'frame 0 is outside the rollback window');
    const next = v.advanceFrame(0);
    assert(next.inputs[1] === 0, `a rejected input must not become the prediction: ${JSON.stringify(next.inputs)}`);

    // A join packet for a different player count is refused before anything changes.
    const host = makeCounterSession(0);
    host.advanceFrame([1, 1, 1]);
    const two = makePeer(1);
    let joinMsg = '';
    try { two.rb.applyJoinDelta(host.exportJoinDelta(two.tl.knownHashes())); } catch (e) { joinMsg = String(e.message || e); }
    assert(joinMsg.includes('playerCount'), `mismatched playerCount must be refused: '${joinMsg}'`);
    assert(two.tl.stats().commits === 1 && two.rb.stats().currentFrame === 0, 'refused join must not mutate');
}

// A late input for an older frame does not replace a newer one as the prediction, and a
// frame pruned before it was confirmed says the hash check has stalled.
{
    let s = { v: 0 };
    const tlX = bro.timeline.create();
    tlX.trackState('s', () => s, (v) => { s = v; });
    const rbX = tlX.createRollbackSession((inp) => { s = { v: s.v + inp[1] }; }, { playerCount: 2, localPlayerId: 0, maxRollbackFrames: 4 });
    rbX.advanceFrame(0); rbX.advanceFrame(0); rbX.advanceFrame(0);
    rbX.receiveRemoteInput(3, 1, 5);
    rbX.receiveRemoteInput(2, 1, 7);
    const f4 = rbX.advanceFrame(0);
    assert(f4.inputs[1] === 5, `a late input for frame 2 replaced frame 3's as the prediction: ${f4.inputs}`);
    assert(rbX.stats().hashCheckStalled === false, 'nothing pruned yet');
    for (let i = 0; i < 8; i++) rbX.advanceFrame(0);
    const stX = rbX.stats();
    assert(stX.hashCheckStalled === true && stX.confirmedThrough === 0,
        `frame 1 (player 1 never confirmed) left the window: ${JSON.stringify(stX)}`);
}

console.log(
    `PASS test_timeline_rollback_net: rollbacks=${stA.rollbackCount}, dedupHits=${stA.dedupHits}, ` +
    `bisect(frame=${bisect.firstBadFrame}, queries=${bisect.queriesUsed}, body=${diff.tracks.phys.changedBodies[0].bodyId}), ` +
    `lateJoin=ok, reconcile3Way=ok`
);
