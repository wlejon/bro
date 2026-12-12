// test_rt_gpu_instances_and_hooks.js — Verify SceneRayWorld integration for:
//   1. Zero-copy GPU InstancedMeshNode (`setInstanceRows` + `setInstanceCountBuffer`)
//      emitting VkAccelerationStructureInstanceKHR + RtGeom directly on the GPU
//      and appearing in hardware PassRtReflections.
//   2. Custom `.bk` vertex-displaced & fragment-colored MeshNode (`createMesh({ module })`)
//      baked on GPU into DynamicBlas + RtTri with its displaced geometry and
//      procedural fragment albedo visible to hardware RT reflections & bro.eye.world.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '400');
canvas.setAttribute('height', '300');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    console.log('SKIP: --no-gpu');
} else {
    scene.setAmbient(0.28, 0.30, 0.34);
    scene.setSSR({ enabled: true, intensity: 1.0 });
    scene.setCamera({
        fov: 50,
        near: 0.1,
        far: 60,
        position: [0.0, 2.2, 6.2],
        target: [0.0, 0.4, 0.0],
        up: [0, 1, 0],
    });
    scene.createLight({
        type: 'directional',
        direction: [-0.35, -0.82, -0.45],
        color: [1.0, 0.96, 0.90],
        intensity: 2.8,
    });

    // Glossy mirror floor at y = 0 so PassRtReflections traces against the TLAS
    const floor = scene.createMesh({
        name: 'MirrorFloor',
        mesh: Mesh.box(8.0, 0.1, 8.0),
        color: [0.85, 0.85, 0.88, 1.0],
        roughness: 0.05,
        metallic: 0.92,
    });
    floor.setPosition(0, -0.1, 0);

    // ------------------------------------------------------------------------
    // 1. Zero-copy GPU InstancedMeshNode (`setInstanceRows` + `setInstanceCountBuffer`)
    // ------------------------------------------------------------------------
    const N_INST = 6;
    const rowsBuf = bro.kernel.createBuffer(N_INST * 64);
    const countBuf = bro.kernel.createBuffer(16);

    const instMod = bro.kernel.compile(`
        @kernel @grid(1)
        pub fn write_inst_rows(
            g: grid<1>,
            live_count: u32,
            tint_r: f32,
            tint_g: f32,
            tint_b: f32,
            rows: write_store<f32, 1>,
            counts: write_store<u32, 1>,
        ) {
            let i: i32 = g.x();
            if (i == 0) {
                counts[0] = live_count;
            }
            let x: f32 = -2.4 + f32(i) * 0.42;
            let y: f32 = 0.85;
            let z: f32 = 0.0;
            let o: i32 = i * 16;
            // 3x4 affine identity + translation (x, y, z)
            rows[o + 0] = 1.0; rows[o + 1] = 0.0; rows[o + 2] = 0.0; rows[o + 3] = x;
            rows[o + 4] = 0.0; rows[o + 5] = 1.0; rows[o + 6] = 0.0; rows[o + 7] = y;
            rows[o + 8] = 0.0; rows[o + 9] = 0.0; rows[o + 10] = 1.0; rows[o + 11] = z;
            // RGBA tint
            rows[o + 12] = tint_r; rows[o + 13] = tint_g; rows[o + 14] = tint_b; rows[o + 15] = 1.0;
        }
    `, { file: 'rt_gpu_inst_test.bk' });
    const kWriteInst = instMod.kernel('write_inst_rows');

    const instMesh = Mesh.box(0.28, 0.75, 0.35);
    instMesh.computeNormals();
    const instNode = scene.createInstancedMesh({
        name: 'GpuPillars',
        mesh: instMesh,
        color: [0.95, 0.95, 0.95, 1.0],
        roughness: 0.45,
    });
    kWriteInst.dispatch(N_INST, N_INST, 0.12, 0.92, 0.25, rowsBuf, countBuf);
    instNode.setInstanceRows(rowsBuf, N_INST);
    instNode.setInstanceCountBuffer(countBuf, 0);
    instNode.setCullBounds([-6, -1, -3], [6, 3, 3]);

    // ------------------------------------------------------------------------
    // 2. Procedural `.bk` vertex-displaced & fragment-colored MeshNode
    // ------------------------------------------------------------------------
    const hookSrc = `
        module hook;
        import mesh;

        pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
            var out = v;
            out.pos = vec3<f32>(v.pos.x, v.pos.y + 1.15, v.pos.z);
            return out;
        }

        pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
            var out = s;
            out.base_color = vec3<f32>(0.10, 0.35, 0.95);
            out.roughness = 0.45;
            return out;
        }
    `;
    const hookMesh = Mesh.box(0.85, 0.55, 0.55);
    hookMesh.computeNormals();
    const hookNode = scene.createMesh({
        name: 'DisplacedHookBlock',
        mesh: hookMesh,
        module: hookSrc,
        color: [0.95, 0.95, 0.95, 1.0],
        roughness: 0.45,
    });
    hookNode.setPosition(1.6, 0.0, 0.0);
    hookNode.cullMargin = 2.0;
    hookNode.hookStill = true;

    // Warm up and probe reflections on the glossy mirror floor below both objects!
    flush();
    flush();

    const pFull = bro.eye.probe(scene, {
        points: [
            { x: 0.34, y: 0.72, label: 'floor_under_gpu_inst' },
            { x: 0.68, y: 0.74, label: 'floor_under_hook' },
            { x: 0.68, y: 0.36, label: 'hook_displaced_body' },
        ],
    });
    console.log('RT probes (GPU inst + hook active):', JSON.stringify(pFull.samples.map((s) => ({
        label: s.label, hit: s.hit, node: s.nodeName, point: s.point.map((v) => Number(v.toFixed(2))), color: s.color,
    }))));

    const sInstFloor = pFull.samples[0];
    const sHookFloor = pFull.samples[1];
    const sHookBody = pFull.samples[2];

    assert(sInstFloor.hit && sInstFloor.nodeName === 'MirrorFloor', 'probed floor under GPU instances');
    assert(sInstFloor.color.g > sInstFloor.color.r + 15,
           `expected emerald GPU-instance RT reflection on floor, got ${JSON.stringify(sInstFloor.color)}`);

    assert(sHookBody.hit && sHookBody.nodeName === 'DisplacedHookBlock', 'probed vertex-displaced hook block');
    assert(sHookBody.point[1] > 0.75, `expected displaced hook y > 0.75, got ${sHookBody.point[1]}`);
    assert(sHookFloor.hit && sHookFloor.nodeName === 'MirrorFloor', 'probed floor under hook block');
    assert(sHookFloor.color.b > sHookFloor.color.r + 15,
           `expected cobalt-blue procedural hook RT reflection on floor, got ${JSON.stringify(sHookFloor.color)}`);

    // Now set GPU countBuffer[0] = 0 purely on GPU (ZERO CPU readback!) and verify reflection clears!
    kWriteInst.dispatch(N_INST, 0, 0.12, 0.92, 0.25, rowsBuf, countBuf);
    for (let i = 0; i < 8; i++) {
        advanceTime(16);
        flush();
    }
    const pZero = bro.eye.probe(scene, {
        points: [{ x: 0.34, y: 0.72, label: 'floor_after_gpu_count_zero' }],
    });
    const sCleared = pZero.samples[0];
    console.log('RT probe after GPU count=0:', JSON.stringify({
        hit: sCleared.hit, node: sCleared.nodeName, color: sCleared.color,
    }));
    const greenBefore = sInstFloor.color.g - sInstFloor.color.r;
    const greenAfter = sCleared.color.g - sCleared.color.r;
    assert(greenBefore > 60 && greenAfter < 20 && greenAfter < greenBefore - 60,
           `expected emerald GPU-instance reflection to vanish when countBuf[0]=0: g-r before=${greenBefore}, after=${greenAfter}`);

    // Re-enable GPU instances and verify multi-frame stability via bro.eye.world
    kWriteInst.dispatch(N_INST, N_INST, 0.12, 0.92, 0.25, rowsBuf, countBuf);
    flush();
    const audit = bro.eye.world(scene, {
        frames: 6,
        audio: false,
        step() {},
    });
    console.log('RT GPU instances + hook bro.eye.world:', JSON.stringify({
        ok: audit.ok, score: audit.score, issues: audit.issues,
    }));
    assert(audit.ok === true && audit.score >= 85, `bro.eye.world passed: score=${audit.score}`);

    instNode.setInstanceCountBuffer(null, 0);
    instNode.setInstanceRows(null, 0);
    rowsBuf.destroy();
    countBuf.destroy();
}

document.body.removeChild(canvas);
flush();
console.log('PASS: test_rt_gpu_instances_and_hooks');
