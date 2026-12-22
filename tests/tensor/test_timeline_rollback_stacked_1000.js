// Adversarial Acceptance Test: Bit-Exact Multi-Body Stacked-Contact Rollback over 1,000 Frames
//
// Proves that `bro.timeline` + full Box3D world snapshots (`b3World_TakeSnapshot` /
// `b3World_RestoreSnapshot`) maintain BIT-EXACT BLAKE3 Merkle convergence across:
//   - 6 dynamic boxes stacked on a static floor (resting contacts, sleeping/waking islands,
//     multi-body collisions) + 2 player-controlled striker boxes, with warm-starting ON
//   - Two peers (`peerA`, `peerB`) with asymmetric jittered latency (2..7 frames) so they
//     constantly roll back at DIFFERENT frames and mispredict live contacts
//   - A zero-rollback ground-truth `oracle` peer
//   - A mid-match `latePeer` joining via `exportJoinDelta` / `applyJoinDelta` at frame 500
//     and continuing through frame 1,000 with staggered mispredictions
//   - Exact 64-hex BLAKE3 `frameHash` match AND exact bit-equal poses/velocities (`===`)
//     for every single body at frame 1,000.

function makeStackedArenaPeer(localPlayerId) {
    // Default warm-starting ON, contact recycling ON — full Box3D solver state!
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    world.addBox({ mass: 0, position: [0, -0.5, 0], half: [25, 0.5, 25], friction: 0.5 });

    // 6-box stack resting on the floor (3 bottom, 2 middle, 1 top)
    const stack = [
        world.addBox({ mass: 1.5, position: [-0.95, 0.45, 0.0], half: [0.45, 0.45, 0.45], friction: 0.5 }),
        world.addBox({ mass: 1.5, position: [ 0.00, 0.45, 0.0], half: [0.45, 0.45, 0.45], friction: 0.5 }),
        world.addBox({ mass: 1.5, position: [ 0.95, 0.45, 0.0], half: [0.45, 0.45, 0.45], friction: 0.5 }),
        world.addBox({ mass: 1.5, position: [-0.47, 1.36, 0.0], half: [0.45, 0.45, 0.45], friction: 0.5 }),
        world.addBox({ mass: 1.5, position: [ 0.47, 1.36, 0.0], half: [0.45, 0.45, 0.45], friction: 0.5 }),
        world.addBox({ mass: 1.5, position: [ 0.00, 2.27, 0.0], half: [0.45, 0.45, 0.45], friction: 0.5 }),
    ];

    // 2 player-controlled striker boxes on opposite sides of the stack
    const p0 = world.addBox({ mass: 2.0, position: [-3.0, 0.45, 0.0], half: [0.45, 0.45, 0.45], friction: 0.4 });
    const p1 = world.addBox({ mass: 2.0, position: [ 3.0, 0.45, 0.0], half: [0.45, 0.45, 0.45], friction: 0.4 });
    const bodies = [...stack, p0, p1];

    let score = { hits: 0, frame: 0 };
    const tl = bro.timeline.create();
    tl.trackDynamics('phys', world, bodies)
      .trackState('score', () => score, (s) => { score = s; });

    const tick = (inputs, frame) => {
        // Encoded player inputs: -2..+2 drive X/Z impulses + occasional upward hop
        const a = inputs[0] | 0;
        const b = inputs[1] | 0;
        if (a !== 0) {
            const fx = (a === 1 ? 2.6 : a === -1 ? -2.6 : a === 2 ? 1.8 : -1.8);
            const fz = (a === 2 ? 1.4 : a === -2 ? -1.4 : 0.0);
            world.applyImpulse(p0, [fx, 0, fz]);
        }
        if (b !== 0) {
            const fx = (b === 1 ? 2.6 : b === -1 ? -2.6 : b === 2 ? 1.8 : -1.8);
            const fz = (b === 2 ? -1.4 : b === -2 ? 1.4 : 0.0);
            world.applyImpulse(p1, [fx, 0, fz]);
        }
        world.step(1 / 60, 4);
        if ((frame % 50) === 0) {
            score = { hits: score.hits + ((a !== 0) + (b !== 0)), frame };
        }
    };

    const rb = tl.createRollbackSession(tick, {
        playerCount: 2,
        localPlayerId,
        maxRollbackFrames: 32,
    });
    return { world, bodies, tl, rb };
}

