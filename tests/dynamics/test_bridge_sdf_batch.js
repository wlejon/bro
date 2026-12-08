// Tests Iteration 2 dynamics bridges:
// 1. 3D implicit @cpu SDF kernel field (`domain: 'sdf'`) with a hollow cave chamber,
//    an open tunnel arch, and a large planetary world origin (`[0, 0, 715000]`):
//    - sampleField, sampleFieldNormal, sampleFieldBatch
//    - sphere-traced raycast hitting cave wall & passing cleanly through the tunnel
//    - moveCapsule walking through the tunnel & colliding with curved cave overhang
//    - dynamic rigid body bouncing cleanly inside the 3D SDF chamber (outward normals)
// 2. Zero-allocation `world.raycastBatch` across SDF + Plane + InstanceTable + rigid body.
// 3. Direct `bro.scene` `InstancedMesh` passed as `data` to `addInstanceTable` / `updateInstanceTable`.

const eps = 0.25;
function near(a, b, tol, msg) {
    assert(Math.abs(a - b) <= tol, `${msg}: got ${a}, expected ${b} (tol ${tol})`);
}

// ---------------------------------------------------------------------------
// 1. 3D Implicit SDF Cave + Tunnel Arch at Planetary Coordinates (origin = 715 km)
// ---------------------------------------------------------------------------
// Solid rock block: box of half-extent [24, 14, 24] centered at local (0, 0, 0).
// Carved out:
//   - Spherical chamber of radius 8 centered at (0, 0, 0)
//   - Horizontal cylindrical tunnel of radius 3.2 running along +Z/-Z at y = -3.0 (so floor is around y = -6.2)
// Convention: < 0 is solid rock, > 0 is open air.
const sdfMod = bro.kernel.compile(`
@kernel @cpu
fn k_cave_sdf(x: f32, y: f32, z: f32) -> f32 {
    // Rock mass AABB: negative inside [-24..24, -14..14, -24..24], positive outside
    let qx = abs(x) - 24.0;
    let qy = abs(y) - 14.0;
    let qz = abs(z) - 24.0;
    let outx = max(qx, 0.0);
    let outy = max(qy, 0.0);
    let outz = max(qz, 0.0);
    let rock = sqrt(outx * outx + outy * outy + outz * outz) + min(max(qx, max(qy, qz)), 0.0);

    // Spherical chamber carved inside (positive inside chamber -> air)
    let chamber = 8.0 - sqrt(x * x + y * y + z * z);

    // Cylindrical tunnel along Z at (x = 0, y = -3.0), radius 3.2 (positive inside tunnel -> air)
    let ty = y + 3.0;
    let tunnel = 3.2 - sqrt(x * x + ty * ty);

    // Final SDF: solid where rock < 0 AND outside chamber AND outside tunnel
    return max(rock, max(chamber, tunnel));
}
`);

const ORIGIN = [0, 0, 715000];
const w = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
const sdfBody = w.addKernelField({
    kernel: sdfMod.kernel('k_cave_sdf'),
    domain: 'sdf',
    origin: ORIGIN,
    bounds: {
        min: [ORIGIN[0] - 28, ORIGIN[1] - 18, ORIGIN[2] - 28],
        max: [ORIGIN[0] + 28, ORIGIN[1] + 18, ORIGIN[2] + 28],
    },
    cell: 0.75,
    patchCells: 12,
    layers: 1,
});
assert(sdfBody >= 0, 'addKernelField sdf returned valid body id');

// Center of chamber should be open air (+8.0)
near(w.sampleField(sdfBody, [0, 0, 715000]), 8.0, 1e-3, 'chamber center air distance');
// Rock wall at x = 10, y = 0 should be solid (-2.0)
near(w.sampleField(sdfBody, [10, 0, 715000]), -2.0, 1e-3, 'chamber rock wall distance');
// Tunnel mouth at x = 0, y = -3, z = 715020 should be open air (+3.2)
near(w.sampleField(sdfBody, [0, -3, 715020]), 3.2, 1e-3, 'tunnel interior air distance');

// Outward normal at x = +8 on chamber wall points inward toward chamber air (-X)!
const nWall = w.sampleFieldNormal(sdfBody, [8, 0, 715000], 0.25);
assert(nWall[0] < -0.95 && Math.abs(nWall[1]) < 0.1 && Math.abs(nWall[2]) < 0.1,
    `chamber wall normal points into air (-X), got [${nWall}]`);

