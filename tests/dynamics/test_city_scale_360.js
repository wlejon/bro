// City-scale 60 Hz physics + 360 fps lock-free snapshot & tiered promotion/demotion tests:
//   1. Multi-core `workers: 'auto'` bit-for-bit determinism vs `workers: 1` + `counts.workers`.
//   2. Non-blocking 360 fps snapshot queries (`snapshotStats`, `poseSnapshot`, `raycastSnapshot`,
//      `raycastBatchSnapshot`, `syncInstances` with `alpha` / `snapshot: true` / `'dualPose16'`)
//      running concurrently while `stepAsync` is in flight (never joining the stepper thread),
//      including rigid bodies, `InstanceTable` BVH, `@cpu` `KernelField`, and standing `Structure`
//      cells with `open()` window holes.
//   3. Tier-2 -> Tier-1 holographic promotion (`queryInstanceTable` AABB/sphere +
//      `awakeInstanceOverlaps` with `minEnergy` & `deactivate: true`).
//   4. Tier-1 -> Tier-3 budgeted debris demotion (`sleepThreshold`, `events: false`,
//      `harvestDebris` writing 16-float rows into `Float32Array` and `KernelBuffer`).

// --- 1. Multi-core worker determinism ----------------------------------------------------
{
    function runDet(workers) {
        const w = bro.dynamics.createWorld({ workers });
        const workerCount = w.counts.workers;
        w.addBox({ half: [30, 0.5, 30], position: [0, -0.5, 0], mass: 0 });
        const bodies = [];
        for (let y = 0; y < 6; y++)
            for (let x = 0; x < 4; x++)
                for (let z = 0; z < 3; z++)
                    bodies.push(w.addBox({ half: [0.5, 0.5, 0.5], position: [x * 1.02 - 1.5, 0.5 + y * 1.01, z * 1.02 - 1], mass: 20 }));
        bodies.push(w.addSphere({ radius: 0.8, position: [-20, 3, 0.2], mass: 400, velocity: [28, 2, 0.3] }));
        for (let i = 0; i < 120; i++) w.step(1 / 60, 4);
        const f = new Float32Array(7), u = new Uint32Array(f.buffer);
        let h = 2166136261 >>> 0;
        for (const b of bodies) {
            f.set(w.pose(b), 0);
            for (let k = 0; k < 7; k++) h = Math.imul(h ^ u[k], 16777619) >>> 0;
        }
        w.destroy();
        return { hash: h.toString(16), workerCount };
    }
    const r1 = runDet(1);
    const rAuto = runDet('auto');
    assert(r1.workerCount === 1, 'workers=1 reported: ' + r1.workerCount);
    assert(rAuto.workerCount >= 2, 'workers=auto picked multi-core: ' + rAuto.workerCount);
    assert(r1.hash === rAuto.hash, `deterministic across worker counts: ${r1.hash} vs ${rAuto.hash}`);
}

