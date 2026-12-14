// test_gpu_buffer_shadows_and_motion.js — Verify that zero-copy GPU buffers
// (`MeshNode.setVertexBuffer` and single-buffered `InstancedMeshNode.setInstanceRows`)
// cast live moving directional sun shadows (not frozen in cached SceneShadowPages)
// and emit temporal motion snapshots cleanly with 0 Vulkan validation errors.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '400');
canvas.setAttribute('height', '300');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    console.log('SKIP: --no-gpu');
} else {
    scene.setAmbient(0.10, 0.10, 0.12);
    scene.setCamera({
        fov: 48,
        near: 0.1,
        far: 60,
        position: [0.0, 5.5, 6.0],
        target: [0.0, 0.0, 0.0],
        up: [0, 1, 0],
    });
    // Angled overhead sun shining forward (+Z) so shadows project clearly in front of casters on the floor
    scene.createLight({
        type: 'directional',
        direction: [0.0, -0.78, 0.62],
        color: [1.0, 1.0, 1.0],
        intensity: 4.0,
        castShadow: true,
    });

    const floor = scene.createMesh({
        name: 'ShadowFloor',
        mesh: Mesh.box(8.0, 0.1, 8.0),
        color: [0.92, 0.92, 0.92, 1.0],
        roughness: 0.90,
        metallic: 0.0,
        castsShadow: false,
    });
    floor.setPosition(0, -0.1, 0);

    // 1. Single-buffered GPU setVertexBuffer slab hovering at y = 1.6
    const baseMesh = Mesh.box(0.65, 0.20, 0.65);
    baseMesh.computeNormals();
    const nVerts = baseMesh.vertexCount;
    const srcPos = bro.kernel.createBuffer(baseMesh.positions);
    const srcNrm = bro.kernel.createBuffer(baseMesh.normals);
    const dstVb = bro.kernel.createBuffer(nVerts * 64);

    const vbMod = bro.kernel.compile(`
        @kernel @grid(1)
        pub fn move_vb(
            g: grid<1>,
            src_pos: read_store<f32, 1>,
            src_nrm: read_store<f32, 1>,
            shift_x: f32,
            dst_verts: write_store<f32, 1>,
        ) {
            let i: i32 = g.x();
            let s: i32 = i * 3;
            let d: i32 = i * 16;
            dst_verts[d + 0] = src_pos[s + 0] + shift_x;
            dst_verts[d + 1] = src_pos[s + 1] + 1.5;
            dst_verts[d + 2] = src_pos[s + 2] - 1.6;
            dst_verts[d + 3] = src_nrm[s + 0];
            dst_verts[d + 4] = src_nrm[s + 1];
            dst_verts[d + 5] = src_nrm[s + 2];
            dst_verts[d + 6] = 0.0;
            dst_verts[d + 7] = 0.0;
            dst_verts[d + 8] = 0.9;
            dst_verts[d + 9] = 0.25;
            dst_verts[d + 10] = 0.2;
            dst_verts[d + 11] = 1.0;
            dst_verts[d + 12] = 1.0;
            dst_verts[d + 13] = 0.0;
            dst_verts[d + 14] = 0.0;
            dst_verts[d + 15] = 1.0;
        }
    `, { file: 'gpu_vb_shadow_test.bk' });
    const kMoveVb = vbMod.kernel('move_vb');

    const vbNode = scene.createMesh({
        name: 'GpuVbCaster',
        mesh: baseMesh,
        color: [0.9, 0.25, 0.2, 1.0],
        roughness: 0.6,
        castsShadow: true,
    });
    kMoveVb.dispatch(nVerts, srcPos, srcNrm, -2.2, dstVb);
    vbNode.setVertexBuffer(dstVb, { min: [-4, 0, -4], max: [4, 3, 4] });

    // 2. Single-buffered GPU setInstanceRows caster (NO countBuffer!) hovering at y = 1.6, z = +1.0
    const rowsBuf = bro.kernel.createBuffer(1 * 64);
    const instMod = bro.kernel.compile(`
        @kernel @grid(1)
        pub fn move_inst(
            g: grid<1>,
            shift_x: f32,
            rows: write_store<f32, 1>,
        ) {
            let i: i32 = g.x();
            let o: i32 = i * 16;
            rows[o + 0] = 1.0; rows[o + 1] = 0.0; rows[o + 2] = 0.0; rows[o + 3] = shift_x;
            rows[o + 4] = 0.0; rows[o + 5] = 1.0; rows[o + 6] = 0.0; rows[o + 7] = 1.5;
            rows[o + 8] = 0.0; rows[o + 9] = 0.0; rows[o + 10] = 1.0; rows[o + 11] = -1.6;
            rows[o + 12] = 0.2; rows[o + 13] = 0.6; rows[o + 14] = 0.95; rows[o + 15] = 1.0;
        }
    `, { file: 'gpu_inst_shadow_test.bk' });
    const kMoveInst = instMod.kernel('move_inst');

    const instMesh = Mesh.box(0.65, 0.20, 0.65);
    instMesh.computeNormals();
    const instNode = scene.createInstancedMesh({
        name: 'GpuInstCaster',
        mesh: instMesh,
        color: [0.2, 0.6, 0.95, 1.0],
        roughness: 0.6,
        castsShadow: true,
    });
    kMoveInst.dispatch(1, 0.7, rowsBuf);
    instNode.setInstanceRows(rowsBuf, 1);
    instNode.setCullBounds([-4, 0, -4], [4, 3, 4]);

    // Settle initial frames at x = -1.6 (left side shadowed, right side sunlit)
    let s = perf.settle();
    assert(s.settled, 'pose A settles: ' + JSON.stringify(s.pending));

    // Project world-space shadow landing centers (caster at z=-2.6 -> shadow at z=-1.4; caster at z=0.2 -> shadow at z=1.4)
    const projPoint = (wx, wy, wz) => {
        // Probe directly along world coordinates via bro.eye.probe using screen-projected NDC
        // Camera at (0, 5.5, 6.0) looking at (0, 0, 0), fov=48, aspect=4/3
        const eye = [0, 5.5, 6.0];
        const fwdLen = Math.hypot(0, -5.5, -6.0);
        const fwd = [0, -5.5 / fwdLen, -6.0 / fwdLen];
        const right = [1, 0, 0];
        const up = [0, -fwd[2], fwd[1]];
        const dx = wx - eye[0], dy = wy - eye[1], dz = wz - eye[2];
        const cz = dx * fwd[0] + dy * fwd[1] + dz * fwd[2];
        const cx = dx * right[0] + dy * right[1] + dz * right[2];
        const cy = dx * up[0] + dy * up[1] + dz * up[2];
        const f = 1.0 / Math.tan((48 * Math.PI) / 360);
        const aspect = 400 / 300;
        return { x: 0.5 + 0.5 * (cx * f / aspect) / cz, y: 0.5 - 0.5 * (cy * f) / cz };
    };
    const probeFloor = () => bro.eye.probe(scene, {
        points: [
            { ...projPoint(-2.2, 0.0, -0.4), label: 'vb_a' },
            { ...projPoint(-0.7, 0.0, -0.4), label: 'vb_b' },
            { ...projPoint(0.7, 0.0, -0.4), label: 'inst_a' },
            { ...projPoint(2.2, 0.0, -0.4), label: 'inst_b' },
        ],
    }).samples;

    const s0 = probeFloor();
    console.log('Shadows pose A:', JSON.stringify(s0.map((p) => ({ l: p.label, n: p.nodeName, L: Number(p.color.L.toFixed(3)) }))));

    // Now move BOTH casters purely on the GPU (+1.5 m in +X, in-place same buffers, NO CPU change!)
    kMoveVb.dispatch(nVerts, srcPos, srcNrm, -0.7, dstVb);
    kMoveInst.dispatch(1, 2.2, rowsBuf);
    s = perf.settle();
    assert(s.settled, 'pose B settles: ' + JSON.stringify(s.pending));

    const s1 = probeFloor();
    console.log('Shadows pose B:', JSON.stringify(s1.map((p) => ({ l: p.label, n: p.nodeName, L: Number(p.color.L.toFixed(3)) }))));

    assert(s0[0].nodeName === 'ShadowFloor' && s0[1].nodeName === 'ShadowFloor', 'probed floor under VB caster');
    assert(s0[2].nodeName === 'ShadowFloor' && s0[3].nodeName === 'ShadowFloor', 'probed floor under Inst caster');

    // Pose A: vb_a & inst_a are shadowed, vb_b & inst_b are sunlit
    assert(s0[1].color.L > s0[0].color.L + 0.15,
           `expected VB sun shadow at pose A: a=${s0[0].color.L}, b=${s0[1].color.L}`);
    assert(s0[3].color.L > s0[2].color.L + 0.15,
           `expected Inst sun shadow at pose A: a=${s0[2].color.L}, b=${s0[3].color.L}`);

    // Pose B: shadows moved +1.5m to vb_b & inst_b (not frozen in cached pages!)
    assert(s1[0].color.L > s1[1].color.L + 0.15,
           `expected VB sun shadow to move to pose B: a=${s1[0].color.L}, b=${s1[1].color.L}`);
    assert(s1[2].color.L > s1[3].color.L + 0.15,
           `expected Inst sun shadow to move to pose B: a=${s1[2].color.L}, b=${s1[3].color.L}`);

    // Smooth GPU-driven motion audit with temporal motion vectors active
    let t = 0;
    const audit = bro.eye.world(scene, {
        frames: 8,
        audio: false,
        step() {
            t += 0.15;
            kMoveVb.dispatch(nVerts, srcPos, srcNrm, -0.7 + 0.08 * Math.sin(t), dstVb);
            kMoveInst.dispatch(1, 2.2 + 0.08 * Math.sin(t), rowsBuf);
        },
    });
    console.log('GPU shadow+motion bro.eye.world:', JSON.stringify({ ok: audit.ok, score: audit.score, issues: audit.issues }));
    assert(audit.ok === true && audit.score >= 85, `bro.eye.world passed: score=${audit.score}`);

    vbNode.setVertexBuffer(null);
    instNode.setInstanceRows(null, 0);
    srcPos.destroy();
    srcNrm.destroy();
    dstVb.destroy();
    rowsBuf.destroy();
    console.log('PASS: test_gpu_buffer_shadows_and_motion');
}

document.body.removeChild(canvas);
flush();
