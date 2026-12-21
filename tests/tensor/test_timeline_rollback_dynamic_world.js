// Production Hardening Test: Box3D + bro.timeline Rollback with Dynamic Spawn/Destroy,
// Joints (Hinge + Distance), Static Meshes, HeightFields, Compounds, and Late Join.
//
// Verifies that `BWR1` full-world snapshots restore BOTH `b3World` AND `bro::dynamics::World::Impl`
// slot tables (`hasBody`, `hasJoint`, `counts`, `freeBodies`, `freeJoints`, `world0` remapping)
// bit-for-bit across peers when bodies & joints are dynamically created and destroyed mid-match.

function makeDynamicArenaPeer(localPlayerId) {
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });

    // 1. Static triangle mesh ramp
    const meshFloor = world.addMesh({
        positions: [
            -12, 0, -12,  12, 0, -12,  12, 0, 12,  -12, 0, 12,
        ],
        indices: [0, 2, 1, 0, 3, 2],
        friction: 0.5,
    });

    // 2. Static heightfield basin off to the side
    const hf = world.addHeightField({
        heights: new Float32Array([
            0.2, 0.1, 0.1, 0.2,
            0.1, 0.0, 0.0, 0.1,
            0.1, 0.0, 0.0, 0.1,
            0.2, 0.1, 0.1, 0.2,
        ]),
        countX: 4,
        countZ: 4,
        scale: [2.0, 1.0, 2.0],
        position: [6, 0, -3],
        friction: 0.5,
    });

    // 3. Compound dumbbell body
    const dumbbell = world.addCompound({
        position: [0, 1.2, 0],
        parts: [
            { center: [-0.6, 0, 0], half: [0.3, 0.3, 0.3], mass: 1.5 },
            { center: [ 0.6, 0, 0], half: [0.3, 0.3, 0.3], mass: 1.5 },
            { center: [ 0.0, 0, 0], half: [0.6, 0.1, 0.1], mass: 0.5 },
        ],
        friction: 0.4,
    });

    // 4. Two hinged bodies (pendulum arm attached to world)
    const arm = world.addBox({ position: [-3.0, 2.5, 0], half: [0.6, 0.15, 0.15], mass: 2.0, friction: 0.4 });
    const hinge = world.addJoint({ kind: 'hinge', a: 0, b: arm, anchor: [-3.6, 2.5, 0], axis: [0, 0, 1] });

    // Dynamic spawned projectiles & temporary link joints tracked in JS state
    let dynState = { projectiles: [], tempJoints: [], nextTag: 1 };

    const tl = bro.timeline.create();
    tl.trackDynamics('phys', world, [meshFloor, hf, dumbbell, arm])
      .trackState('dyn', () => dynState, (s) => { dynState = s; });

    const tick = (inputs, frame) => {
        const a = inputs[0] | 0;
        const b = inputs[1] | 0;

        // Player 0 spawns a dynamic sphere projectile when input === 1, destroys oldest when input === -1
        if (a === 1 && dynState.projectiles.length < 6) {
            const bid = world.addSphere({
                position: [-2.0 + (dynState.nextTag % 3) * 0.4, 2.2, 0],
                radius: 0.28,
                mass: 1.2,
                velocity: [4.5, 0.5, 0],
                friction: 0.4,
            });
            dynState = {
                projectiles: [...dynState.projectiles, bid],
                tempJoints: dynState.tempJoints,
                nextTag: dynState.nextTag + 1,
            };
        } else if (a === -1 && dynState.projectiles.length > 0) {
            const victim = dynState.projectiles[0];
            if (world.hasBody(victim)) world.removeBody(victim);
            dynState = {
                projectiles: dynState.projectiles.slice(1),
                tempJoints: dynState.tempJoints.filter((jid) => world.hasJoint(jid)),
                nextTag: dynState.nextTag,
            };
        }

        // Player 1 creates a temporary distance joint between last 2 projectiles (input === 1) or breaks oldest (input === -1)
        if (b === 1 && dynState.projectiles.length >= 2 && dynState.tempJoints.length < 3) {
            const bA = dynState.projectiles[dynState.projectiles.length - 2];
            const bB = dynState.projectiles[dynState.projectiles.length - 1];
            if (world.hasBody(bA) && world.hasBody(bB)) {
                const jid = world.addJoint({
                    kind: 'distance',
                    a: bA,
                    b: bB,
                    anchor: world.pose(bA).slice(0, 3),
                    anchorB: world.pose(bB).slice(0, 3),
                });
                dynState = {
                    projectiles: dynState.projectiles,
                    tempJoints: [...dynState.tempJoints, jid],
                    nextTag: dynState.nextTag,
                };
            }
        } else if (b === -1 && dynState.tempJoints.length > 0) {
            const jid = dynState.tempJoints[0];
            if (world.hasJoint(jid)) world.removeJoint(jid);
            dynState = {
                projectiles: dynState.projectiles,
                tempJoints: dynState.tempJoints.slice(1),
                nextTag: dynState.nextTag,
            };
        }

        // Push dumbbell & arm so everything collides actively
        if ((frame % 25) === 10) world.applyImpulse(dumbbell, [0.8 * (a || 1), 0.3, 0]);
        if ((frame % 30) === 5) world.applyImpulse(arm, [0, 0, 0.5 * (b || -1)]);

        world.step(1 / 60, 4);
    };

    const rb = tl.createRollbackSession(tick, { playerCount: 2, localPlayerId, maxRollbackFrames: 24 });
    return { world, tl, rb, dumbbell, arm, hinge, getDyn: () => dynState };
}