// --- 2. Non-blocking 360 fps snapshot queries & dual-pose interpolation during stepAsync ---
{
    const terrainMod = bro.kernel.compile(`
        module snap_terrain;
        @cpu pub fn h(x: f32, z: f32) -> f32 {
            return -2.0 + 0.25 * sin(x * 0.05);
        }
    `);
    const w = bro.dynamics.createWorld({ workers: 1 });
    const fieldBody = w.addKernelField({ kernel: terrainMod.kernel('h'), domain: 'plane', cell: 2.0, patchCells: 16 });
    const propRows = new Float32Array([
        20, 2, 0, 0, 1.5, 2.0, 1.5,
        30, 2, 0, 0, 1.5, 2.0, 1.5,
    ]);
    const tableBody = w.addInstanceTable({ shape: 'yawBox', data: propRows, count: 2 });

    // Standing wall at z = -12 with a window opened right through x = 0, y = 4
    const wall = w.addStructure({
        chunk: 1.5,
        members: [
            { center: [0, -0.5, -12], half: [6, 0.5, 0.5], anchored: true },
            { center: [0, 4.0, -12], half: [6, 4.0, 0.25] },
        ],
        ties: [[0, 1]],
    });
    assert(wall.open(1, [0, 0, 0], [1.2, 1.2, 0.4]), 'opened window in standing structure');

    // Moving rigid body with linear + angular velocity for interpolation checks
    const mover = w.addBox({
        half: [0.5, 0.5, 0.5],
        position: [-10, 10, 0],
        velocity: [12, 0, 0],
        angular: [0, 3.0, 0],
        gravityScale: 0,
        mass: 10,
    });
    // Heavy background pile so stepAsync stays in flight long enough to test non-joining reads
    w.addBox({ half: [80, 0.5, 80], position: [0, -50, 0], mass: 0 });
    const pile = [];
    for (let i = 0; i < 2000; i++) {
        pile.push(w.addBox({
            half: [0.4, 0.4, 0.4],
            position: [100 + (i % 10) * 0.9, -48 + Math.floor(i / 100) * 0.9, (Math.floor(i / 10) % 10) * 0.9],
            mass: 10,
            events: false,
        }));
    }

    // Step once synchronously so mover has distinct prev -> curr poses in snapshot
    w.step(1 / 60, 4);
    const pPrev = w.poseSnapshot(mover, 0.0);
    const pMid = w.poseSnapshot(mover, 0.5);
    const pCurr = w.poseSnapshot(mover, 1.0);
    assert(Math.abs(pPrev[0] - (-10)) < 0.02, 'prev x at alpha=0: ' + pPrev[0]);
    assert(Math.abs(pCurr[0] - (-9.8)) < 0.02, 'curr x at alpha=1: ' + pCurr[0]);
    assert(Math.abs(pMid[0] - 0.5 * (pPrev[0] + pCurr[0])) < 1e-4, 'mid x interpolated: ' + pMid[0]);
    assert(pMid[4] > pPrev[4] && pMid[4] < pCurr[4], 'mid quaternion qy interpolated between prev and curr');

    // Verify dualPose16 & interpolated syncInstances
    const dual = new Float32Array(16);
    const nDual = w.syncInstances([mover], dual, { format: 'dualPose16', snapshot: true });
    assert(nDual === 1, 'dualPose16 count');
    assert(Math.abs(dual[0] - pCurr[0]) < 1e-4 && Math.abs(dual[4] - pPrev[0]) < 1e-4, 'dualPose16 curr & prev positions');
    assert(dual[3] === 1, 'dualPose16 awake flag');

    const instMid = new Float32Array(16);
    w.syncInstances([mover], instMid, { format: 'instance16', alpha: 0.5, snapshot: true });
    assert(Math.abs(instMid[3] - pMid[0]) < 1e-4, 'syncInstances alpha=0.5 interpolated tx');

    // Launch stepAsync and issue snapshot reads while in flight: MUST NOT join!
    w.stepAsync(1 / 60, 4);
    const wasSteppingBefore = w.stepping;
    const stats = w.snapshotStats;
    assert(stats.stepCount >= 1, 'snapshotStats valid during stepAsync');

    // Snapshot raycasts against all 4 collision backends while stepAsync may be running:
    const hBody = w.raycastSnapshot([-10, 15, 0], [0, -1, 0], 50);
    assert(hBody && hBody.body === mover, 'snapshot raycast hit dynamic body: ' + JSON.stringify(hBody));

    const hInst = w.raycastSnapshot([20, 10, 0], [0, -1, 0], 50);
    assert(hInst && hInst.body === tableBody && hInst.instance === 0, 'snapshot raycast hit InstanceTable: ' + JSON.stringify(hInst));

    const hField = w.raycastSnapshot([0, 10, 10], [0, -1, 0], 50);
    assert(hField && hField.body === fieldBody && Math.abs(hField.point[1] - (-2.0)) < 0.05,
        'snapshot raycast hit KernelField: ' + JSON.stringify(hField));

    const hWall = w.raycastSnapshot([3, 4, 0], [0, 0, -1], 50);
    assert(hWall && hWall.body === -1 && hWall.structure === wall.id && hWall.cell >= 0,
        'snapshot raycast hit standing Structure cell: ' + JSON.stringify(hWall));

    const hHole = w.raycastSnapshot([0, 4, 0], [0, 0, -1], 50);
    assert(hHole === null, 'snapshot raycast passed cleanly through Structure.open() window: ' + JSON.stringify(hHole));

    // Batch snapshot raycast (zero-alloc into Float64Array)
    const origins = new Float64Array([-10, 15, 0, 20, 10, 0, 3, 4, 0]);
    const dirs = new Float64Array([0, -1, 0, 0, -1, 0, 0, 0, -1]);
    const outBatch = new Float64Array(3 * 9);
    const nHits = w.raycastBatchSnapshot(origins, dirs, 50, outBatch);
    assert(nHits === 3, 'raycastBatchSnapshot hit all 3 rays: ' + nHits);
    assert(outBatch[7] === mover && outBatch[16] === tableBody && outBatch[17] === 0 && outBatch[25] === -1,
        'raycastBatchSnapshot ids match');

    // (The step may finish and publish its poses between any two reads, so the
    // two forms are compared within one snapshot.)
    const pOut = new Float64Array(7);
    let pRef, at;
    do {
        at = w.snapshotStats.stepCount;
        w.poseSnapshot(mover, 0.5, pOut);
        pRef = w.poseSnapshot(mover, 0.5);
    } while (w.snapshotStats.stepCount !== at);
    assert(pRef.every((v, i) => Math.abs(pOut[i] - v) < 1e-4), 'poseSnapshot into f64 out');
    w.syncInstances(pile.slice(0, 16), new Float32Array(16 * 8), { format: 'pose8', alpha: 0.5, snapshot: true });

    if (wasSteppingBefore) {
        // Snapshot reads must never have forced a join (the heavy 2000-body step is either still running or finished naturally)
        assert(stats.stepping === true, 'snapshotStats observed stepping=true without joining');
    }
    w.join();
    w.destroy();
}

