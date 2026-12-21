// Prints what a fixed physics scenario comes to, so two machines can be compared line by line:
//
//   bro-headless tests/test_app scripts/determinism-hashes.js | grep '^DET' > det-<machine>.txt
//   diff det-mac-arm64.txt det-linux-x64.txt
//
// The scenario is the stacked-box arena of tests/tensor/test_timeline_rollback_stacked_1000.js
// (six boxes stacked on the ground, two strikers driven by a fixed input stream, Box3D's default
// warm starting and contact recycling), with a heavy ball dropped onto the stack. It is run twice:
//   - straight: one session that is given both players' inputs each frame and never rolls back;
//   - rollback: a session that hears the other player's input 4 frames late, so it predicts,
//     rolls back and resimulates through bro.timeline's full-world Box3D snapshots.
// Each frame hash covers the whole Box3D world (the snapshot bytes) and the score state, chained
// through every frame before it, so the first frame whose hash differs is where two machines part.
// The bodies' final poses and velocities are printed as float bits, to see which body and how.
// Both runs must agree with each other here; whether they agree with another machine is the
// question the output is for.

const FRAMES = 600;
const LATE = 4;
const PRINT_AT = new Set([1, 2, 3, 5, 10, 20, 30, 50, 75, 100, 150, 200, 250, 300, 350, 400, 450, 500, 550, 600]);

function makeArena(localPlayerId) {
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    world.addBox({ mass: 0, position: [0, -0.5, 0], half: [25, 0.5, 25], friction: 0.5 });
    const box = (x, y, mass, friction) => world.addBox({ mass, position: [x, y, 0], half: [0.45, 0.45, 0.45], friction });
    const stack = [box(-0.95, 0.45, 1.5, 0.5), box(0, 0.45, 1.5, 0.5), box(0.95, 0.45, 1.5, 0.5),
                   box(-0.47, 1.36, 1.5, 0.5), box(0.47, 1.36, 1.5, 0.5), box(0, 2.27, 1.5, 0.5)];
    const p0 = box(-3, 0.45, 2, 0.4), p1 = box(3, 0.45, 2, 0.4);
    // The strikers mostly miss: a heavy ball dropped off-centre brings the stack down, so the
    // frames compare a pile of boxes knocking into each other, not boxes asleep.
    const ball = world.addSphere({ radius: 0.6, position: [0.31, 9, 0.17], mass: 6, friction: 0.5 });
    const bodies = [...stack, p0, p1, ball];

    let score = { hits: 0, frame: 0 };
    const tl = bro.timeline.create();
    tl.trackDynamics('phys', world, bodies).trackState('score', () => score, (s) => { score = s; });
    const push = (body, k, zSign) => {
        if (k === 0) return;
        const fx = k === 1 ? 2.6 : k === -1 ? -2.6 : k === 2 ? 1.8 : -1.8;
        const fz = k === 2 ? 1.4 * zSign : k === -2 ? -1.4 * zSign : 0;
        world.applyImpulse(body, [fx, 0, fz]);
    };
    const tick = (inputs, frame) => {
        push(p0, inputs[0] | 0, 1);
        push(p1, inputs[1] | 0, -1);
        world.step(1 / 60, 4);
        if (frame % 50 === 0) score = { hits: score.hits + (inputs[0] !== 0) + (inputs[1] !== 0), frame };
    };
    const rb = tl.createRollbackSession(tick, { playerCount: 2, localPlayerId, maxRollbackFrames: 32 });
    return { world, bodies, rb };
}

// Integer-only input stream, the same on every machine.
function input(player, frame) {
    const m = (Math.imul(frame * 1103515245 + (player + 1) * 12345, 2654435761) >>> 0) % 23;
    return m < 3 ? 1 : m < 6 ? -1 : m === 6 ? 2 : m === 7 ? -2 : 0;
}

const bits = new Uint32Array(1), f32 = new Float32Array(bits.buffer);
const hex = (values) => Array.from(values, (v) => { f32[0] = v; return bits[0].toString(16).padStart(8, '0'); }).join(' ');

function straight() {
    const a = makeArena(0);
    const hashes = new Map();
    for (let f = 1; f <= FRAMES; f++) {
        a.rb.advanceFrame([input(0, f), input(1, f)]);
        if (PRINT_AT.has(f)) hashes.set(f, a.rb.frameHash(f));
    }
    return { arena: a, hashes };
}

function withRollback() {
    const a = makeArena(0);
    for (let f = 1; f <= FRAMES; f++) {
        a.rb.advanceFrame(input(0, f));
        if (f > LATE) a.rb.receiveRemoteInput(f - LATE, 1, input(1, f - LATE));
    }
    for (let f = FRAMES - LATE + 1; f <= FRAMES; f++) a.rb.receiveRemoteInput(f, 1, input(1, f));
    return a;
}

const s = straight();
const r = withRollback();
const st = r.rb.stats();

console.log(`DET scenario stacked-arena frames=${FRAMES} late=${LATE} bodies=${s.arena.bodies.length}`);
console.log(`DET frame 0 ${s.arena.rb.frameHash(0)}`);
for (const [f, h] of s.hashes) console.log(`DET frame ${f} ${h}`);
s.arena.bodies.forEach((b, i) => {
    console.log(`DET body ${i} pose ${hex(s.arena.world.pose(b))}`);
    console.log(`DET body ${i} vel ${hex(s.arena.world.velocity(b))}`);
});

// The rollback run is checked here, on this machine; its counts are not printed as DET lines,
// since how often it rolls back depends only on the inputs, and would hide a hash difference.
const rFinal = r.rb.frameHash(FRAMES), sFinal = s.hashes.get(FRAMES);
console.log(`rollback run: rollbacks=${st.rollbackCount} resimulated=${st.totalFramesResimulated} confirmedThrough=${st.confirmedThrough}`);
assert(st.rollbackCount > 0, 'the rollback run never rolled back');
assert(rFinal === sFinal, `the rollback run ended at ${rFinal}, the straight run at ${sFinal}`);
console.log(`DET rollback-final-matches-straight ${rFinal === sFinal}`);