// Deterministic pseudo-random input stream with frequent direction changes (forces real mispredictions)
function genInput(player, frame) {
    const x = Math.imul(frame * 1103515245 + (player + 1) * 12345, 2654435761) >>> 0;
    const m = x % 23;
    if (m < 3) return 1;
    if (m < 6) return -1;
    if (m === 6) return 2;
    if (m === 7) return -2;
    return 0;
}

// What differs between two peers' worlds, in the first frame still held that does.
function whatDiffers(x, y) {
    const bad = x.rb.bisectDesync((f) => y.rb.frameHash(f)).firstBadFrame;
    if (bad < 0) return 'nothing';
    const phys = x.tl.diff(x.rb.frameHash(bad), y.rb.frameHash(bad), y.tl).tracks.phys;
    return `at frame ${bad} ${phys.changedRecordCount} records: ${JSON.stringify(phys.changedRecords)}`;
}

const TOTAL_FRAMES = 1000;
const JOIN_FRAME = 500;

const oracle = makeStackedArenaPeer(0);
const peerA = makeStackedArenaPeer(0);
const peerB = makeStackedArenaPeer(1);
let latePeer = null;

assert(oracle.rb.frameHash(0) === peerA.rb.frameHash(0) && peerA.rb.frameHash(0) === peerB.rb.frameHash(0),
    'initial frame 0 BLAKE3 hashes must match across all peers');

// In-flight network queues: { deliverAt, frame, playerId, input, hash }
const queueToA = [];
const queueToB = [];
const queueToLate = [];

const t0 = performance.now();

for (let f = 1; f <= TOTAL_FRAMES; ++f) {
    const in0 = genInput(0, f);
    const in1 = genInput(1, f);

    // Ground truth oracle never mispredicts and never rolls back
    const orRes = oracle.rb.advanceFrame([in0, in1]);

    // Peer A (player 0) and Peer B (player 1) advance with local inputs only
    peerA.rb.advanceFrame(in0);
    peerB.rb.advanceFrame(in1);
    if (latePeer) {
        latePeer.rb.advanceFrame(in1);
    }

    // Asymmetric jittered latencies so peerA and peerB roll back at DIFFERENT frames!
    const delayToA = 3 + ((f * 7) % 5);      // 3..7 frames
    const delayToB = 2 + ((f * 5 + 1) % 5);  // 2..6 frames
    queueToA.push({ deliverAt: f + delayToA, frame: f, playerId: 1, input: in1, hash: orRes.hash });
    queueToB.push({ deliverAt: f + delayToB, frame: f, playerId: 0, input: in0, hash: orRes.hash });
    if (latePeer) {
        const delayToLate = 2 + ((f * 3 + 2) % 4); // 2..5 frames
        queueToLate.push({ deliverAt: f + delayToLate, frame: f, playerId: 0, input: in0, hash: orRes.hash });
    }

    // Deliver packets scheduled for frame `f`
    const flushQueue = (q, peer) => {
        for (let i = q.length - 1; i >= 0; --i) {
            if (q[i].deliverAt <= f) {
                const pkt = q.splice(i, 1)[0];
                peer.rb.receiveRemoteInput(pkt.frame, pkt.playerId, pkt.input, pkt.hash);
            }
        }
    };
    flushQueue(queueToA, peerA);
    flushQueue(queueToB, peerB);
    if (latePeer) flushQueue(queueToLate, latePeer);

    // Mid-match late join at frame 500 after draining in-flight packets to peerA
    if (f === JOIN_FRAME) {
        while (queueToA.length > 0) {
            const pkt = queueToA.shift();
            peerA.rb.receiveRemoteInput(pkt.frame, pkt.playerId, pkt.input, pkt.hash);
        }
        assert(peerA.rb.frameHash(JOIN_FRAME) === oracle.rb.frameHash(JOIN_FRAME),
            `peerA diverged before late join at frame ${JOIN_FRAME}: ${whatDiffers(oracle, peerA)}`);

        latePeer = makeStackedArenaPeer(1);
        const joinPkt = peerA.rb.exportJoinDelta(latePeer.tl.knownHashes());
        const joined = latePeer.rb.applyJoinDelta(joinPkt);
        assert(joined.currentFrame === JOIN_FRAME && joined.headHash === oracle.rb.frameHash(JOIN_FRAME),
            `latePeer failed mid-match join at frame ${JOIN_FRAME}: ${JSON.stringify(joined)}`);
    }
}

