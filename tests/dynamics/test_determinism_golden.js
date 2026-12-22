// Cross-machine determinism golden: a fixed stacked-box scene, stepped through bro.timeline's
// rollback session with full-world Box3D snapshots, must come to the same bits on every machine.
//
// Six boxes stacked on the ground, two strikers driven by a fixed input stream and a heavy ball
// dropped off-centre that brings the stack down (Box3D's default warm starting and contact
// recycling). It runs twice: straight, given both players' inputs each frame, and hearing the
// other player 4 frames late, so it predicts, rolls back and resimulates. Each frame hash covers
// the whole Box3D world and chains every frame before it. The DET lines it prints (frame hashes at
// fixed frames, every body's final pose and velocity as float bits) are compared with GOLDEN.
//
// GOLDEN body float bits were verified bit-for-bit identical on macOS arm64 (Clang) and Linux
// x86_64 (GCC) at bro a7632cc3 / box3d c6df43e; frame hashes were updated for the BWR1 full
// World::Impl + Box3D snapshot envelope (supporting dynamic body/joint spawn & destroy rollback)
// with all 18 body pose/velocity float-bit lines unchanged. A first differing frame hash says
// when two runs parted; a differing body line says which body. A change that is meant to change
// the simulation (Box3D's solver, the timeline's dynamics encoding, this scene) changes them all:
// then make GOLDEN anew from this test's DET lines, and check that another OS or architecture
// prints the same before committing it.

const GOLDEN = [
    'DET scenario stacked-arena frames=600 late=4 bodies=9',
    'DET frame 0 af19d0358c38b541686a01adf407785886aeff601e47f5d37181508c584c6cbd',
    'DET frame 1 ca547aed168861697c96268e1e161a60fc494480d08310a473b297a44ffa5b10',
    'DET frame 2 d4905e7db47fae9d3f7e534318d00e85067a2bb3467ef14e6d1aa2acfd58ffc9',
    'DET frame 3 42d17ce2d503d271cc40e5f080b514bb4c477cec88161562c40abed49dafc588',
    'DET frame 5 645faff5cc825b1cebeb0154f741cb4083a57db32d2e93f3940ece9a6f751bee',
    'DET frame 10 4cbf0ae4a01d4bce428e3de8322d9d6d8474f1314ebcb60f365ca3cf516343c0',
    'DET frame 20 4649a5d851fc7b4af78f7059b98f59e894df7c62b5680f328a589339aaf1fd57',
    'DET frame 30 621d8cd1c39314bf12201bd6f12ad171ea89daef938028c53b0b26c77061ded8',
    'DET frame 50 006458f9bcfb5064aee191da6303f0814ef962ca37c5219c994e296981ca4b4f',
    'DET frame 75 2627794909b487083e4d0139b3429db7dda57170ad2ff6d7d81ad2d578bd4a0c',
    'DET frame 100 518ffc64bacaeae9ec025256a15a274f4081e9fdd146832543eb44291b2ee4e4',
    'DET frame 150 4ae0026537ecbb7f95bc32feae457110921630b7efc87d99912d2ba905909215',
    'DET frame 200 e3414a89538437d59513154b558c70eba4c5d7c6b323e4687cf4395b1a35d118',
    'DET frame 250 2c1dbaf5fdc5b2c89ae3d533888a484db0db0f99b0a6db373a86e04adf927ec4',
    'DET frame 300 264a769a88bf4c082f36c3daacae24f69f7078871f41a5a4dcc1a3218e524547',
    'DET frame 350 e6370bc4e499d77b4029155b4cbf1c0ac294ccd082f50b4f2f8cf148bac7108f',
    'DET frame 400 eeaf3c776b580b0ad96fbdc4193b51713fbb7f5edfe4d4ac25558d4e36ed8a9b',
    'DET frame 450 79b8a5de00f19a74209a25a0a2d224675efaf904b56698a0e27637b6ee32c949',
    'DET frame 500 8a8b9aaf0633188045141d8c449956765b3ddcaa1c62a6cc97e9b902f5a09b58',
    'DET frame 550 ae56edba4ae66294a77328d407046d5fa0add30d67b6759da4f36c26452255dd',
    'DET frame 600 5f40164ea99558591b1a86defdd0acf3c5a84096cee230757ee148b175b46147',
    'DET body 0 pose bf6ed6ef 3ee65d59 bb3e0bb8 316cbea9 b8e5bb6a b22e2b6b 3f800000',
    'DET body 0 vel 00000000 00000000 00000000 00000000 00000000 00000000',
    'DET body 1 pose 3d187545 3ee660a9 3d0c040f b5e767c8 3a9f7b39 380af69e 3f7ffff5',
    'DET body 1 vel 00000000 00000000 00000000 00000000 00000000 00000000',
    'DET body 2 pose 3f72052b 3ee65d44 bb024d66 b4b03818 3a9cfac6 b5332500 3f7ffff5',
    'DET body 2 vel 00000000 00000000 00000000 00000000 00000000 00000000',
    'DET body 3 pose beaee5e2 3ee65d59 3f80eb1e 3f34f855 bc8733a7 3c8733ac 3f34f852',
    'DET body 3 vel 00000000 00000000 00000000 00000000 00000000 00000000',
    'DET body 4 pose 3efe949e 3ee65d4f 40069041 3f34e803 bcccaa36 3cccaa3d 3f34e807',
    'DET body 4 vel 00000000 00000000 00000000 00000000 00000000 00000000',
    'DET body 5 pose 3fe352ae 3ee65d5b 400c203a beb35bf1 3f1d3e63 bf1d3e62 beb35bf0',
    'DET body 5 vel 00000000 00000000 00000000 00000000 00000000 00000000',
    'DET body 6 pose c136938c 3f278ff9 c1089c66 3e40b77c bf39e95c bf0929dd bec65f1e',
    'DET body 6 vel c03195b6 be25ff6a c096b1bc 3feb1b70 4237d71e 3fd81880',
    'DET body 7 pose 419a76d6 3f3d6110 4153c0ac bf327552 3e6f59e0 3f07b4b3 bed8425e',
    'DET body 7 vel 405579ca 3e9ce800 408e3a1d bf3a977a c238e430 4061f8c4',
    'DET body 8 pose 3fe9f629 3f19864f c12f71f3 3e97ca94 be82cc1b bf22192c bf2af287',
    'DET body 8 vel 3e05d6a0 bd55d4ca bfbfb606 c01fcc63 be09a483 be5f1e65',
    'DET rollback-final-matches-straight true',
];

