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
// GOLDEN was made on macOS arm64 (Clang) and matched bit for bit on Linux x86_64 (GCC), at bro
// a7632cc3 and box3d c6df43e. A first differing frame hash says when two runs parted; a differing
// body line says which body. A change that is meant to change the simulation (Box3D's solver,
// the timeline's dynamics encoding, this scene) changes them all: then make GOLDEN anew from this
// test's DET lines, and check that another OS or architecture prints the same before committing it.

const GOLDEN = [
    'DET scenario stacked-arena frames=600 late=4 bodies=9',
    'DET frame 0 a8b49a74f7fbefa20d6ee2d00debd988be02f65d1b0c446044cd922b7dcdadeb',
    'DET frame 1 e8cd0758df275ed23b3b4d8cfd4a372728667b2d1fdd8571e8e4caf9aaca2b41',
    'DET frame 2 5b6d9ae9d2e6da9d777539e4e59ea830dee0fd51803c64ddf7b5c616dfb4952b',
    'DET frame 3 17de56a7f351b2ae9570653ffeae2252e091713e82fdd4648adf446586eedcc3',
    'DET frame 5 7a0041aad04bcf1dcfe8d93a2c292585999dbb93729244bb070051471c8b3b60',
    'DET frame 10 ed17d754159a94f1570cca3926fb3cf26a712e6e7dee028dc725023a8597ec0b',
    'DET frame 20 31d7577c250d588ff62a5b9b2ce02ec99e12d7c27326119f697d66c683b8e2a8',
    'DET frame 30 9ccf459105f3909a8bdf07112b5be62d014284072bfc980966007537d2f6aa03',
    'DET frame 50 25e3fc5bd7b63045db492e0393f6a4788991bdd4268f7b103841cc14e06a6949',
    'DET frame 75 6fdc46c666e5a59d07db1a75f1251a0a9c6befcbc517ee551f6d78964a6987e1',
    'DET frame 100 043508e9ba077d096602218c9868ffd8e08bf973293086d43af8942f1ec0b172',
    'DET frame 150 e5d1821516ed6393d15eefeb94c320259c391a8e79f44a34991460e725cd4e07',
    'DET frame 200 bb80ebeacd14b57acdf7a81ab384732391c9f28e7117350a5a3b72871f1a20df',
    'DET frame 250 69f26bf73be93984fa14a0461247a52db50a2f19589c77abeb199b9ac2bb4193',
    'DET frame 300 43965aed04a2a126e620484b35d68d294ac1fde76f77cdae75774856c75eafe2',
    'DET frame 350 1376582f3ae9a7099ccc0ca8be1b737abceae28e94b77092e410d62e60d44cb8',
    'DET frame 400 85acaa3a41639793f8a72448e8b314b47939bc9367a9f7188b49e587bfd836b1',
    'DET frame 450 b8557927a3e5688c26b1e223b08e445dce64031660e4c1769cb08874056f6fe4',
    'DET frame 500 3a0f6f624857d3735c35aaa51d2203c7ce59d9fd5cbc52abb8192a3465080c0c',
    'DET frame 550 7c68aa31c24da6199c43a6f1cfc4bcc300cbc0bca3894946749d84b9e43e9a1d',
    'DET frame 600 cfdef260cc53e2e74fea9b57c8a1af574b390717dfb8895cd3b939507101ddfe',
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
    return { world, bodies, rb };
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
assert(lateMatches, `after ${st.rollbackCount} rollbacks the late run ended at ${late.rb.frameHash(FRAMES)}, the straight run at ${straight.rb.frameHash(FRAMES)}`);
const first = lines.findIndex((l, i) => l !== GOLDEN[i]);
assert(first < 0 && lines.length === GOLDEN.length,
    `differs from the cross-machine golden at line ${first}:\n  got      ${lines[first]}\n  expected ${GOLDEN[first]}`);
console.log(`PASS test_determinism_golden: ${GOLDEN.length} lines bit for bit, rollbacks=${st.rollbackCount}, resimulated=${st.totalFramesResimulated}`);