// sampleFieldBatch for 3D SDF
const batchPts = new Float64Array([
    0, 0, 715000,
    10, 0, 715000,
    0, -3, 715020,
]);
const batchOut = new Float64Array(3);
w.sampleFieldBatch(sdfBody, batchPts, batchOut);
near(batchOut[0], 8.0, 1e-3, 'batch[0]');
near(batchOut[1], -2.0, 1e-3, 'batch[1]');
near(batchOut[2], 3.2, 1e-3, 'batch[2]');

// Raycast from chamber center along +X hits chamber wall at distance 8.0
const rWall = w.raycast([0, 0, 715000], [1, 0, 0], 50, 1);
assert(rWall && rWall.body === sdfBody, 'SDF raycast hit chamber wall');
near(rWall.distance, 8.0, 0.15, 'SDF raycast chamber wall distance');
assert(rWall.normal[0] < -0.9, `SDF raycast normal points toward air (-X), got [${rWall.normal}]`);

// Raycast straight through the open tunnel along +Z from (0, -3, 715000) should NOT hit anything!
const rTunnel = w.raycast([0, -3, 715000], [0, 0, 1], 40, 1);
assert(rTunnel === null, `Ray through open tunnel should miss, got dist=${rTunnel?.distance}`);

// Capsule walking along the tunnel passes cleanly from z=715016 to z=715004!
const cap = { a: [0, -0.5, 0], b: [0, 0.5, 0], radius: 0.45 };
let capPos = [0, -3.0, 715016];
for (let i = 0; i < 12; i++) {
    const mv = w.moveCapsule(capPos, cap, [0, 0, -1.0], [0, 0, -4.0], 1);
    capPos = mv.position;
}
assert(capPos[2] < 715005.5, `Capsule walked through open SDF tunnel, ended at z=${capPos[2]}`);

// Capsule pushed sideways into the curved chamber wall stops cleanly near x <= 8 - radius!
let sidePos = [5.0, 0.0, 715000.0];
for (let i = 0; i < 12; i++) {
    const mv = w.moveCapsule(sidePos, cap, [0.8, 0, 0], [4, 0, 0], 1);
    sidePos = mv.position;
}
assert(sidePos[0] < 7.85 && sidePos[0] > 6.8, `Capsule stopped against curved SDF chamber wall, x=${sidePos[0]}`);

// Dynamic Box3D sphere dropped inside the chamber lands on the curved cave floor (around y = -8 + radius = -7.5)
// and does NOT get pulled downward through the rock!
const ball = w.addSphere({ position: [0, -3.0, 715000.0], radius: 0.5, mass: 10, restitution: 0.1, layers: 2, mask: 0xffffffff });
for (let i = 0; i < 150; i++) w.step(1 / 60, 4);
const ballPose = w.pose(ball);
assert(ballPose[1] > -8.1 && ballPose[1] < -6.8,
    `Dynamic ball settled on curved SDF cave floor (expected ~-7.5), got y=${ballPose[1]}`);
const ballPoseD = w.poseD(ball);
assert(ballPoseD instanceof Float64Array && ballPoseD.length === 7, 'poseD returns Float64Array(7)');
near(ballPoseD[2], 715000.0, 0.2, 'poseD preserves planetary Z coordinate');
const ballPoseOut = new Float64Array(7);
assert(w.poseD(ball, ballPoseOut) === ballPoseOut, 'poseD writes in-place into out Float64Array');
near(ballPoseOut[1], ballPoseD[1], 1e-9, 'poseD in-place matches allocating poseD');

// Test updateKernelField origin shift
w.updateKernelField(sdfBody, { origin: [100, 0, 715000] });
near(w.sampleField(sdfBody, [100, 0, 715000]), 8.0, 1e-3, 'updated SDF origin chamber center');
w.updateKernelField(sdfBody, { origin: ORIGIN });

// ---------------------------------------------------------------------------
// 2. Direct InstancedMesh -> addInstanceTable / updateInstanceTable
// ---------------------------------------------------------------------------
const canvas = document.createElement('canvas');
canvas.width = 64;
canvas.height = 64;
const scene = canvas.getContext('scene');
assert(scene, 'created scene context for InstancedMesh test');

// Unit box mesh of size 1x2x1 (half-extents 0.5, 1, 0.5) shifted vertically to [0..2]
// (localBounds center = (0, 1, 0), half = (0.5, 1.0, 0.5))
const boxMesh = bro.mesh.Mesh.box(0.5, 1.0, 0.5);
boxMesh.translate(0, 1, 0);