function inputSeq(player, f) {
    if (player === 0) {
        if (f % 17 === 3 || f % 17 === 7) return 1;  // spawn
        if (f % 23 === 15) return -1;                 // destroy
        return 0;
    } else {
        if (f % 19 === 11) return 1;                  // add distance joint
        if (f % 29 === 21) return -1;                 // remove distance joint
        return 0;
    }
}

const TOTAL = 240;
const JOIN_AT = 120;

const oracle = makeDynamicArenaPeer(0);
const peerA = makeDynamicArenaPeer(0);
const peerB = makeDynamicArenaPeer(1);
let late = null;

assert(oracle.rb.frameHash(0) === peerA.rb.frameHash(0) && peerA.rb.frameHash(0) === peerB.rb.frameHash(0),
    'frame 0 hash mismatch on mesh+heightfield+compound+hinge world');

const qA = [], qB = [], qL = [];
for (let f = 1; f <= TOTAL; ++f) {
    const i0 = inputSeq(0, f);
    const i1 = inputSeq(1, f);
    const oRes = oracle.rb.advanceFrame([i0, i1]);
    peerA.rb.advanceFrame(i0);
    peerB.rb.advanceFrame(i1);
    if (late) late.rb.advanceFrame(i1);

    qA.push({ at: f + 3 + (f % 4), f, p: 1, inp: i1, h: oRes.hash });
    qB.push({ at: f + 2 + ((f + 1) % 4), f, p: 0, inp: i0, h: oRes.hash });
    if (late) qL.push({ at: f + 2 + (f % 3), f, p: 0, inp: i0, h: oRes.hash });

    const drain = (q, peer) => {
        for (let k = q.length - 1; k >= 0; --k) {
            if (q[k].at <= f) {
                const pkt = q.splice(k, 1)[0];
                peer.rb.receiveRemoteInput(pkt.f, pkt.p, pkt.inp, pkt.h);
            }
        }
    };
    drain(qA, peerA);
    drain(qB, peerB);
    if (late) drain(qL, late);

    if (f === JOIN_AT) {
        while (qA.length) { const p = qA.shift(); peerA.rb.receiveRemoteInput(p.f, p.p, p.inp, p.h); }
        late = makeDynamicArenaPeer(1);
        const pkt = peerA.rb.exportJoinDelta(late.tl.knownHashes());
        const res = late.rb.applyJoinDelta(pkt);
        assert(res.currentFrame === JOIN_AT && res.headHash === oracle.rb.frameHash(JOIN_AT),
            `late join failed at frame ${JOIN_AT}: ${JSON.stringify(res)}`);
    }
}
for (const p of qA) peerA.rb.receiveRemoteInput(p.f, p.p, p.inp, p.h);
for (const p of qB) peerB.rb.receiveRemoteInput(p.f, p.p, p.inp, p.h);
for (const p of qL) late.rb.receiveRemoteInput(p.f, p.p, p.inp, p.h);

// Exact BLAKE3 hash & dynamic body/joint count + existence + pose parity across all 4 peers!
const hO = oracle.rb.frameHash(TOTAL);
assert(hO === peerA.rb.frameHash(TOTAL) && hO === peerB.rb.frameHash(TOTAL) && hO === late.rb.frameHash(TOTAL),
    `final hash mismatch: O=${hO} A=${peerA.rb.frameHash(TOTAL)} B=${peerB.rb.frameHash(TOTAL)} L=${late.rb.frameHash(TOTAL)}`);

const cO = oracle.world.counts;
for (const [name, peer] of [['A', peerA], ['B', peerB], ['late', late]]) {
    const cP = peer.world.counts;
    assert(cP.bodies === cO.bodies && cP.joints === cO.joints,
        `${name} body/joint counts mismatch: ${JSON.stringify(cP)} vs ${JSON.stringify(cO)}`);
    assert(peer.world.hasJoint(peer.hinge) === true, `${name} lost permanent hinge joint`);
    const pIds = oracle.getDyn().projectiles;
    assert(JSON.stringify(peer.getDyn().projectiles) === JSON.stringify(pIds),
        `${name} projectile id list mismatch`);
    for (const bid of [oracle.dumbbell, oracle.arm, ...pIds]) {
        assert(peer.world.hasBody(bid), `${name} missing live body ${bid}`);
        const po = oracle.world.pose(bid), pp = peer.world.pose(bid);
        for (let k = 0; k < 7; ++k) assert(po[k] === pp[k], `${name} body ${bid} pose[${k}] mismatch`);
    }
    for (const jid of oracle.getDyn().tempJoints) {
        assert(peer.world.hasJoint(jid), `${name} missing live temp joint ${jid}`);
    }
}

assert(oracle.getDyn().nextTag > 10 && peerA.rb.stats().rollbackCount > 15 && peerB.rb.stats().rollbackCount > 15,
    'expected active dynamic spawn/destroy and rollbacks');

// Explicit clean teardown (verifies retained mesh/heightField blobs free without double-free)
oracle.world.destroy();
peerA.world.destroy();
peerB.world.destroy();
late.world.destroy();

console.log(
    `PASS test_timeline_rollback_dynamic_world: frames=${TOTAL}, spawned=${oracle.getDyn().nextTag - 1}, ` +
    `liveBodies=${cO.bodies}, liveJoints=${cO.joints}, rollbacks(A=${peerA.rb.stats().rollbackCount}, ` +
    `B=${peerB.rb.stats().rollbackCount}, late=${late.rb.stats().rollbackCount})`
);
