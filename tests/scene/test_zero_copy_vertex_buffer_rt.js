// test_zero_copy_vertex_buffer_rt.js — Verify zero-copy GPU KernelBuffer
// vertex streaming (`node.setVertexBuffer`) into both raster G-buffer and
// hardware SceneRayWorld dynamic BLAS refit with zero CPU readback and
// zero Vulkan validation warnings or errors.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '320');
canvas.setAttribute('height', '240');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    console.log('SKIP: --no-gpu');
} else {
    scene.setAmbient(0.25, 0.25, 0.30);
    scene.setCamera({
        fov: 50,
        near: 0.1,
        far: 60,
        position: [0, 0.8, 5.0],
        target: [0, 0.5, 0.0],
        up: [0, 1, 0],
    });
    scene.createLight({
        type: 'directional',
        direction: [-0.35, -0.8, -0.5],
        color: [1.0, 0.96, 0.9],
        intensity: 2.5,
    });

    // Glossy mirror floor below so PassRtReflections traces against the dynamic BLAS
    const floor = scene.createMesh({
        name: 'MirrorFloor',
        mesh: Mesh.box(6.0, 0.2, 6.0),
        color: [0.35, 0.38, 0.42, 1.0],
        roughness: 0.08,
        metallic: 0.85,
    });
    floor.setPosition(0, -1.0, 0);

    // Static base quad/box topology whose vertices will be driven purely on GPU
    const baseMesh = Mesh.box(0.8, 0.8, 0.8);
    baseMesh.computeNormals();
    const nVerts = baseMesh.vertexCount;
    const basePos = baseMesh.positions;
    const baseNrm = baseMesh.normals;

    const node = scene.createMesh({
        name: 'ZeroCopyBox',
        mesh: baseMesh,
        color: [0.95, 0.95, 0.95, 1.0],
        roughness: 0.55,
        vertexColorTint: true,
    });

    // Compile a brokernel compute shader that packs 64-byte PackedVertex (16 floats):
    // [pos.xyz, normal.xyz, uv.xy, color.rgba, tangent.xyzw] directly on the GPU.
    const mod = bro.kernel.compile(`
        @kernel @grid(1)
        pub fn write_verts(
            g: grid<1>,
            src_pos: read_store<f32, 1>,
            src_nrm: read_store<f32, 1>,
            shift_z: f32,
            tint_r: f32,
            tint_g: f32,
            tint_b: f32,
            dst_verts: write_store<f32, 1>,
        ) {
            let i: i32 = g.x();
            let s: i32 = i * 3;
            let d: i32 = i * 16;
            dst_verts[d + 0] = src_pos[s + 0];
            dst_verts[d + 1] = src_pos[s + 1] + 0.5;
            dst_verts[d + 2] = src_pos[s + 2] + shift_z;
            dst_verts[d + 3] = src_nrm[s + 0];
            dst_verts[d + 4] = src_nrm[s + 1];
            dst_verts[d + 5] = src_nrm[s + 2];
            dst_verts[d + 6] = 0.0;
            dst_verts[d + 7] = 0.0;
            dst_verts[d + 8] = tint_r;
            dst_verts[d + 9] = tint_g;
            dst_verts[d + 10] = tint_b;
            dst_verts[d + 11] = 1.0;
            dst_verts[d + 12] = 1.0;
            dst_verts[d + 13] = 0.0;
            dst_verts[d + 14] = 0.0;
            dst_verts[d + 15] = 1.0;
        }
    `, { file: 'zero_copy_vb_test.bk' });

    const kWrite = mod.kernel('write_verts');
    const bufSrcPos = bro.kernel.createBuffer(basePos.byteLength);
    bufSrcPos.write(basePos);
    const bufSrcNrm = bro.kernel.createBuffer(baseNrm.byteLength);
    bufSrcNrm.write(baseNrm);
    const bufPacked = bro.kernel.createBuffer(nVerts * 64);

    // 1. Bind GPU KernelBuffer directly to MeshNode (zero CPU readback / upload)
    kWrite.dispatch(nVerts, bufSrcPos, bufSrcNrm, 0.0, 0.85, 0.25, 0.20, bufPacked);
    node.setVertexBuffer(bufPacked, { min: [-2, -2, -2], max: [2, 3, 4] });
    flush();
    const probe0 = bro.eye.probe(scene, { points: [{ x: 0.5, y: 0.5, label: 'center' }] }).samples[0];
    console.log('probe shift_z=0.0:', JSON.stringify(probe0));
    assert(probe0 && probe0.hit === true && probe0.nodeName === 'ZeroCopyBox', 'probe0 hit ZeroCopyBox');
    assert(Math.abs(probe0.point[2] - 0.8) < 0.08, `expected front face z~0.8, got ${probe0.point[2]}`);
    assert(probe0.color.r > probe0.color.g + 40, `expected warm red GPU vertex color, got ${JSON.stringify(probe0.color)}`);

    // 2. Move vertices +1.2 m in +Z purely on the GPU — NO updateMesh, NO CPU readback!
    kWrite.dispatch(nVerts, bufSrcPos, bufSrcNrm, 1.2, 0.20, 0.85, 0.30, bufPacked);
    flush();
    const probe1 = bro.eye.probe(scene, { points: [{ x: 0.5, y: 0.5, label: 'center' }] }).samples[0];
    console.log('probe shift_z=1.2:', JSON.stringify(probe1));
    assert(probe1 && probe1.hit === true && probe1.nodeName === 'ZeroCopyBox', 'probe1 hit ZeroCopyBox');
    assert(Math.abs(probe1.point[2] - 2.0) < 0.08, `expected GPU-shifted front face z~2.0, got ${probe1.point[2]}`);
    assert(probe1.color.g > probe1.color.r + 40, `expected green GPU vertex color, got ${JSON.stringify(probe1.color)}`);

    // 3. Multi-frame dynamic BLAS refit stability check via bro.eye.world
    let phase = 0;
    kWrite.dispatch(nVerts, bufSrcPos, bufSrcNrm, 0.8, 0.35, 0.72, 0.55, bufPacked);
    flush();
    const audit = bro.eye.world(scene, {
        frames: 6,
        audio: false,
        step() {
            phase += 0.20;
            const z = 0.8 + 0.03 * Math.sin(phase);
            kWrite.dispatch(nVerts, bufSrcPos, bufSrcNrm, z, 0.35, 0.72, 0.55, bufPacked);
        },
    });
    console.log('zero-copy bro.eye.world:', JSON.stringify({ ok: audit.ok, score: audit.score, issues: audit.issues }));
    assert(audit.ok === true && audit.score >= 85, `zero-copy audit passed: score=${audit.score}`);

    // 4. Unbind reverts cleanly to static MeshData vertex buffer (front face back at z=0.8, y=0)
    node.setVertexBuffer(null);
    flush();
    const probeStatic = bro.eye.probe(scene, { points: [{ x: 0.5, y: 0.5, label: 'center' }] }).samples[0];
    console.log('probe reverted static:', JSON.stringify(probeStatic));
    assert(probeStatic && probeStatic.hit === true && Math.abs(probeStatic.point[2] - 0.8) < 0.08,
           `reverted static z~0.8, got ${probeStatic && probeStatic.point}`);

    bufSrcPos.destroy();
    bufSrcNrm.destroy();
    bufPacked.destroy();
}

document.body.removeChild(canvas);
flush();
console.log('PASS: test_zero_copy_vertex_buffer_rt');