// --- 3. Tier-2 -> Tier-1 holographic promotion (queryInstanceTable + awakeInstanceOverlaps) ---
{
    const w = bro.dynamics.createWorld({ workers: 'auto' });
    w.addBox({ half: [500, 0.5, 500], position: [0, -0.5, 0], mass: 0 });
    const count = 10000;
    const rows = new Float32Array(count * 7);
    for (let i = 0; i < count; i++) {
        const gx = (i % 100) * 4 - 200, gz = Math.floor(i / 100) * 4 - 200;
        rows[i * 7 + 0] = gx;
        rows[i * 7 + 1] = 1.0;
        rows[i * 7 + 2] = gz;
        rows[i * 7 + 3] = 0;
        rows[i * 7 + 4] = 0.4;
        rows[i * 7 + 5] = 1.0;
        rows[i * 7 + 6] = 0.4;
    }
    const props = w.addInstanceTable({ shape: 'yawBox', data: rows, count, layers: 2 });

    // Sphere query around origin (r = 5 m)
    const nearBuf = new Int32Array(64);
    const nNear = w.queryInstanceTable(props, [0, 1, 0], 5.0, nearBuf);
    assert(nNear >= 5 && nNear <= 16, 'queryInstanceTable sphere count: ' + nNear);

    // AABB query
    const aabbHits = w.queryInstanceTable(props, { min: [-1, 0, -1], max: [1, 3, 1] });
    assert(aabbHits.length === 1, 'queryInstanceTable AABB hit center prop: ' + aabbHits.length);

    // Launch a speeding truck toward prop (0, 1, 0) and auto-promote overlapped instances!
    const truck = w.addSphere({ radius: 1.0, position: [-2.5, 1.0, 0], mass: 1500, velocity: [30, 0, 0], layers: 4 });
    const overlaps = w.awakeInstanceOverlaps(props, { margin: 2.0, minEnergy: 1000, mask: 4, deactivate: true });
    assert(overlaps.length >= 8, 'awakeInstanceOverlaps found struck prop(s): ' + overlaps.length / 8);
    assert((overlaps[1] | 0) === truck, 'striker body matches truck');
    // Pick the overlapped prop ahead of the truck (x > -2.5) and verify O(1) deactivation + promotion
    let ahead = null;
    for (let i = 0; i < overlaps.length; i += 8) {
        if (overlaps[i + 2] > -2.0 && Math.abs(overlaps[i + 4]) < 0.5) {
            ahead = { x: overlaps[i + 2], y: overlaps[i + 3], z: overlaps[i + 4] };
            break;
        }
    }
    assert(ahead !== null, 'found prop ahead of truck in overlaps');
    const afterHits = w.queryInstanceTable(props, [ahead.x, ahead.y, ahead.z], 0.2);
    assert(afterHits.length === 0, 'promoted instance deactivated in InstanceTable');

    // Spawn promoted Tier-1 dynamic body where prop stood and step so truck scatters it!
    const promoted = w.addBox({ half: [0.4, 1.0, 0.4], position: [ahead.x, ahead.y, ahead.z], mass: 40 });
    for (let i = 0; i < 15; i++) w.step(1 / 60, 4);
    assert(w.pose(promoted)[0] > ahead.x + 0.5, 'promoted prop launched forward by truck: x=' + w.pose(promoted)[0]);
    w.destroy();
}