const FRAMES = 600;
const LATE = 4;
const PRINT_AT = [1, 2, 3, 5, 10, 20, 30, 50, 75, 100, 150, 200, 250, 300, 350, 400, 450, 500, 550, 600];

function makeArena(localPlayerId) {
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    world.addBox({ mass: 0, position: [0, -0.5, 0], half: [25, 0.5, 25], friction: 0.5 });
    const box = (x, y, mass, friction) => world.addBox({ mass, position: [x, y, 0], half: [0.45, 0.45, 0.45], friction });
    const stack = [box(-0.95, 0.45, 1.5, 0.5), box(0, 0.45, 1.5, 0.5), box(0.95, 0.45, 1.5, 0.5),
                   box(-0.47, 1.36, 1.5, 0.5), box(0.47, 1.36, 1.5, 0.5), box(0, 2.27, 1.5, 0.5)];
    const p0 = box(-3, 0.45, 2, 0.4), p1 = box(3, 0.45, 2, 0.4);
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
    return { world, bodies, tl, rb };
}

// Integer-only input stream, the same on every machine.
function input(player, frame) {
    const m = (Math.imul(frame * 1103515245 + (player + 1) * 12345, 2654435761) >>> 0) % 23;
    return m < 3 ? 1 : m < 6 ? -1 : m === 6 ? 2 : m === 7 ? -2 : 0;
}

const bits = new Uint32Array(1), f32 = new Float32Array(bits.buffer);
const hex = (values) => Array.from(values, (v) => { f32[0] = v; return bits[0].toString(16).padStart(8, '0'); }).join(' ');

// (Read each hash as its frame is made: the session keeps only its rollback window.)
const straight = makeArena(0);
const hashAt = new Map();
for (let f = 1; f <= FRAMES; f++) {
    straight.rb.advanceFrame([input(0, f), input(1, f)]);
    if (PRINT_AT.includes(f)) hashAt.set(f, straight.rb.frameHash(f));
}

const late = makeArena(0);
for (let f = 1; f <= FRAMES; f++) {
    late.rb.advanceFrame(input(0, f));
    if (f > LATE) late.rb.receiveRemoteInput(f - LATE, 1, input(1, f - LATE));
}
for (let f = FRAMES - LATE + 1; f <= FRAMES; f++) late.rb.receiveRemoteInput(f, 1, input(1, f));
const st = late.rb.stats();

const lines = [`DET scenario stacked-arena frames=${FRAMES} late=${LATE} bodies=${straight.bodies.length}`,
               `DET frame 0 ${straight.rb.frameHash(0)}`];
for (const f of PRINT_AT) lines.push(`DET frame ${f} ${hashAt.get(f)}`);
straight.bodies.forEach((b, i) => {
    lines.push(`DET body ${i} pose ${hex(straight.world.pose(b))}`);
    lines.push(`DET body ${i} vel ${hex(straight.world.velocity(b))}`);
});
const lateMatches = late.rb.frameHash(FRAMES) === straight.rb.frameHash(FRAMES);
lines.push(`DET rollback-final-matches-straight ${lateMatches}`);
for (const l of lines) console.log(l);

assert(st.rollbackCount > 0 && st.confirmedThrough === FRAMES,
    `the late run should roll back and confirm every frame: ${JSON.stringify(st)}`);
if (!lateMatches) {
    // The first frame still held that differs, and what differs in it.
    const bad = straight.rb.bisectDesync((f) => late.rb.frameHash(f)).firstBadFrame;
    const phys = straight.tl.diff(straight.rb.frameHash(bad), late.rb.frameHash(bad), late.tl).tracks.phys;
    assert(false, `after ${st.rollbackCount} rollbacks the late run ended at ${late.rb.frameHash(FRAMES)}, the straight run at `
        + `${straight.rb.frameHash(FRAMES)}; at frame ${bad} ${phys.changedRecordCount} records differ: ${JSON.stringify(phys.changedRecords)}`);
}
const first = lines.findIndex((l, i) => l !== GOLDEN[i]);
assert(first < 0 && lines.length === GOLDEN.length,
    `differs from the cross-machine golden at line ${first}:\n  got      ${lines[first]}\n  expected ${GOLDEN[first]}`);
console.log(`PASS test_determinism_golden: ${GOLDEN.length} lines bit for bit, rollbacks=${st.rollbackCount}, resimulated=${st.totalFramesResimulated}`);
