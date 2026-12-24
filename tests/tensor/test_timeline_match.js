// timeline.createMatch on a full physics world: bodies and joints that come and go, a mesh,
// a height field, a compound. The players hear each other late and with losses, one joins in
// the middle, one is cut off for longer than anybody waits, one comes to play a slightly
// different game, and one's tick throws. All of them end in the state that a straight run with the same
// inputs gives. (The rules themselves are tried in tests/unit/test_match_promises.cpp.)

function makeArena() {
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

    let trip = 0, bend = 0;
    const tick = (inputs, frame) => {
        if (trip && --trip === 0) { world.applyImpulse(dumbbell, [9, 9, 9]); throw new Error("tripped"); }
        if (frame === bend) world.applyImpulse(dumbbell, [0.001, 0, 0]);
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
    return { world, tl, tick, dumbbell, arm, hinge, getDyn: () => dynState, tripIn: (n) => { trip = n; }, bendAt: (f) => { bend = f; } };
}

function inputSeq(player, f) {
    if (player === 0) {
        if (f % 17 === 3 || f % 17 === 7) return 1;  // spawn
        if (f % 23 === 15) return -1;                 // destroy
        return 0;
    }
    if (f % 19 === 11) return 1;                      // add distance joint
    if (f % 29 === 21) return -1;                     // remove distance joint
    return 0;
}

let seed = 12345;
const random = () => (seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) / 4294967296;

let ms = 1000;
const wire = [];
const all = [];
let cut = null, good = false;

function player(me) {
    const a = makeArena();
    a.me = me; a.id = me ? 100 + all.length : 1; a.events = [];
    const send = (peer, bytes, { reliable }) => {
        if (!good && !reliable && (cut === a || (cut && cut.id === peer) || random() < 0.08)) return;
        wire.push({ to: peer, from: a.id, bytes, at: ms + (good ? 0 : 20 + random() * 50) });
    };
    a.match = a.tl.createMatch(a.tick, {
        me, players: 2, window: 40, settle: 16, hold: 6, hashEvery: 10, transport: { send },
        ondiverged: (e) => a.events.push('diverged ' + e.frame), onrestored: () => a.events.push('restored'),
    });
    if (me) { all[0].match.addPeer(a.id); a.match.addPeer(1); }
    all.push(a);
    return a;
}

function run(frames, input = inputSeq) {
    for (let n = 0; n < frames; ++n) {
        ms += 16 + n % 3 / 2;
        for (const a of all) {
            try { a.match.step(input(a.me, a.match.stats().frame + 1), ms); }
            catch (e) { assert(e.message === 'tripped', `a step threw ${e.stack || e}`); a.events.push('tripped'); }
        }
        for (const p of wire.splice(0)) {
            const to = all.find((a) => a.id === p.to);
            if (!to) continue;
            if (p.at > ms) wire.push(p); else to.match.receive(p.from, p.bytes, ms);
        }
    }
}

const host = player(0), other = player(1);
run(120);
cut = other;
run(90);
cut = null;
run(40);
assert(other.events.length === 0, `a pause is no trouble: ${other.events}`);

// Somebody takes the place of the one who was there.
all[0].match.removePeer(other.id);
all.splice(1, 1);
other.match.close();
const late = player(1);
run(100);
assert(late.events.join() === 'restored', `a late player is given the state once: ${late.events}`);

late.bendAt(late.match.stats().frame + 5);  // from then on it is another game
run(80);
assert(host.events.length === 1 && host.events[0].startsWith('diverged'), `the host is told: ${host.events}`);
assert(late.events[1].startsWith('diverged') && late.events[2] === 'restored' && late.events.length === 3, `the other is told and restored: ${late.events}`);

host.tripIn(5); late.tripIn(9);
run(60);
assert(host.events.includes('tripped') && late.events.includes('tripped'), 'the app gets its own error out of step()');

good = true;
run(60, () => 0);
const h = host.match.stats(), l = late.match.stats();
const at = Math.floor(Math.min(h.settled, l.settled) / 10) * 10;
assert(!l.waiting && !l.restoring && at > h.frame - 20, `everybody plays on: ${JSON.stringify([h, l])}`);
assert(host.match.hashAt(at) && host.match.hashAt(at) === late.match.hashAt(at), `one state at frame ${at}`);
assert(h.keptFrames <= 41 && l.keptFrames <= 41, `old frames are let go: ${h.keptFrames}, ${l.keptFrames}`);
assert(h.rollbacks > 15 && l.rollbacks > 15, `there was something to go back for: ${h.rollbacks}, ${l.rollbacks}`);

const straight = makeArena();
for (let f = 1; f <= h.frame; ++f) straight.tick(host.match.inputsAt(f), f);
assert(straight.tl.checkpoint('end') === host.tl.checkpoint('end'),
    `the host's world is not what its inputs give: ${JSON.stringify([straight.world.counts, host.world.counts])}`);
assert(straight.getDyn().nextTag > 10, 'bodies came and went');

for (const a of [...all, straight, other]) a.world.destroy();
console.log(`PASS test_timeline_match: ${h.frame} frames, rollbacks ${h.rollbacks} / ${l.rollbacks}, rerun ${h.framesRerun} / ${l.framesRerun}`);
