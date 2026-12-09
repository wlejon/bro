// Tests bro.dynamics <-> bro.kernel <-> bro.scene bridges:
//   1. addKernelField ('plane' + dynamic crater update, and 600 km 'sphere' double precision)
//   2. addInstanceTable (40,000 yawBox OBBs + capsule/sphere + setInstanceActive + moveCapsule + raycast)
//   3. syncInstances (Float32Array, KernelBuffer, and bro.scene InstancedMesh with planetary origin offset)

const assert = (cond, msg) => { if (!cond) throw new Error('FAIL: ' + msg); };
const near = (a, b, eps, msg) => {
    if (!Number.isFinite(a) || Math.abs(a - b) > eps) {
        throw new Error(`FAIL ${msg}: got ${a}, expected ${b} (±${eps})`);
    }
};

// --- 1. Planar .bk kernel field with dynamic crater update ---
{
    const mod = bro.kernel.compile(`
        @kernel @cpu fn k_ground(x: f32, z: f32, crater: read_store<f32, 1>) -> f32 {
            var h = 2.0 * sin(x * 0.1) + 1.5 * cos(z * 0.1);
            let cx = crater[0];
            let cz = crater[1];
            let r = crater[2];
            let d = crater[3];
            if (r > 0.0) {
                let s = length(vec2<f32>(x - cx, z - cz)) / r;
                if (s < 1.0) { h = h - d * (1.0 - s * s); }
            }
            return h;
        }
    `);
    const kGround = mod.kernel('k_ground');
    const crater = new Float32Array([0, 0, 0, 0]);
    const w = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    const fb = w.addKernelField({
        kernel: kGround.bind(undefined, undefined, crater),
        domain: 'plane',
        cell: 1.0,
        patchCells: 16,
        minHeight: -50,
        maxHeight: 50,
        layers: 1,
    });
    assert(fb >= 0, 'planar field body id >= 0');

    const h0 = w.sampleField(fb, 10, 5);
    near(h0, 2.0 * Math.sin(1.0) + 1.5 * Math.cos(0.5), 1e-4, 'sampleField plane');

    const n0 = w.sampleFieldNormal(fb, [10, 5], 0.25);
    near(Math.hypot(n0[0], n0[1], n0[2]), 1.0, 1e-4, 'plane normal unit');
    assert(n0[1] > 0.9, 'plane normal points up');

    // Batch sampling
    const coords = new Float64Array([0, 0, 10, 5, -5, 12]);
    const out = new Float64Array(3);
    w.sampleFieldBatch(fb, coords, out);
    near(out[0], 1.5, 1e-4, 'batch[0]');
    near(out[1], h0, 1e-4, 'batch[1]');

    // The same field over a grid made natively (coords null): the points as the loop would make them.
    {
        const nx = 7, nz = 5, cell = 3.5, x0 = -11, z0 = 4;
        const xz = new Float64Array(2 * nx * nz);
        for (let j = 0, o = 0; j < nz; j++) for (let i = 0; i < nx; i++, o += 2) { xz[o] = x0 + i * cell; xz[o + 1] = z0 + j * cell; }
        const byLoop = w.sampleFieldBatch(fb, xz, new Float32Array(nx * nz));
        const byGrid = w.sampleFieldBatch(fb, null, new Float32Array(nx * nz), { grid: { origin: [x0, z0], cell, nx } });
        let worst = 0;
        for (let k = 0; k < nx * nz; k++) worst = Math.max(worst, Math.abs(byLoop[k] - byGrid[k]));
        assert(worst < 1e-5, `grid sampling matches the coords it stands for (off by ${worst})`);
    }

    // Raycast from 30 m above straight down onto (10, h0, 5)
    const hit = w.raycast([10, 30, 5], [0, -1, 0], 100, 1);
    assert(hit && hit.body === fb && hit.instance === -1, 'plane raycast hit field');
    near(hit.point[1], h0, 0.02, 'plane raycast hit height');

    // Dynamic sphere dropped onto .bk terrain rests on surface
    const ball = w.addSphere({ position: [10, h0 + 5.0, 5], radius: 0.5, mass: 2.0, friction: 0.8 });
    for (let i = 0; i < 180; i++) w.step(1 / 60, 4);
    const p1 = w.pose(ball);
    const groundAtBall = w.sampleField(fb, p1[0], p1[2]);
    assert(p1[1] >= groundAtBall + 0.35 && p1[1] <= groundAtBall + 1.2,
        `ball resting on .bk terrain (y=${p1[1].toFixed(3)}, g=${groundAtBall.toFixed(3)})`);

    // Dig a 6 m deep crater under the ball, updateKernelField, and verify ball falls into crater!
    crater.set([p1[0], p1[2], 8.0, 6.0]);
    w.updateKernelField(fb, { kernel: kGround.bind(undefined, undefined, crater), center: [p1[0], 0, p1[2]], radius: 12.0 });
    const hCrater = w.sampleField(fb, p1[0], p1[2]);
    near(hCrater, groundAtBall - 6.0, 0.05, 'crater lowered sampleField');
    for (let i = 0; i < 180; i++) w.step(1 / 60, 4);
    const p2 = w.pose(ball);
    assert(p2[1] < p1[1] - 4.0, `ball fell into dynamic crater (before=${p1[1].toFixed(2)}, after=${p2[1].toFixed(2)})`);

    // Capsule mover slides over planar field (outside crater and inside crater) without penetrating
    const h25 = w.sampleField(fb, 25, 25);
    const mv = w.moveCapsule([25, h25 + 2.0, 25], { a: [0, -0.3, 0], b: [0, 0.3, 0], radius: 0.5 }, [0, -4.0, 0], [0, -4.0, 0], 1);
    assert(mv.position[1] >= h25 + 0.7, `moveCapsule stopped by planar field (y=${mv.position[1].toFixed(3)}, h25=${h25.toFixed(3)})`);
    const mvCrater = w.moveCapsule([p1[0], hCrater + 2.0, p1[2]], { a: [0, -0.3, 0], b: [0, 0.3, 0], radius: 0.5 }, [0, -4.0, 0], [0, -4.0, 0], 1);
    assert(mvCrater.position[1] >= hCrater + 0.7 && mvCrater.position[1] < h0,
        `moveCapsule stopped on crater floor (y=${mvCrater.position[1].toFixed(3)}, hCrater=${hCrater.toFixed(3)})`);
    w.destroy();
    console.log('PASS planar kernel field + crater invalidation + raycast + dynamic ball + moveCapsule');
}

