// Cross-machine determinism golden: a fixed stacked-box scene, stepped with bro.timeline.s
// full-world Box3D snapshots, must come to the same bits on every machine.
//
// Six boxes stacked on the ground, two strikers driven by a fixed input stream and a heavy ball
// dropped off-centre that brings the stack down (Box3D's default warm starting and contact
// recycling). Every tenth frame it goes back five and
// runs them again, which has to come out the same. Each frame hash covers
// the whole Box3D world and chains every frame before it. The DET lines it prints (frame hashes at
// fixed frames, every body's final pose and velocity as float bits) are compared with GOLDEN.
//
// GOLDEN body float bits were verified bit-for-bit identical on macOS arm64 (Clang) and Linux
// x86_64 (GCC) at bro a7632cc3 / box3d c6df43e; frame hashes were updated for the BWR1 full
// World::Impl + Box3D snapshot envelope (bodies and joints that come and go)
// with all 18 body pose/velocity float-bit lines unchanged. A first differing frame hash says
// when two runs parted; a differing body line says which body. A change that is meant to change
// the simulation (Box3D's solver, the timeline's dynamics encoding, this scene) changes them all:
// then make GOLDEN anew from this test's DET lines, and check that another OS or architecture
// prints the same before committing it.

const GOLDEN = [
    'DET scenario stacked-arena frames=600 bodies=9',
    'DET frame 0 6f134f3251c7c009874cb744dda3b6f2db36e55a5ef390d2045b33e907cd1cc1',
    'DET frame 10 d2b06dc0c215bc717de694d3aaffab02d53787c2cf66df4fcd1da66a2fd98a3a',
    'DET frame 20 cad62f7cc5f26ca09a323cefcb936da8dd7d022fc53fb25b461d3e8a14ae521e',
    'DET frame 30 22cea1d34c77a61621f782ac4ce2994efda5938f1c223427831b19129fc65116',
    'DET frame 50 5c044278a7037542c1bf49f2d748fd8931e53fa7b859ac204198ed10283e8c6d',
    'DET frame 100 822ac57e93fc189d64d3aec3d7f792f3293e281225c9e57ac30314290a4d78ae',
    'DET frame 150 60987965e8f00afda7654fc0e7f0018d5537b1871c02a320370b0b15d55384c9',
    'DET frame 200 eb2c812f1e717cbe42d17f94be49583a5b8581b74053687009f62cfb4012d137',
    'DET frame 250 db1de6e95c6bc0ccd0deb854ac870402d09e41bfb511e0314e6d7ccfe146d0a4',
    'DET frame 300 da5d5ad68978bfa25b738f7378c60e64ce3385dad5eb421f3f5730c5b9e92110',
    'DET frame 350 1eb1cf94b767faf59546aa47d97ec0a22127fbeec19a9e4752a08cb0a6c0f568',
    'DET frame 400 cb09e98e6baee8821ab62f5a3c2ba701cd3575c5b602e1461723b6385729c80a',
    'DET frame 450 9efb936d269b706cbbc79d6f3153a3d99ed03d39b81d162c6b35ec7ac1d9696f',
    'DET frame 500 7b323c14918dc225c787e6f55640049edc053e08b8519e2ea60f8e0a3080b284',
    'DET frame 550 9e1ab223f4817efed7b23d7ed89bcc6affd3608c650050885bfa8fa8d0909f0a',
    'DET frame 600 85bc233cb7f80287e95441fa62504d5930e3ad3d44e996b52169a2e5f132ad71',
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
];

const FRAMES = 600;
const PRINT_AT = [10, 20, 30, 50, 100, 150, 200, 250, 300, 350, 400, 450, 500, 550, 600];

function makeArena() {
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
        world.applyImpulse(body, [fx, 0, fz], [0, 0, 0]);
    };
    const tick = (inputs, frame) => {
        push(p0, inputs[0] | 0, 1);
        push(p1, inputs[1] | 0, -1);
        world.step(1 / 60, 4);
        if (frame % 50 === 0) score = { hits: score.hits + (inputs[0] !== 0) + (inputs[1] !== 0), frame };
    };
    return { world, bodies, tl, tick };
}

// Integer-only input stream, the same on every machine.
function input(player, frame) {
    const m = (Math.imul(frame * 1103515245 + (player + 1) * 12345, 2654435761) >>> 0) % 23;
    return m < 3 ? 1 : m < 6 ? -1 : m === 6 ? 2 : m === 7 ? -2 : 0;
}

const bits = new Uint32Array(1), f32 = new Float32Array(bits.buffer);
const hex = (values) => Array.from(values, (v) => { f32[0] = v; return bits[0].toString(16).padStart(8, '0'); }).join(' ');

// Every tenth frame the world goes back five and runs them again, as a match does.
const arena = makeArena();
const hashAt = new Map([[0, arena.tl.checkpoint("0")]]);
let back = "";
for (let f = 1; f <= FRAMES; f++) {
    const run = (n) => arena.tick([input(0, n), input(1, n)], n);
    run(f);
    if (f % 10 === 5) back = arena.tl.checkpoint(`back ${f}`);
    if (f % 10 !== 0) continue;
    const once = arena.tl.checkpoint(`${f}`);
    arena.tl.restore(back);
    for (let n = f - 4; n <= f; n++) run(n);
    const twice = arena.tl.checkpoint(`${f}`);
    assert(arena.tl.diff(once, twice).identical, `frame ${f} is not the same when run again`);
    if (PRINT_AT.includes(f)) hashAt.set(f, twice);
}

const lines = [`DET scenario stacked-arena frames=${FRAMES} bodies=${arena.bodies.length}`,
               `DET frame 0 ${hashAt.get(0)}`];
for (const f of PRINT_AT) lines.push(`DET frame ${f} ${hashAt.get(f)}`);
arena.bodies.forEach((b, i) => {
    lines.push(`DET body ${i} pose ${hex(arena.world.pose(b))}`);
    lines.push(`DET body ${i} vel ${hex(arena.world.velocity(b))}`);
});
for (const l of lines) console.log(l);

const first = lines.findIndex((l, i) => l !== GOLDEN[i]);
assert(first < 0 && lines.length === GOLDEN.length,
    `differs from the cross-machine golden at line ${first}:\n  got      ${lines[first]}\n  expected ${GOLDEN[first]}`);
console.log(`PASS test_determinism_golden: ${GOLDEN.length} lines bit for bit`);