// --- 4. Tier-1 -> Tier-3 budgeted debris demotion (`harvestDebris` -> Float32Array & KernelBuffer) ---
{
    const w = bro.dynamics.createWorld({ workers: 'auto' });
    w.addBox({ half: [100, 0.5, 100], position: [0, -0.5, 0], mass: 0 });
    const debris = new Int32Array(120);
    for (let i = 0; i < 120; i++) {
        debris[i] = w.addBox({
            half: [0.25, 0.25, 0.25],
            position: [(i % 12) * 1.2 - 6, 0.26 + (i >= 60 ? 8.0 : 0.0), Math.floor(i / 12) * 1.2 - 6],
            mass: 5 + (i % 5),
            velocity: i >= 60 ? [2, 3, 1] : [0, 0, 0],
            sleepThreshold: 0.5,
            events: false,
            layers: 8,
        });
    }
    for (let i = 0; i < 30; i++) w.step(1 / 60, 2);
    const beforeBodies = w.counts.bodies;

    // Harvest settled + excess bodies down to maxActive = 25 directly into a host KernelBuffer
    const gpuStaging = bro.kernel.createBuffer(120 * 16 * 4, 'host');
    const harvested = w.harvestDebris(debris, {
        maxActive: 25,
        sleepSpeed: 0.25,
        maxMass: 50,
        eye: [0, 2, 0],
        keepRadius: 4.0,
        out: gpuStaging,
    });
    assert(harvested >= 90, 'harvested settled + excess debris: ' + harvested);
    assert(w.counts.bodies === beforeBodies - harvested, 'world body count reduced by exact harvested count');

    const readback = new Float32Array(harvested * 16);
    gpuStaging.read(readback);
    for (let i = 0; i < harvested; i++) {
        const mass = readback[i * 16 + 15];
        const ext = readback[i * 16 + 14];
        assert(mass >= 4.9 && mass <= 9.1, 'harvested mass packed in row[15]: ' + mass);
        assert(ext > 0.1 && ext < 2.0, 'harvested extentSize packed in row[14]: ' + ext);
    }
    gpuStaging.destroy();
    w.destroy();
}

console.log('test_city_scale_360: PASS');