// --- 2. Spherical 600,000 m .bk planet field (double-precision planetary coordinates) ---
{
    const R = 600000.0;
    const mod = bro.kernel.compile(`
        @kernel @cpu fn k_planet(dx: f64, dy: f64, dz: f64, radius: f64) -> f64 {
            return 25.0 * sin(dx * 500.0) + 15.0 * cos(dz * 500.0) + radius * 0.0;
        }
    `);
    const kPlanet = mod.kernel('k_planet').bind(undefined, undefined, undefined, R);
    const w = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
    const fb = w.addKernelField({
        kernel: kPlanet,
        domain: 'sphere',
        radius: R,
        cell: 1.5,
        patchCells: 16,
        minHeight: -500,
        maxHeight: 500,
        layers: 1,
    });
    const dir = [0.0, 0.0, 1.0];
    const elev = w.sampleField(fb, dir);
    near(elev, 15.0 * Math.cos(500.0), 1e-4, 'sphere sampleField at +Z');

    // Raycast from 80 m above +Z pole straight toward planet center
    const origin = [0.0, 0.0, R + elev + 80.0];
    const hit = w.raycast(origin, [0, 0, -1], 200.0, 1);
    assert(hit && hit.body === fb, 'sphere raycast hit');
    near(hit.distance, 80.0, 0.02, 'sphere raycast distance at R=600km');
    near(hit.point[2], R + elev, 0.02, 'sphere raycast double-precision point');

    // Dynamic body falling radially onto R=600km sphere
    const ball = w.addSphere({ position: [0.0, 0.0, R + elev + 4.0], radius: 0.5, mass: 1.0 });
    for (let i = 0; i < 120; i++) {
        w.applyForce(ball, [0, 0, -9.81], [0, 0, R + elev]);
        w.step(1 / 60, 4);
    }
    const out7 = new Float32Array(7);
    const written = w.syncInstances([ball], out7, { format: 'pose7', origin: [0.0, 0.0, R] });
    assert(written === 1, 'syncInstances pose7 wrote 1');
    assert(out7[2] >= elev + 0.35 && out7[2] <= elev + 1.2,
        `planetary ball rested on sphere surface (relZ=${out7[2].toFixed(3)}, elev=${elev.toFixed(3)})`);

    // Move radial capsule toward planet surface at R=600km
    const mv = w.moveCapsule([0.0, 0.0, R + elev + 2.0], { a: [0, 0, -0.3], b: [0, 0, 0.3], radius: 0.5 }, [0, 0, -5.0], [0, 0, -5.0], 1);
    assert(mv.position[2] >= R + elev + 0.7, `moveCapsule stopped on 600km sphere (z=${mv.position[2].toFixed(3)}, surf=${(R + elev).toFixed(3)})`);
    w.destroy();
    console.log('PASS 600 km spherical kernel field + double-precision raycast/moveCapsule/dynamic ball');
}

