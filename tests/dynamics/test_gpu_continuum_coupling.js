// test_gpu_continuum_coupling.js — Verify two-way coupling between bro.dynamics
// (Box3D rigid bodies & heightfields) and bro.kernel GPU continuum fields:
//   1. world.syncColliders(null, colliderBuf) -> 64-byte collider/velocity rows
//   2. GPU .bk buoyancy + wave-drag kernel -> 32-byte impulse rows
//   3. world.applyImpulsesBatch(impulseBuf) -> floats & damps rigid crates on GPU fluid
//   4. world.updateHeightField(body, { heights: gpuHeightBuf, ... }) -> live terrain collision

const w = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });

// 1. Add a Box3D heightfield initially flat at y = -2.0
const NX = 16;
const NZ = 16;
const initHeights = new Float32Array(NX * NZ).fill(-2.0);
const hfBody = w.addHeightField({
    heights: initHeights,
    countX: NX,
    countZ: NZ,
    scale: [1.0, 1.0, 1.0],
    minHeight: -5.0,
    maxHeight: 5.0,
    position: [-8.0, 0.0, -8.0],
});

// 2. Add two buoyant dynamic crates and one sleeping/dry crate far above water
const crateA = w.addBox({ position: [0.0, 0.2, 0.0], half: [0.5, 0.5, 0.5], mass: 40.0 });
const crateB = w.addBox({ position: [2.0, 0.8, 0.0], half: [0.4, 0.4, 0.4], mass: 25.0 });
const dryCrate = w.addBox({ position: [0.0, 12.0, 0.0], half: [0.5, 0.5, 0.5], mass: 20.0, gravityScale: 0.0 });

const MAX_BODIES = 16;
const useGpu = !!bro.kernel.gpu;
const colBuf = bro.kernel.createBuffer(MAX_BODIES * 64, { residency: useGpu ? 'gpu' : 'host' });
const impBuf = bro.kernel.createBuffer(MAX_BODIES * 32, { residency: useGpu ? 'gpu' : 'host' });
const hfBuf = bro.kernel.createBuffer(NX * NZ * 4, { residency: useGpu ? 'gpu' : 'host' });

// GPU .bk continuum buoyancy + lateral current + angular righting kernel,
// plus a heightfield mound generator kernel.
const simMod = bro.kernel.compile(`
    @kernel @grid(1)
    pub fn compute_buoyancy(
        g: grid<1>,
        colliders: read_store<f32, 1>,
        count: i32,
        water_y: f32,
        dt: f32,
        impulses: write_store<f32, 1>,
    ) {
        let i: i32 = g.x();
        if (i >= count) { return; }
        let c: i32 = i * 16;
        let o: i32 = i * 8;
        let py: f32 = colliders[c + 1];
        let hy: f32 = colliders[c + 9];
        let mass: f32 = colliders[c + 11];
        let vx: f32 = colliders[c + 12];
        let vy: f32 = colliders[c + 13];
        let vz: f32 = colliders[c + 14];
        let body_id: f32 = colliders[c + 15];

        let bottom: f32 = py - hy;
        let depth: f32 = water_y - bottom;
        var sub: f32 = depth / (2.0 * hy);
        if (sub < 0.0) { sub = 0.0; }
        if (sub > 1.0) { sub = 1.0; }

        var ix: f32 = 0.0;
        var iy: f32 = 0.0;
        var iz: f32 = 0.0;
        if (sub > 0.0 && mass > 0.0) {
            // 2.0x weight when fully submerged -> equilibrates at ~50% submergence (py ~ water_y)
            let buoy_f: f32 = mass * 9.81 * 2.0 * sub;
            let drag_y: f32 = -vy * mass * 3.5 * sub;
            let current_x: f32 = (1.5 - vx) * mass * 1.2 * sub;
            let drag_z: f32 = -vz * mass * 2.0 * sub;
            ix = current_x * dt;
            iy = (buoy_f + drag_y) * dt;
            iz = drag_z * dt;
        }
        impulses[o + 0] = body_id;
        impulses[o + 1] = ix;
        impulses[o + 2] = iy;
        impulses[o + 3] = iz;
        impulses[o + 4] = 0.0;
        impulses[o + 5] = 0.0;
        impulses[o + 6] = 0.0;
        impulses[o + 7] = 0.0;
    }

    @kernel @grid(1)
    pub fn raise_seabed(
        g: grid<1>,
        height_val: f32,
        out_h: write_store<f32, 1>,
    ) {
        let i: i32 = g.x();
        out_h[i] = height_val;
    }
`, { file: 'dynamics_gpu_coupling_test.bk' });

