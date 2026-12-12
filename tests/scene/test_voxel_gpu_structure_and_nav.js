// End-to-end test for Milestone 2:
//   1. VoxelWorldNode carved room + doorway + GPU-only InstancedMeshNode bridge (`setInstanceRows` + `setInstanceCountBuffer`)
//   2. bro.eye.structure: sees VoxelWorldNode & GPU instances, grounds crate on voxel floor, catches floating crate, passes interiorWalk through carved doorway & across GPU bridge
//   3. bro.ai.game.bakeNavMesh({ fromScene: scene }) + attachAgent({ groundFollow: { mode: 'scene' } }) + navigateTo
//   4. scene.raycastTensor(...) returning (N, 4) FP32 GpuTensor (and accepting GpuTensor origins/dirs + in-place outTensor)

bro.tensor.init();

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '128');
canvas.setAttribute('height', '128');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    function runFrames(n) {
        for (let i = 0; i < n; i++) {
            advanceTime(16);
            flush();
        }
    }

    // 1. Hollow carved VoxelWorldNode room:
    // Center [0, 4, 0], voxelSize 1.0, maxDepth 2 -> 16m cube spanning x:[-8..8], y:[-4..12], z:[-8..8].
    // 4x4x4 cells of 4m each:
    //   iy=0 -> y:[-4..0] (floor top at y = 0.0)
    //   iy=1,2 -> y:[0..8] (room interior height 8m)
    //   iy=3 -> y:[8..12] (ceiling bottom at y = 8.0)
    // Open doorway on +Z wall (iz=3, iy=1, ix=1..2 -> x:[-4..4], y:[0..4], z:[4..8]).
    const vd = bro.voxeldag.createWorld(scene);
    const solidArch = vd.addArchetypeFromBox([0.62, 0.58, 0.54, 1.0], 0);
    const reg = vd.addRegion({
        center: [0, 4, 0],
        right: [1, 0, 0],
        up: [0, 1, 0],
        forward: [0, 0, 1],
        voxelSize: 1.0,
        maxDepth: 2,
        castShadow: false,
    });
    for (let iz = 0; iz < 4; iz++) {
        for (let iy = 0; iy < 4; iy++) {
            for (let ix = 0; ix < 4; ix++) {
                const isShell = ix === 0 || ix === 3 || iy === 0 || iy === 3 || iz === 0 || iz === 3;
                const isDoorway = (iz === 3 && iy === 1 && (ix === 1 || ix === 2));
                if (isShell && !isDoorway) {
                    vd.place(reg, ix, iy, iz, solidArch, 2);
                }
            }
        }
    }

    // 2. GPU-only InstancedMeshNode bridge extending out the +Z doorway:
    // Two 4m x 0.4m x 4m slabs (half-extents [2, 0.2, 2]) placed at z = 6 and z = 10, y = -0.2 (top flush at y = 0.0).
    const bridgeMod = bro.kernel.compile(`
        @kernel @grid(1)
        fn write_bridge(
            rows: write_store<f32>,
            counts: write_store<u32>
        ) {
            let i = grid_x();
            if (i == 0) {
                counts[0] = 2u;
            }
            if (i < 2) {
                let base = i * 16;
                let z = 6.0 + (i as f32) * 4.0;
                rows[base + 0] = 1.0; rows[base + 1] = 0.0; rows[base + 2] = 0.0; rows[base + 3] = 0.0;
                rows[base + 4] = 0.0; rows[base + 5] = 1.0; rows[base + 6] = 0.0; rows[base + 7] = -0.2;
                rows[base + 8] = 0.0; rows[base + 9] = 0.0; rows[base + 10] = 1.0; rows[base + 11] = z;
                rows[base + 12] = 0.8; rows[base + 13] = 0.75; rows[base + 14] = 0.7; rows[base + 15] = 1.0;
            }
        }
    `);
    const rowsBuf = bro.kernel.createBuffer(new Float32Array(2 * 16));
    const countBuf = bro.kernel.createBuffer(new Uint32Array(4));
    bridgeMod.kernel('write_bridge').dispatch(2, rowsBuf, countBuf);

    const bridge = scene.createInstancedMesh({ mesh: Mesh.box(2.0, 0.2, 2.0), color: '#8c96a4' });
    bridge.name = 'GpuBridge';
    bridge.setInstanceRows(rowsBuf, 2);
    bridge.setInstanceCountBuffer(countBuf, 0);
    bridge.setCullBounds([-3, -1, 3], [3, 1, 13]);

    // 3. Grounded crate sitting on the voxel floor inside the room, plus a floating crate mid-air.
    const groundedCrate = scene.createMesh({ mesh: Mesh.box(0.5, 0.5, 0.5), color: '#5fa86c' });
    groundedCrate.name = 'GroundedCrate';
    groundedCrate.position = [-2.5, 0.5, -2.0]; // bottom at y = 0.0 (on voxel floor)

    const floatingCrate = scene.createMesh({ mesh: Mesh.box(0.4, 0.4, 0.4), color: '#d9534f' });
    floatingCrate.name = 'FloatingCrate';
    floatingCrate.position = [2.2, 2.5, -1.5]; // bottom at y = 2.1 (mid-air)

    scene.setCamera({
        fov: 55, near: 0.1, far: 80,
        position: [0, 3, 15],
        target: [0, 1, 0],
        up: [0, 1, 0],
    });
    runFrames(3);

    // 4. bro.eye.structure over VoxelWorldNode + GPU InstancedMeshNode + Meshes
    const stWithFloat = bro.eye.structure(scene, {
        groundY: -10.0,
        interiorWalk: {
            enabled: true,
            agentRadius: 0.35,
            agentHeight: 1.8,
            stepUp: 0.3,
            minHeadroom: 1.9,
            doorways: [
                { name: 'VoxelDoorway', position: [0, 0, 5.5], normal: [0, 0, 1], width: 2.0, height: 2.4, depth: 3.0 },
            ],
            corridors: [
                { name: 'RoomToBridge', start: [0, 0, -2.0], end: [0, 0, 10.0], width: 1.2, height: 2.2 },
            ],
        },
    });
    console.log('eye.structure (with float):', JSON.stringify({
        meshCount: stWithFloat.meshCount,
        instancedMeshCount: stWithFloat.instancedMeshCount,
        floatingCount: stWithFloat.floatingCount,
        doorwaysBlocked: stWithFloat.interiorWalk.doorwaysBlocked,
        corridorsBlocked: stWithFloat.interiorWalk.corridorsBlocked,
        issueNames: stWithFloat.issues.map(i => `${i.kind}:${i.nodeA || ''}`),
    }));
    assert(stWithFloat.instancedMeshCount === 2, `expected 2 GPU bridge instances, got ${stWithFloat.instancedMeshCount}`);
    assert(stWithFloat.meshCount >= 5, `expected >= 5 entries (voxel + 2 bridge + 2 crates), got ${stWithFloat.meshCount}`);
    assert(stWithFloat.floatingCount === 1, `expected exactly 1 floating crate (GroundedCrate rests on voxel floor), got ${stWithFloat.floatingCount}`);
    assert(stWithFloat.issues.some(i => i.kind === 'floating' && String(i.nodeA).includes('FloatingCrate')),
        'FloatingCrate must be flagged as floating');
    assert(!stWithFloat.issues.some(i => i.kind === 'floating' && String(i.nodeA).includes('GroundedCrate')),
        'GroundedCrate must be supported by VoxelWorldNode floor');
    assert(stWithFloat.interiorWalk.doorwaysBlocked === 0, 'carved VoxelWorldNode doorway must be walkable');
    assert(stWithFloat.interiorWalk.corridorsBlocked === 0, 'corridor from voxel room onto GPU bridge must be walkable');

    // Hide FloatingCrate and re-verify clean structural audit
    floatingCrate.visible = false;
    runFrames(1);
    const stClean = bro.eye.structure(scene, { groundY: -10.0 });
    assert(stClean.floatingCount === 0, `expected 0 floating after hiding FloatingCrate, got ${stClean.floatingCount}`);

    // 5. bro.ai.game.bakeNavMesh({ fromScene }) + groundFollow: { mode: 'scene' } + navigateTo
    const navMesh = bro.ai.game.bakeNavMesh({
        fromScene: scene,
        sceneBounds: { minX: -10, minY: -5, minZ: -10, maxX: 10, maxY: 12, maxZ: 14 },
        agentRadius: 0.4,
        agentHeight: 1.8,
        agentMaxClimb: 0.35,
    });
    const path = navMesh.findPath({ x: 0, y: 0.05, z: -2.0 }, { x: 0, y: 0.05, z: 10.0 });
    console.log('navMesh.findPath(room -> GPU bridge):', path ? `len=${path.length / 3} partial=${path.partial}` : 'null');
    assert(path !== null && path.length >= 6, 'expected valid path from voxel room to GPU bridge');
    assert(path.partial === false, 'expected complete (non-partial) path through carved doorway onto GPU bridge');

    // Attach live agent with groundFollow: { mode: 'scene' } and walk from room onto bridge!
    const aiWorld = bro.ai.game.createWorld({ mapWidth: 40, mapHeight: 40 });
    scene.attachAIWorld(aiWorld, { stepHz: 60 });
    const agent = bro.ai.game.createAgent({ x: 0, z: -2.0, moveSpeed: 12.0, radius: 0.35 });
    aiWorld.addAgent(agent);

    const agentNode = scene.createNode({ name: 'WalkerAgent' });
    agentNode.position = [0, 3.0, -2.0]; // starts high; groundFollow 'scene' snaps it onto voxel floor y=0 + yOffset
    agentNode.attachAgent(aiWorld, agent, {
        navMesh,
        yOffset: 0.8,
        groundFollow: { mode: 'scene', rayStart: 6.0, rayLength: 10.0 },
    });
    runFrames(2);
    assert(Math.abs(agentNode.y - 0.8) < 0.25, `expected initial groundFollow 'scene' snap to y ~ 0.8, got y=${agentNode.y}`);
    const navStarted = agentNode.navigateTo({ x: 0, y: 0.05, z: 10.0 });
    assert(navStarted === true, 'agentNode.navigateTo should succeed on fromScene navMesh');

    for (let i = 0; i < 90; i++) {
        advanceTime(25);
        flush();
    }
    console.log('WalkerAgent final pos:', JSON.stringify({
        x: Number(agentNode.x.toFixed(2)),
        y: Number(agentNode.y.toFixed(2)),
        z: Number(agentNode.z.toFixed(2)),
    }));
    assert(agentNode.z > 8.5, `expected agent to walk through voxel doorway onto GPU bridge (z > 8.5), got z=${agentNode.z}`);
    assert(Math.abs(agentNode.y - 0.8) < 0.25, `expected groundFollow 'scene' to keep agent at y ~ 0.8, got y=${agentNode.y}`);
    agentNode.detachAgent();
    runFrames(2);

    // 6. scene.raycastTensor(...) with Float32Array AND GpuTensor inputs + in-place outTensor
    // Ray 0: from room center (0, 2, 0) toward back voxel wall (0, 0, -1) -> hit at dist 4.0 (norm 0.2)
    // Ray 1: from room center (0, 2, 0) straight up (0, 1, 0) -> hit voxel ceiling at dist 6.0 (norm 0.3), normalY ~ -1
    // Ray 2: from above bridge (0, 3, 10) straight down (0, -1, 0) -> hit GPU bridge at dist 3.0 (norm 0.15), normalY ~ +1
    // Ray 3: from outside (0, 3, 10) straight up (0, 1, 0) -> miss [0, 1, 0, 1]
    const rayOrigins = new Float32Array([
        0, 2, 0,
        0, 2, 0,
        0, 3, 10,
        0, 3, 10,
    ]);
    const rayDirs = new Float32Array([
        0, 0, -1,
        0, 1, 0,
        0, -1, 0,
        0, 1, 0,
    ]);
    const obsT = scene.raycastTensor(rayOrigins, rayDirs, 20.0);
    assert(obsT.rows === 4 && obsT.cols === 4, `expected (4, 4) raycastTensor, got (${obsT.rows}, ${obsT.cols})`);
    const obsHost = obsT.download();
    console.log('raycastTensor rows:', JSON.stringify(Array.from(obsHost).map(v => Number(v.toFixed(3)))));
    // Ray 0: hit=1, dist/20 = 4/20 = 0.2
    assert(obsHost[0] === 1.0 && Math.abs(obsHost[1] - 0.2) < 0.03, `ray 0 back wall mismatch: ${obsHost.slice(0, 4)}`);
    // Ray 1: hit=1, dist/20 = 6/20 = 0.3, downward-facing ceiling normal (normalY < -0.5)
    assert(obsHost[4] === 1.0 && Math.abs(obsHost[5] - 0.3) < 0.03 && obsHost[7] < -0.5, `ray 1 ceiling mismatch: ${obsHost.slice(4, 8)}`);
    // Ray 2: hit=1, dist/20 = 3/20 = 0.15, normalY = +1
    assert(obsHost[8] === 1.0 && Math.abs(obsHost[9] - 0.15) < 0.03 && obsHost[11] > 0.8, `ray 2 bridge mismatch: ${obsHost.slice(8, 12)}`);
    // Ray 3: miss [0, 1, 0, 1]
    assert(obsHost[12] === 0.0 && obsHost[13] === 1.0 && obsHost[15] === 1.0, `ray 3 sky miss mismatch: ${obsHost.slice(12, 16)}`);

    // Verify GpuTensor inputs + in-place outTensor + direct bro.tensor.matmul consumption!
    const origGpu = bro.tensor.createTensor(4, 3);
    origGpu.upload(rayOrigins);
    const dirGpu = bro.tensor.createTensor(4, 3);
    dirGpu.upload(rayDirs);
    const reused = scene.raycastTensor(origGpu, dirGpu, 20.0, obsT);
    assert(reused === obsT, 'in-place outTensor should return the same GpuTensor handle');
    const W = bro.tensor.createTensor(4, 2);
    W.upload(new Float32Array([1, 0, 0, 1, 0, 0, 0, 0]));
    const policyOutT = bro.tensor.createTensor(4, 2);
    bro.tensor.matmul(obsT, W, policyOutT);
    const policyOut = policyOutT.download();
    assert(Math.abs(policyOut[0] - 1.0) < 1e-4 && Math.abs(policyOut[6] - 0.0) < 1e-4,
        `policy matmul over raycastTensor failed: ${Array.from(policyOut)}`);

    console.log('PASS: test_voxel_gpu_structure_and_nav');
}