// --- 3. InstanceTable (40,000 yawBox OBBs + capsule + sphere + setInstanceActive) ---
{
    const w = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    const N = 40000;
    const rows = new Float32Array(N * 7);
    for (let i = 0; i < N; i++) {
        const gx = (i % 200) - 100;
        const gz = ((i / 200) | 0) - 100;
        const o = i * 7;
        rows[o] = gx * 20.0;
        rows[o + 1] = 15.0;
        rows[o + 2] = gz * 20.0;
        rows[o + 3] = 0.0;
        rows[o + 4] = 4.0;
        rows[o + 5] = 15.0;
        rows[o + 6] = 4.0;
    }
    const t0 = performance.now();
    const tbl = w.addInstanceTable({ shape: 'yawBox', data: rows, count: N, layers: 2 });
    const buildMs = performance.now() - t0;
    assert(tbl >= 0, 'instanceTable created');

    // Target box at gx=0, gz=0 => index = 100 * 200 + 100 = 20100, center=(0,15,0), half=(4,15,4)
    const targetIdx = 100 * 200 + 100;
    const hit = w.raycast([-10, 10, 0], [1, 0, 0], 50, 2);
    assert(hit && hit.body === tbl && hit.instance === targetIdx,
        `raycast hit instance ${targetIdx}, got ${JSON.stringify(hit)}`);
    near(hit.distance, 6.0, 1e-3, 'yawBox raycast distance');

    // Capsule mover blocked by target building wall at x = -4
    const mv = w.moveCapsule([-6.0, 10.0, 0.0], { a: [0, -0.5, 0], b: [0, 0.5, 0], radius: 0.5 }, [5.0, 0, 0], [5.0, 0, 0], 2);
    assert(mv.position[0] <= -4.4, `moveCapsule blocked by building wall (x=${mv.position[0].toFixed(3)})`);

    // Disable that instance in O(1); ray and capsule pass straight through!
    w.setInstanceActive(tbl, targetIdx, false);
    const hit2 = w.raycast([-10, 10, 0], [1, 0, 0], 15, 2);
    assert(hit2 === null, 'ray passes through deactivated instance');
    const mv2 = w.moveCapsule([-6.0, 10.0, 0.0], { a: [0, -0.5, 0], b: [0, 0.5, 0], radius: 0.5 }, [5.0, 0, 0], [5.0, 0, 0], 2);
    near(mv2.position[0], -1.0, 0.05, 'moveCapsule passes through deactivated instance');

    // Capsule table (radial tree trunks at 600 km!)
    const R = 600000.0;
    const capRows = new Float64Array([0, 0, R, 0, 0, R + 8.0, 0.6]);
    const capTbl = w.addInstanceTable({ shape: 'capsule', data: capRows, count: 1, layers: 4 });
    const cHit = w.raycast([-10.0, 0.0, R + 3.0], [1, 0, 0], 30.0, 4);
    assert(cHit && cHit.body === capTbl && cHit.instance === 0, 'capsule table raycast hit');
    near(cHit.distance, 9.4, 0.02, 'capsule table hit distance');
    w.destroy();
    console.log(`PASS InstanceTable (40k BVH built in ${buildMs.toFixed(1)} ms, raycast, moveCapsule, setInstanceActive, 600km capsule)`);
}