const kBuoy = simMod.kernel('compute_buoyancy');
const kRaise = simMod.kernel('raise_seabed');
const dispatch1D = (k, n, ...args) => (useGpu ? k.dispatch(n, ...args) : k.run(n, ...args));

// Verify collider export layout matches our 3 dynamic bodies
const colCheck = new Float32Array(MAX_BODIES * 16);
const nCheck = w.syncColliders(null, colCheck);
assert(nCheck === 3, `expected 3 dynamic colliders, got ${nCheck}`);

const dt = 1.0 / 60.0;
const waterY = 0.5;
let lastApplied = 0;
for (let step = 0; step < 180; step++) {
    const nCol = w.syncColliders(null, colBuf);
    assert(nCol === 3, `expected 3 dynamic colliders each step, got ${nCol}`);
    dispatch1D(kBuoy, nCol, colBuf, nCol, waterY, dt, impBuf);
    lastApplied = w.applyImpulsesBatch(impBuf, { count: nCol });
    w.step(dt);
}

const pA = w.pose(crateA);
const pB = w.pose(crateB);
const pDry = w.pose(dryCrate);
console.log('Buoyancy equilibrium:', JSON.stringify({
    useGpu,
    applied: lastApplied,
    crateA: [Number(pA[0].toFixed(2)), Number(pA[1].toFixed(2))],
    crateB: [Number(pB[0].toFixed(2)), Number(pB[1].toFixed(2))],
    dryY: Number(pDry[1].toFixed(2)),
}));

// Dry crate had zero impulse and zero gravity -> untouched at y = 12.0, only 2 wet crates pushed
assert(lastApplied === 2, `expected 2 submerged crates pushed (dry skipped), got ${lastApplied}`);
assert(Math.abs(pDry[1] - 12.0) < 0.01, `dry crate remained undisturbed at y=${pDry[1]}`);
// Both wet crates float near waterY = 0.5 and drifted +X in the current!
assert(pA[1] > 0.25 && pA[1] < 0.75, `crateA should float near y=0.5, got y=${pA[1]}`);
assert(pB[1] > 0.25 && pB[1] < 0.75, `crateB should float near y=0.5, got y=${pB[1]}`);
assert(pA[0] > 1.0, `crateA should drift +X in GPU current, got x=${pA[0]}`);

// 3. Test live GPU-backed updateHeightField: drop a heavy stone onto y=-2, then raise seabed to y=+1.0!
const stone = w.addBox({ position: [-3.0, -0.5, -2.0], half: [0.4, 0.4, 0.4], mass: 100.0 });
for (let i = 0; i < 60; i++) w.step(dt);
const stoneLow = w.pose(stone)[1];
assert(stoneLow < -1.3 && stoneLow > -2.0, `stone settled on y=-2 heightfield, got y=${stoneLow}`);

// Raise seabed to y = +1.0 via GPU KernelBuffer and updateHeightField!
dispatch1D(kRaise, NX * NZ, 1.0, hfBuf);
const updated = w.updateHeightField(hfBody, {
    heights: hfBuf,
    countX: NX,
    countZ: NZ,
    scale: [1.0, 1.0, 1.0],
    minHeight: -5.0,
    maxHeight: 5.0,
});
assert(updated === true, 'updateHeightField succeeded from KernelBuffer');

// Drop a second stone above the newly raised seabed at y = +2.5 and verify it lands at y ~ +1.4!
const stone2 = w.addBox({ position: [-3.0, 2.5, 2.0], half: [0.4, 0.4, 0.4], mass: 100.0 });
for (let i = 0; i < 60; i++) w.step(dt);
const stone2Y = w.pose(stone2)[1];
console.log('Raised seabed landing y:', stone2Y.toFixed(3));
assert(stone2Y > 1.25 && stone2Y < 1.65, `stone2 landed on raised y=+1.0 heightfield, got y=${stone2Y}`);

colBuf.destroy();
impBuf.destroy();
hfBuf.destroy();
w.destroy();
console.log('PASS: test_gpu_continuum_coupling');