// Drain final delayed packets at frame 1,000
for (const pkt of queueToA) peerA.rb.receiveRemoteInput(pkt.frame, pkt.playerId, pkt.input, pkt.hash);
for (const pkt of queueToB) peerB.rb.receiveRemoteInput(pkt.frame, pkt.playerId, pkt.input, pkt.hash);
for (const pkt of queueToLate) latePeer.rb.receiveRemoteInput(pkt.frame, pkt.playerId, pkt.input, pkt.hash);

const elapsedMs = performance.now() - t0;
const stA = peerA.rb.stats();
const stB = peerB.rb.stats();
const stL = latePeer.rb.stats();

assert(stA.rollbackCount >= 40 && stB.rollbackCount >= 40 && stL.rollbackCount >= 20,
    `expected heavy staggered rollbacks: A=${stA.rollbackCount} B=${stB.rollbackCount} L=${stL.rollbackCount}`);
assert(stA.desyncDetected === false && stB.desyncDetected === false && stL.desyncDetected === false,
    `desync flagged: A=${stA.desyncDetected} B=${stB.desyncDetected} L=${stL.desyncDetected}; from the oracle, `
    + `A: ${whatDiffers(oracle, peerA)}; B: ${whatDiffers(oracle, peerB)}; L: ${whatDiffers(oracle, latePeer)}`);
assert(stA.confirmedThrough === TOTAL_FRAMES && stB.confirmedThrough === TOTAL_FRAMES && stL.confirmedThrough === TOTAL_FRAMES,
    `expected all frames confirmed through ${TOTAL_FRAMES}`);

// Verify EVERY frame still in the rollback window has an identical 64-char BLAKE3 hash!
for (let f = TOTAL_FRAMES - 28; f <= TOTAL_FRAMES; ++f) {
    const hO = oracle.rb.frameHash(f);
    const hA = peerA.rb.frameHash(f);
    const hB = peerB.rb.frameHash(f);
    const hL = latePeer.rb.frameHash(f);
    assert(hO && hO === hA && hO === hB && hO === hL,
        `BLAKE3 hash mismatch at frame ${f}: oracle=${hO} A=${hA} B=${hB} L=${hL}`);
}

// Verify EVERY body pose and velocity is BIT-EQUAL (`===`) across all 4 worlds!
let maxAbsDiff = 0;
let movedBodies = 0;
for (let i = 0; i < oracle.bodies.length; ++i) {
    const pO = oracle.world.pose(oracle.bodies[i]);
    const pA = peerA.world.pose(peerA.bodies[i]);
    const pB = peerB.world.pose(peerB.bodies[i]);
    const pL = latePeer.world.pose(latePeer.bodies[i]);
    const vO = oracle.world.velocity(oracle.bodies[i]);
    const vA = peerA.world.velocity(peerA.bodies[i]);
    const vB = peerB.world.velocity(peerB.bodies[i]);
    const vL = latePeer.world.velocity(latePeer.bodies[i]);
    if (Math.abs(pO[0]) > 0.1 || Math.abs(pO[2]) > 0.1) movedBodies++;
    for (let k = 0; k < 7; ++k) {
        maxAbsDiff = Math.max(maxAbsDiff, Math.abs(pO[k] - pA[k]), Math.abs(pO[k] - pB[k]), Math.abs(pO[k] - pL[k]));
        assert(pO[k] === pA[k] && pO[k] === pB[k] && pO[k] === pL[k],
            `body ${i} pose[${k}] bit mismatch: O=${pO[k]} A=${pA[k]} B=${pB[k]} L=${pL[k]}`);
    }
    for (let k = 0; k < 6; ++k) {
        maxAbsDiff = Math.max(maxAbsDiff, Math.abs(vO[k] - vA[k]), Math.abs(vO[k] - vB[k]), Math.abs(vO[k] - vL[k]));
        assert(vO[k] === vA[k] && vO[k] === vB[k] && vO[k] === vL[k],
            `body ${i} vel[${k}] bit mismatch: O=${vO[k]} A=${vA[k]} B=${vB[k]} L=${vL[k]}`);
    }
}
assert(movedBodies >= 4, `expected active stack collisions, only ${movedBodies} bodies moved`);

console.log(
    `PASS test_timeline_rollback_stacked_1000: frames=${TOTAL_FRAMES}, ` +
    `rollbacks(A=${stA.rollbackCount}, B=${stB.rollbackCount}, late=${stL.rollbackCount}), ` +
    `resims(A=${stA.totalFramesResimulated}, B=${stB.totalFramesResimulated}), ` +
    `maxAbsDiff=${maxAbsDiff}, movedBodies=${movedBodies}/8, elapsed=${elapsedMs.toFixed(0)}ms`
);