const im = scene.createInstancedMesh({ mesh: boxMesh });
// Instance 0: at (30, 0, 715000), scale (2, 3, 2) -> box center (30, 3, 715000), half (1, 3, 1)
// Instance 1: at (50, 0, 715000), rotated 45 deg around Y, scale (4, 2, 1) -> center (50, 2, 715000), half (2, 2, 0.5)
const c45 = Math.SQRT1_2, s45 = Math.SQRT1_2;
const imData = new Float32Array([
    // Instance 0: scale (2,3,2), translate (30, 0, 0) (world origin supplied via opts.origin)
    2, 0, 0, 30,
    0, 3, 0, 0,
    0, 0, 2, 0,
    1, 1, 1, 1,
    // Instance 1: rotate Y 45deg * scale(4, 2, 1), translate (50, 0, 0)
    4 * c45, 0, 1 * s45, 50,
    0,       2, 0,       0,
   -4 * s45, 0, 1 * c45, 0,
    1, 1, 1, 1,
]);
im.setInstances(imData, 2);

const LAYER_PILLAR = 4;
const imTable = w.addInstanceTable({
    shape: 'box',
    data: im,
    origin: ORIGIN,
    layers: LAYER_PILLAR,
});
assert(imTable >= 0, 'addInstanceTable accepted InstancedMesh directly');

// Ray toward instance 0 at y = 3 (shifted localBounds center!) hits x = 29 (30 - 1)
const rIm0 = w.raycast([20, 3, 715000], [1, 0, 0], 50, LAYER_PILLAR);
assert(rIm0 && rIm0.body === imTable && rIm0.instance === 0, 'raycast hit InstancedMesh instance 0');
near(rIm0.distance, 9.0, 0.05, 'InstancedMesh instance 0 hit distance');

// Ray above instance 0 (y = 7 > 6) misses!
assert(w.raycast([20, 7, 715000], [1, 0, 0], 50, LAYER_PILLAR) === null, 'ray above InstancedMesh instance 0 misses');

// Ray toward rotated instance 1 at y = 2 hits
const rIm1 = w.raycast([50, 2, 715010], [0, 0, -1], 30, LAYER_PILLAR);
assert(rIm1 && rIm1.body === imTable && rIm1.instance === 1, 'raycast hit rotated InstancedMesh instance 1');

// ---------------------------------------------------------------------------
// 3. Zero-Allocation raycastBatch across SDF + InstancedMesh
// ---------------------------------------------------------------------------
const origins = new Float64Array([
    0, 0, 715000,      // ray 0: hits SDF chamber wall at +X (dist ~8)
    0, -3, 715000,     // ray 1: straight through open SDF tunnel (+Z) -> miss
    20, 3, 715000,     // ray 2: hits InstancedMesh instance 0 at dist 9
    50, 2, 715010,     // ray 3: hits InstancedMesh instance 1
]);
const dirs = new Float64Array([
    1, 0, 0,
    0, 0, 1,
    1, 0, 0,
    0, 0, -1,
]);
const maxDists = new Float64Array([40, 40, 40, 30]);
const outHits = new Float64Array(4 * 9);
const hitCount = w.raycastBatch(origins, dirs, maxDists, outHits, 1 | LAYER_PILLAR);
assert(hitCount === 3, `raycastBatch hitCount expected 3, got ${hitCount}`);

// Ray 0
near(outHits[0], 8.0, 0.15, 'batch ray 0 distance');
assert(outHits[7] === sdfBody && outHits[8] === -1, `batch ray 0 body/instance: ${outHits[7]}, ${outHits[8]}`);
// Ray 1 (miss)
assert(outHits[9] === -1 && outHits[9 + 7] === -1, 'batch ray 1 missed');
// Ray 2
near(outHits[18], 9.0, 0.05, 'batch ray 2 distance');
assert(outHits[18 + 7] === imTable && outHits[18 + 8] === 0, 'batch ray 2 hit imTable instance 0');
// Ray 3
assert(outHits[27] > 0 && outHits[27 + 7] === imTable && outHits[27 + 8] === 1, 'batch ray 3 hit imTable instance 1');

// Allocating overload (out = null) + scalar maxDistance
const allocHits = w.raycastBatch(origins, dirs, 40, null, 1 | LAYER_PILLAR);
assert(allocHits instanceof Float64Array && allocHits.length === 36, 'allocating raycastBatch returns Float64Array(36)');
near(allocHits[18], 9.0, 0.05, 'allocating raycastBatch ray 2 distance');

w.destroy();
console.log('PASS test_bridge_sdf_batch');
