// test_rt_world_queries_and_acoustics.js — Verify unified hardware SceneRayWorld
// ray-query service (`scene.raycastBatch` + async ring-buffered `WorldAcoustics`)
// AND exact CPU `VoxelWorldNode::raycast` across:
//   1. Zero-copy GPU InstancedMeshNode (`setInstanceRows` + `setInstanceCountBuffer`)
//      wall blocking & unblocking rays and acoustic occlusion purely on GPU.
//   2. `.bk` vertex-displaced MeshNode hit at its displaced position (not rest pose).
//   3. Carved hollow VoxelWorldNode room: clear line-of-sight inside the room +
//      Interior acoustics, blocked when emitter moves outside the voxel wall.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '320');
canvas.setAttribute('height', '240');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    const ctx = new AudioContext();
    scene.setAmbient(0.25, 0.25, 0.30);
    scene.setCamera({
        fov: 55, near: 0.1, far: 80,
        position: [0, 2.0, 5.0],
        target: [0, 2.0, -5.0],
        up: [0, 1, 0],
    });
    scene.createLight({ type: 'directional', direction: [-0.3, -0.8, -0.4], color: [1, 1, 1], intensity: 2.5 });
    bro.audio.bindScene(scene);
    bro.audio.setAcoustics({ enabled: true, rayBudget: 160, reverbGain: 1.0, reflectionGain: 1.0 });

    const runFrames = (n) => {
        for (let i = 0; i < n; i++) {
            advanceTime(16);
            flush();
        }
    };

    // ------------------------------------------------------------------------
    // 1. Zero-copy GPU InstancedMeshNode wall (`setInstanceRows` + `setInstanceCountBuffer`)
    // ------------------------------------------------------------------------
    const rowsBuf = bro.kernel.createBuffer(64);
    const countBuf = bro.kernel.createBuffer(16);
    const wallMod = bro.kernel.compile(`
        @kernel @grid(1)
        pub fn write_wall(g: grid<1>, live: u32, rows: write_store<f32, 1>, counts: write_store<u32, 1>) {
            let i: i32 = g.x();
            if (i == 0) { counts[0] = live; }
            let o: i32 = i * 16;
            rows[o + 0] = 1.0; rows[o + 1] = 0.0; rows[o + 2] = 0.0; rows[o + 3] = 0.0;
            rows[o + 4] = 0.0; rows[o + 5] = 1.0; rows[o + 6] = 0.0; rows[o + 7] = 2.0;
            rows[o + 8] = 0.0; rows[o + 9] = 0.0; rows[o + 10] = 1.0; rows[o + 11] = -3.0;
            rows[o + 12] = 0.8; rows[o + 13] = 0.4; rows[o + 14] = 0.2; rows[o + 15] = 1.0;
        }
    `, { file: 'rt_acoustics_wall.bk' });
    const kWall = wallMod.kernel('write_wall');

    const wallMesh = Mesh.box(4.5, 4.0, 0.35);
    wallMesh.computeNormals();
    const gpuWall = scene.createInstancedMesh({
        name: 'GpuInstWall',
        mesh: wallMesh,
        color: [0.8, 0.4, 0.2, 1.0],
        roughness: 0.7,
    });
    kWall.dispatch(1, 1, rowsBuf, countBuf);
    gpuWall.setInstanceRows(rowsBuf, 1);
    gpuWall.setInstanceCountBuffer(countBuf, 0);
    gpuWall.setCullBounds([-6, -3, -5], [6, 7, -1]);

    // ------------------------------------------------------------------------
    // 2. `.bk` vertex-displaced MeshNode (box at y=0, displaced +3.0 m in +Y!)
    // ------------------------------------------------------------------------
    const hookSrc = `
        module hook;
        import mesh;
        pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
            var out = v;
            out.pos = vec3<f32>(v.pos.x, v.pos.y + 3.0, v.pos.z);
            return out;
        }
    `;
    const hookMesh = Mesh.box(0.8, 0.8, 0.4);
    hookMesh.computeNormals();
    const hookNode = scene.createMesh({
        name: 'DisplacedBlocker',
        mesh: hookMesh,
        module: hookSrc,
        color: [0.2, 0.6, 0.9, 1.0],
    });
    hookNode.setPosition(8.0, 0.0, -3.0);
    hookNode.cullMargin = 4.0;
    hookNode.hookStill = true;

    runFrames(4);

    // Batch GPU raycast:
    //   Ray 0: straight at GPU-instanced wall (z=-3, x=0, y=2) -> HIT at dist ~ 2.65
    //   Ray 1: at DisplacedBlocker rest pose (x=8, y=0) -> MISS (moved +3m up!)
    //   Ray 2: at DisplacedBlocker displaced pose (x=8, y=3) -> HIT at dist ~ 2.6
    const origins = new Float32Array([
        0, 2, 0,
        8, 0, 0,
        8, 3, 0,
    ]);
    const dirs = new Float32Array([
        0, 0, -1,
        0, 0, -1,
        0, 0, -1,
    ]);
    // (The hook's pose is traced once its kernel is compiled, some frames on when nothing is cached.)
    if (scene.rayQuery) waitUntil(() => scene.raycastBatch(origins, dirs, 20.0)[18] > 0);
    const hitsOn = scene.raycastBatch(origins, dirs, 20.0);
    console.log('raycastBatch (wall live=1):', JSON.stringify({
        r0Dist: Number(hitsOn[0].toFixed(2)),
        r1Dist: Number(hitsOn[9].toFixed(2)),
        r2Dist: Number(hitsOn[18].toFixed(2)),
    }));
    assert(hitsOn[0] > 2.2 && hitsOn[0] < 3.0, `expected GPU inst wall hit at ~2.65m, got ${hitsOn[0]}`);
    // A hook's displacement, and acoustics through GPU-only instance rows, are
    // traced by hardware ray queries only (none on MoltenVK).
    const hw = scene.rayQuery;
    if (hw) {
        assert(hitsOn[9] < 0, `expected miss at un-displaced hook rest pose, got ${hitsOn[9]}`);
        assert(hitsOn[18] > 2.2 && hitsOn[18] < 3.0, `expected hit at displaced hook pose y=3, got ${hitsOn[18]}`);
    }

    // Acoustic occlusion through the GPU-only `setInstanceRows` wall!
    bro.audio.setListener([0, 2, 0], [0, 0, -1], [0, 1, 0]);
    const em = bro.audio.createEmitter({ position: [0, 2, -6], material: 'steel', size: 0.5 });
    // Frames, each exciting the emitter so it stays voiced, until `read()`
    // holds steady (four frames within 0.002) with a voice playing, and at
    // least `minFrames` have run: the rays' results come from the GPU, later
    // on a loaded machine than a fast one.
    const steady = (read, what, minFrames) => {
        let frames = 0, still = 0, prev = NaN;
        const ok = waitUntil(() => {
            const v = read();
            still = Math.abs(v - prev) < 0.002 ? still + 1 : 0;
            prev = v;
            return frames >= minFrames && still >= 4 && bro.audio.stats().activeVoices > 0;
        }, { step: () => { em.excite('impact', 0.5); runFrames(1); frames++; } });
        assert(ok, `${what} settles (${frames} frames, at ${prev})`);
        return read();
    };
    const occlusion = () => em.occlusion();
    const occBlocked = steady(occlusion, 'the GPU-instanced wall\'s occlusion', 20);
    console.log('GPU inst wall occlusion (live=1):', occBlocked.toFixed(3));
    if (hw) assert(occBlocked > 0.45, `expected GPU inst wall to occlude emitter, got ${occBlocked}`);

    // Now set countBuf[0] = 0 purely on GPU (ZERO CPU readback!) -> wall vanishes from BOTH raycastBatch & acoustics!
    kWall.dispatch(1, 0, rowsBuf, countBuf);
    runFrames(2);
    const hitsOff = scene.raycastBatch(origins, dirs, 20.0);
    assert(hitsOff[0] < 0, `expected GPU inst wall miss when countBuf[0]=0, got ${hitsOff[0]}`);

    const occCleared = steady(occlusion, 'the cleared occlusion', 20);
    console.log('GPU inst wall occlusion (live=0):', occCleared.toFixed(3));
    assert(occCleared < 0.15, `expected occlusion to clear when GPU countBuf[0]=0, got ${occCleared}`);

    // ------------------------------------------------------------------------
    // 3. Carved hollow VoxelWorldNode room: clear inside, blocked outside!
    // ------------------------------------------------------------------------
    gpuWall.visible = false;
    hookNode.visible = false;
    const vd = bro.voxeldag.createWorld(scene);
    const solidArch = vd.addArchetypeFromBox([0.6, 0.55, 0.5, 1.0], 0);
    // 16m cube centered at [0, 4, -20] -> spans x:[-8..8], y:[-4..12], z:[-28..-12]
    // Depth 2 = 4x4x4 cells of 4m each: outer shell solid, interior 2x2x2 cells empty (8m x 8m x 8m room!)
    const reg = vd.addRegion({
        center: [0, 4, -20],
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
                if (isShell) vd.place(reg, ix, iy, iz, solidArch, 2);
            }
        }
    }
    scene.setCamera({
        fov: 55, near: 0.1, far: 80,
        position: [0, 4, -18],
        target: [0, 4, -22],
        up: [0, 1, 0],
    });
    runFrames(4);

    // Ray from inside room (0,4,-18) toward (0,4,-22): inner wall is at z = -24 (6m away, NOT immediate outer AABB!)
    const roomOrig = new Float32Array([0, 4, -18, 0, 4, -18]);
    const roomDir = new Float32Array([0, 0, -1, 0, 1, 0]);
    const gpuRoomHits = scene.raycastBatch(roomOrig, roomDir, 20.0);
    const cpuRoomHits = scene.raycastBatch(roomOrig, roomDir, 20.0, null, { cpu: true });
    console.log('Hollow VoxelRoom raycastBatch:', JSON.stringify({
        gpuFwd: Number(gpuRoomHits[0].toFixed(2)),
        cpuFwd: Number(cpuRoomHits[0].toFixed(2)),
        gpuUp: Number(gpuRoomHits[9].toFixed(2)),
        cpuUp: Number(cpuRoomHits[9].toFixed(2)),
    }));
    // Back wall is 6m away (z=-24), ceiling is 4m above (y=8)!
    assert(gpuRoomHits[0] > 5.0 && gpuRoomHits[0] < 7.0, `GPU room back wall expected ~6m, got ${gpuRoomHits[0]}`);
    assert(cpuRoomHits[0] > 5.0 && cpuRoomHits[0] < 7.0, `CPU room back wall expected ~6m, got ${cpuRoomHits[0]}`);
    assert(gpuRoomHits[9] > 3.0 && gpuRoomHits[9] < 5.0, `GPU room ceiling expected ~4m, got ${gpuRoomHits[9]}`);
    assert(cpuRoomHits[9] > 3.0 && cpuRoomHits[9] < 5.0, `CPU room ceiling expected ~4m, got ${cpuRoomHits[9]}`);

    // Acoustics INSIDE hollow VoxelDAG room: listener at (0,4,-18), emitter at (0,4,-22) -> UNOCCLUDED + INTERIOR reverb!
    bro.audio.setListener([0, 4, -18], [0, 0, -1], [0, 1, 0]);
    em.setPose([0, 4, -22]);
    steady(() => bro.audio.acousticsStats().reverbSend, 'the room\'s reverb send', 24);
    const occInside = steady(occlusion, 'the occlusion inside the room', 4);
    const stInside = bro.audio.acousticsStats();
    console.log('Inside hollow VoxelDAG room:', JSON.stringify({
        occInside: Number(occInside.toFixed(3)),
        env: stInside.environment,
        reverbSend: Number(stInside.reverbSend.toFixed(3)),
    }));
    assert(occInside < 0.15, `emitter inside hollow VoxelDAG room should be unoccluded, got ${occInside}`);
    assert(stInside.environment === 'interior' && stInside.reverbSend > 0.30,
           `expected interior reverb inside hollow VoxelDAG room, got ${JSON.stringify(stInside)}`);

    // Move emitter OUTSIDE the solid voxel back wall (z = -31) -> OCCLUDED!
    em.setPose([0, 4, -31]);
    const occOutside = steady(occlusion, 'the occlusion outside the room', 24);
    console.log('Outside hollow VoxelDAG room:', occOutside.toFixed(3));
    assert(occOutside > 0.55, `emitter outside VoxelDAG room wall should be occluded, got ${occOutside}`);

    em.destroy();
    bro.audio.unbindScene();
    ctx.close();
    gpuWall.setInstanceCountBuffer(null, 0);
    gpuWall.setInstanceRows(null, 0);
    rowsBuf.destroy();
    countBuf.destroy();
    console.log('PASS: test_rt_world_queries_and_acoustics');
}

document.body.removeChild(canvas);
flush();
