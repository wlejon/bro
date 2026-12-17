// End-to-end test for zero-copy shared GPU VRAM between bro.tensor.GpuTensor
// and bro engine KernelBuffers (`bro.tensor.createSharedBuffer` /
// `bro.kernel.createSharedTensor`):
//   1. Neural/DiffTape + `.bk` kernel writes deformed 64B PackedVertex rows directly
//      into `shared.tensor` on brotensor's GPU stream.
//   2. `shared.syncToEngine()` hands off with 0 D2D copies; `MeshNode.setVertexBuffer`
//      renders the exact same physical VRAM (including via `bro.kernel.fromTensor(shared.tensor)`).
//   3. Hardware RT `scene.raycastBatch` hits the neural-deformed surface at both poses.
//   4. A second shared buffer written by `bro.tensor` drives `bro.dynamics.applyImpulsesBatch`.

bro.tensor.init();

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '256');
canvas.setAttribute('height', '192');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
// A tensor GPU that is not the engine's Vulkan device (WSL: CUDA on the card,
// the scene on llvmpipe) shares no memory with it: there is nothing to test.
const probe = scene && bro.tensor.createSharedBuffer(1, 16);
const unshared = probe && !probe.zeroCopy && /not the engine's Vulkan device/.test(probe.why || '');
if (!scene) {
    missingGpuContext('scene');
} else if (unshared) {
    skipTest(`no zero-copy here: ${probe.why} (tensor on ${bro.tensor.backend})`);
} else {
    scene.setAmbient(0.25, 0.25, 0.28);
    scene.setCamera({
        fov: 48,
        near: 0.1,
        far: 60,
        position: [0.0, 2.5, 6.0],
        target: [0.0, 1.0, 0.0],
        up: [0, 1, 0],
    });
    scene.createLight({
        type: 'directional',
        direction: [0.0, -0.85, 0.52],
        color: [1.0, 0.96, 0.9],
        intensity: 2.6,
        castShadow: true,
    });

    const floor = scene.createMesh({
        name: 'Floor',
        mesh: Mesh.box(12.0, 0.2, 12.0),
        color: [0.7, 0.72, 0.74, 1.0],
        roughness: 0.9,
        metallic: 0.0,
        castsShadow: false,
    });
    floor.setPosition(0, -0.1, 0);

    // Static slab topology (top face at local y = +0.1) whose vertices are driven zero-copy via shared tensor!
    const baseMesh = Mesh.box(2.4, 0.2, 2.4);
    baseMesh.computeNormals();
    const numVerts = baseMesh.vertexCount;
    const srcPosT = bro.tensor.createTensor(numVerts, 3);
    srcPosT.upload(baseMesh.positions);
    const srcNrmT = bro.tensor.createTensor(numVerts, 3);
    srcNrmT.upload(baseMesh.normals);

    // 64B PackedVertex = 16 floats/vertex
    const sharedVerts = bro.tensor.createSharedBuffer(numVerts, 16);
    assert(sharedVerts.zeroCopy === true, `Expected zeroCopy=true on ${bro.tensor.backend}, got ${sharedVerts.zeroCopy}`);
    assert(sharedVerts.byteLength === numVerts * 64, `Unexpected byteLength ${sharedVerts.byteLength}`);

    // Verify `bro.kernel.fromTensor(sharedVerts.tensor)` resolves directly to the engine ComputeBuffer!
    const aliasedKb = bro.kernel.fromTensor(sharedVerts.tensor);

    // `.bk` kernel writing 64B PackedVertex slab shifted vertically by `y_off[0]` directly into `sharedVerts.tensor`.
    const bkMod = bro.kernel.compile(`
    @kernel @grid(1)
    pub fn write_slab(
        g: grid<1>,
        src_pos: read_store<f32, 1>,
        src_nrm: read_store<f32, 1>,
        y_off: read_store<f32, 1>,
        verts: write_store<f32, 1>,
    ) {
        let i: i32 = g.x();
        let s: i32 = i * 3;
        let d: i32 = i * 16;
        let dy: f32 = y_off[0];
        verts[d + 0] = src_pos[s + 0];
        verts[d + 1] = src_pos[s + 1] + dy;
        verts[d + 2] = src_pos[s + 2];
        verts[d + 3] = src_nrm[s + 0];
        verts[d + 4] = src_nrm[s + 1];
        verts[d + 5] = src_nrm[s + 2];
        verts[d + 6] = 0.0; verts[d + 7] = 0.0;
        verts[d + 8] = 0.9; verts[d + 9] = 0.35; verts[d + 10] = 0.2; verts[d + 11] = 1.0;
        verts[d + 12] = 1.0; verts[d + 13] = 0.0; verts[d + 14] = 0.0; verts[d + 15] = 1.0;
    }
    `, { file: 'shared_slab.bk' });

    const yTensor = bro.tensor.createTensor(1, 1);
    const kWrite = bkMod.kernel('write_slab');

    const slabNode = scene.createMesh({
        name: 'SharedSlab',
        mesh: baseMesh,
        color: [1, 1, 1, 1],
        castsShadow: true,
        vertexColorTint: true,
    });

    // Pose A: center y = 1.15 -> top face at y = 1.25 -> ray from y=5 hits at dist = 3.75m!
    yTensor.upload(new Float32Array([1.15]));
    bro.kernel.dispatchTensors(kWrite, numVerts, srcPosT, srcNrmT, yTensor, sharedVerts.tensor);
    sharedVerts.syncToEngine();
    slabNode.setVertexBuffer(aliasedKb, {
        vertexCount: numVerts,
        boundsMin: [-1.5, 0.0, -1.5],
        boundsMax: [1.5, 4.0, 1.5],
    });

    flush();
    advanceTime(16);
    flush();

    const hitA = scene.raycastBatch(new Float32Array([0, 5, 0]), new Float32Array([0, -1, 0]), 10.0);
    const distA = hitA[0];
    console.log(`Zero-copy Pose A (top y=1.35) raycast dist=${distA.toFixed(4)}m`);
    assert(Math.abs(distA - 3.65) < 0.05, `Expected hit at ~3.65m for top y=1.35, got ${distA}`);

    // Pose B: deform directly on `sharedVerts.tensor` to center y = 2.50 (top y = 2.60) via DiffTape + .bk kernel!
    const tape = bro.tensor.createTape();
    const W = bro.tensor.createTensor(1, 1);
    W.upload(new Float32Array([2.0]));
    const b = bro.tensor.createTensor(1, 1);
    b.upload(new Float32Array([0.50]));
    const xIn = bro.tensor.createTensor(1, 1);
    xIn.upload(new Float32Array([1.0]));
    tape.begin();
    const yPred = tape.linear(W, b, xIn); // 2.0 * 1.0 + 0.50 = 2.50 -> top face at 2.60
    tape.kernel(bkMod, 'write_slab', numVerts, [srcPosT, srcNrmT, yPred, sharedVerts.tensor]);
    sharedVerts.syncToEngine();
    slabNode.setVertexBuffer(sharedVerts.buffer, {
        vertexCount: numVerts,
        boundsMin: [-1.5, 0.0, -1.5],
        boundsMax: [1.5, 4.0, 1.5],
    });

    flush();
    advanceTime(16);
    flush();

    const hitB = scene.raycastBatch(new Float32Array([0, 5, 0]), new Float32Array([0, -1, 0]), 10.0);
    const distB = hitB[0];
    console.log(`Zero-copy Pose B (top y=2.70 via DiffTape) raycast dist=${distB.toFixed(4)}m`);
    assert(Math.abs(distB - 2.30) < 0.05, `Expected hit at ~2.30m for top y=2.70, got ${distB}`);

    // Verify bro.dynamics.applyImpulsesBatch consumes a zero-copy shared buffer written by bro.tensor!
    const world = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
    const bodyId = world.addBox({ position: [0, 2, 0], half: [0.5, 0.5, 0.5], mass: 2.0 });
    const impShared = bro.kernel.createSharedTensor(1, 8);
    assert(impShared.zeroCopy === true, 'Expected zeroCopy=true on impulse shared buffer');
    // 8 floats (32B row): [bodyId, ix, iy, iz, ax, ay, az, mode]
    const impArr = new Float32Array([bodyId, 6.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]);
    impShared.tensor.upload(impArr);
    impShared.syncToEngine();
    const applied = world.applyImpulsesBatch(impShared.buffer, { count: 1 });
    assert(applied === 1, `Expected 1 impulse applied, got ${applied}`);
    const p0 = world.pose(bodyId);
    for (let s = 0; s < 30; s++) world.step(1 / 60);
    const p1 = world.pose(bodyId);
    const dx = p1[0] - p0[0];
    console.log(`Zero-copy tensor->dynamics impulse displacement over 0.5s: dx=${dx.toFixed(3)}m`);
    assert(dx > 1.2 && dx < 1.8, `Expected ~1.5m displacement from +3 m/s impulse, got ${dx}`);

    console.log('PASS: test_zero_copy_shared_tensor_engine');
}