// --- 4. syncInstances -> Float32Array, KernelBuffer, and bro.scene InstancedMesh ---
{
    const w = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
    const b0 = w.addBox({ position: [100.0, 200.0, 300.0], half: [1, 1, 1], mass: 1 });
    const b1 = w.addBox({ position: [105.0, 202.0, 300.0], half: [1, 1, 1], mass: 1 });

    // Float32Array (instance16 with origin subtraction + scale + color)
    const f32 = new Float32Array(32);
    const n1 = w.syncInstances([b0, b1], f32, {
        origin: [100.0, 200.0, 300.0],
        scale: [2, 3, 4],
        colors: new Float32Array([1, 0, 0, 1, 0, 1, 0, 1]),
    });
    assert(n1 === 2, 'syncInstances f32 count');
    near(f32[0], 2.0, 1e-5, 'b0 sx');
    near(f32[5], 3.0, 1e-5, 'b0 sy');
    near(f32[10], 4.0, 1e-5, 'b0 sz');
    near(f32[3], 0.0, 1e-5, 'b0 relX');
    near(f32[12], 1.0, 1e-5, 'b0 color R');
    near(f32[16 + 3], 5.0, 1e-5, 'b1 relX');
    near(f32[16 + 7], 2.0, 1e-5, 'b1 relY');
    near(f32[16 + 13], 1.0, 1e-5, 'b1 color G');

    // KernelBuffer (host residency works both GPU and --no-gpu)
    const kbuf = bro.kernel.createBuffer(2 * 8 * 4, { residency: 'host' });
    const n2 = w.syncInstances([b0, b1], kbuf, { format: 'pose8', origin: [100, 200, 300] });
    assert(n2 === 2, 'syncInstances KernelBuffer count');
    const readback = new Float32Array(16);
    kbuf.read(readback);
    near(readback[8], 5.0, 1e-5, 'kbuf b1 relX');
    near(readback[9], 2.0, 1e-5, 'kbuf b1 relY');
    near(readback[15], 1.0, 1e-5, 'kbuf b1 qw');

    // bro.scene InstancedMesh direct C++ sync
    const canvas = document.createElement('canvas');
    canvas.width = 64; canvas.height = 64;
    document.body.appendChild(canvas);
    const scene = canvas.getContext('scene');
    const im = scene.createInstancedMesh({
        mesh: bro.mesh.Mesh.box(1, 1, 1),
        capacity: 8,
        instances: new Float32Array(0),
    });
    const n3 = w.syncInstances([b0, b1], im, { origin: [100, 200, 300], scale: 1.5 });
    assert(n3 === 2 && im.instanceCount === 2, `InstancedMesh synced count=${im.instanceCount}`);
    im.destroy();
    canvas.remove();
    kbuf.destroy();
    w.destroy();
    console.log('PASS syncInstances (Float32Array, KernelBuffer, bro.scene InstancedMesh)');
}

console.log('test_kernel_bridges: ALL PASSED');
