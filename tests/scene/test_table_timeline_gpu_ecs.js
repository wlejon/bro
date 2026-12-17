// Milestone 3: Zero-copy / SIMD bro.table & Timeline <-> GPU SharedBuffer / SceneGraph /
// bro.dynamics Time-Traveling ECS verification under strict Vulkan validation.

bro.tensor.init();

(async () => {
    const N = 512;
    const DT = 1.0 / 60.0;

    // 1. Create scene with InstancedMeshNode and GaussianSplatNode
    const canvas = document.createElement('canvas');
    canvas.setAttribute('width', '160');
    canvas.setAttribute('height', '120');
    document.body.appendChild(canvas);
    flush();

    const scene = canvas.getContext('scene');
    if (!scene) {
        missingGpuContext('scene');
        return;
    }
    scene.setToneMap('linear', 1.0);
    scene.setAmbient(0.25, 0.25, 0.30);
    scene.setCamera({
        fov: 50, near: 0.1, far: 100,
        position: [0, 5.5, 11.5],
        target: [0, 1.8, 0],
        up: [0, 1, 0],
    });
    scene.createLight({ kind: 'directional', direction: [-0.4, -1.0, -0.5], color: '#fffaf0', intensity: 2.5 });

    const boxMesh = Mesh.box(1, 1, 1);
    const instNode = scene.createInstancedMesh({
        mesh: boxMesh,
        color: [1, 1, 1, 1],
        roughness: 0.45,
        metallic: 0.05,
    });
    const splatNode = scene.createGaussianSplat({ name: 'table_splats' });
    splatNode.visible = false;

    // 2. Create Box3D dynamics world with a static floor and 512 dynamic boxes
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    world.addBox({ kind: 'static', half: [30, 0.5, 30], position: [0, -0.5, 0] });

    const bodies = new Int32Array(N);
    for (let i = 0; i < N; i++) {
        const gx = (i % 16) - 7.5;
        const gz = (Math.floor(i / 16) % 16) - 7.5;
        const gy = (i === N - 1) ? 12.0 : (1.5 + Math.floor(i / 256) * 1.4 + ((i * 37) % 10) * 0.12);
        const px0 = (i === N - 1) ? 0.0 : gx * 0.52;
        const pz0 = (i === N - 1) ? 0.0 : gz * 0.52;
        const b = world.addBox({
            half: [0.18, 0.18, 0.18],
            position: [px0, gy, pz0],
            mass: 1.0,
            restitution: 0.35,
            friction: 0.4,
        });
        world.setVelocity(b, [((i % 7) - 3) * 0.35, 0.5 + (i % 5) * 0.25, (((i * 3) % 7) - 3) * 0.35], [0.2, 0.1, -0.15]);
        bodies[i] = b;
    }

    // 3. Create ECS bro.table + Timeline
    const tbl = bro.table.create({
        body: 'i32',
        px: 'f32', py: 'f32', pz: 'f32',
        qx: 'f32', qy: 'f32', qz: 'f32', qw: 'f32',
        vx: 'f32', vy: 'f32', vz: 'f32',
        wx: 'f32', wy: 'f32', wz: 'f32',
        r: 'f32', g: 'f32', b: 'f32', a: 'f32',
    });
    const initSynced = world.syncToTable(tbl, { bodies });
    assert(initSynced === N, `expected ${N} synced bodies, got ${initSynced}`);
    assert(tbl.rowCount === N, `expected ${N} table rows, got ${tbl.rowCount}`);

    const tl = bro.table.createTimeline(tbl, { keyframeInterval: 8 });

    // 4. Compile GPU .bk kernel operating directly on Table's SharedBuffer [vx, vy, vz, r, g, b]
    const colorMod = bro.kernel.compile(`
        @kernel @grid(1)
        pub fn tint_from_vel(g: grid<1>, rows: rw_store<f32, 1>, n: i32) {
            let i: i32 = g.x();
            if i >= n { return; }
            let o: i32 = i * 6;
            let vx: f32 = rows[o + 0];
            let vy: f32 = rows[o + 1];
            let vz: f32 = rows[o + 2];
            let spd: f32 = sqrt(vx * vx + vy * vy + vz * vz);
            let t: f32 = clamp(spd * 0.18, 0.0, 1.0);
            rows[o + 3] = 0.2 + 0.8 * t;
            rows[o + 4] = 0.85 - 0.55 * t;
            rows[o + 5] = 0.95 - 0.75 * t;
        }
    `, { name: 'ecs_vel_tint.bk' });
    const tintKernel = colorMod.kernel('tint_from_vel');

    const velCols = ['vx', 'vy', 'vz', 'r', 'g', 'b'];
    const shared = tbl.packToShared(velCols);
    assert(shared.rows === N && shared.cols === 6, `unexpected shared shape: ${shared.rows}x${shared.cols}`);
    if (!shared.zeroCopy && /not the engine's Vulkan device/.test(shared.why || '')) {
        skipTest(`no zero-copy here: ${shared.why} (tensor on ${bro.tensor.backend})`);
        return;
    }
    assert(shared.zeroCopy === true, 'expected zeroCopy SharedBuffer on Vulkan: ' + (shared.why || ''));

    let instBuf = null;
    let tick10Pos = null;
    let tick10Vel = null;
    let tick10Img = null;
    let tick10Cap = null;
    let tick20Pos = null;
    let tick20Vel = null;

    for (let tick = 0; tick <= 25; tick++) {
        if (tick > 0) world.step(DT, 4);
        world.syncToTable(tbl);

        // Zero-allocation GPU roundtrip: table -> SharedBuffer -> .bk kernel -> table
        tbl.packToShared(velCols, { out: shared });
        tintKernel.dispatch([N], shared.buffer, N);
        const unpacked = tbl.unpackFromShared(shared, velCols);
        assert(unpacked === N, `unpackFromShared expected ${N}, got ${unpacked}`);

        const syncRes = tbl.syncToInstancedMesh(instNode, { buffer: instBuf, scale: 0.32 });
        instBuf = syncRes.buffer;
        assert(syncRes.count === N, `syncToInstancedMesh expected ${N}, got ${syncRes.count}`);

        assert(tl.commitSnapshot(tick), `commitSnapshot(${tick}) failed`);

        if (tick === 10) {
            tick10Pos = tbl.toTensor(['px', 'py', 'pz'], { dtype: 'f32' }).download();
            tick10Vel = tbl.toTensor(['vx', 'vy', 'vz'], { dtype: 'f32' }).download();
            flush();
            tick10Cap = scene.captureTensor({ width: 160, height: 120, dtype: 'f32' });
            tick10Img = tick10Cap.tensor.download();
        }
        if (tick === 20) {
            tick20Pos = tbl.toTensor(['px', 'py', 'pz'], { dtype: 'f32' }).download();
            tick20Vel = tbl.toTensor(['vx', 'vy', 'vz'], { dtype: 'f32' }).download();
        }
    }

    // 5. Verify COW chunk-skip diff and in-place toTensor({ out })
    const sameDiff = tl.diff(10, 10);
    assert(sameDiff.modified.length === 0 && sameDiff.added.length === 0 && sameDiff.removed.length === 0,
        `expected empty self-diff at tick 10, got ${sameDiff.modified.length}`);
    const spanDiff = tl.diff(10, 20);
    assert(spanDiff.modified.length > N, `expected >${N} modified cells from tick 10..20, got ${spanDiff.modified.length}`);

    const reusePosT = bro.tensor.createTensor(N, 3);
    const outRef = tl.toTensorAt(10, ['px', 'py', 'pz'], { dtype: 'f32', out: reusePosT });
    assert(outRef === reusePosT, 'toTensorAt({ out }) should return the target tensor in-place');
    const past10Arr = reusePosT.download();
    let maxPastErr = 0;
    for (let i = 0; i < tick10Pos.length; i++) {
        maxPastErr = Math.max(maxPastErr, Math.abs(past10Arr[i] - tick10Pos[i]));
    }
    assert(maxPastErr < 1e-6, `Timeline.toTensorAt(10) mismatch: ${maxPastErr}`);

    // Verify Timeline.packToSharedAt and syncToGaussianSplatAt
    const pastShared = tl.packToSharedAt(10, ['px', 'py', 'pz']);
    assert(pastShared.rows === N && pastShared.cols === 3, 'packToSharedAt shape mismatch');
    const splatRes = tl.syncToGaussianSplatAt(10, splatNode, { scale: 0.12, opacity: 0.9 });
    assert(splatRes.count === N, `syncToGaussianSplatAt expected ${N}, got ${splatRes.count}`);

    // Verify setInstanceRows directly accepts SharedBuffer / GpuTensor
    const sharedInst16 = bro.tensor.createSharedBuffer(N, 16, 'f32');
    instNode.setInstanceRows(sharedInst16, N);

    // 6. Time-travel rewind to tick 10: verify exact state restore, viewport match, and deterministic replay!
    const restored = world.scrubTimeline(tl, 10);
    assert(restored === N, `scrubTimeline expected ${N}, got ${restored}`);
    // Verify all 512 bodies restored bit-accurately at tick 10
    world.syncToTable(tbl);
    const scrubbed10Pos = tbl.toTensor(['px', 'py', 'pz'], { dtype: 'f32' }).download();
    const scrubbed10Vel = tbl.toTensor(['vx', 'vy', 'vz'], { dtype: 'f32' }).download();
    let maxScrubPosErr = 0, maxScrubVelErr = 0;
    for (let i = 0; i < tick10Pos.length; i++) {
        maxScrubPosErr = Math.max(maxScrubPosErr, Math.abs(scrubbed10Pos[i] - tick10Pos[i]));
        maxScrubVelErr = Math.max(maxScrubVelErr, Math.abs(scrubbed10Vel[i] - tick10Vel[i]));
    }
    assert(maxScrubPosErr < 1e-6, `scrubTimeline tick-10 pos restore err: ${maxScrubPosErr}`);
    assert(maxScrubVelErr < 1e-6, `scrubTimeline tick-10 vel restore err: ${maxScrubVelErr}`);

    tl.syncToInstancedMeshAt(10, instNode, { buffer: instBuf, scale: 0.32 });
    flush();
    const rewoundCap = scene.captureTensor({ width: 160, height: 120, dtype: 'f32' });
    const rewoundImg = rewoundCap.tensor.download();
    let imgMae = 0;
    for (let i = 0; i < tick10Img.length; i++) imgMae += Math.abs(rewoundImg[i] - tick10Img[i]);
    imgMae /= tick10Img.length;
    const eyeDiff = bro.eye.compare(
        { tensor: tick10Cap.tensor, width: 160, height: 120, linear: true },
        { tensor: rewoundCap.tensor, width: 160, height: 120, linear: true }
    );

    // Re-step ticks 11..20 from rewound state
    for (let step = 0; step < 10; step++) {
        world.step(DT, 4);
    }
    world.syncToTable(tbl);
    const replay20Pos = tbl.toTensor(['px', 'py', 'pz'], { dtype: 'f32' }).download();
    const replay20Vel = tbl.toTensor(['vx', 'vy', 'vz'], { dtype: 'f32' }).download();

    let maxPosReplayErr = 0;
    let maxVelReplayErr = 0;
    let maxFreeFlightPosErr = 0;
    for (let i = 0; i < N; i++) {
        const dp = Math.max(
            Math.abs(replay20Pos[i * 3 + 0] - tick20Pos[i * 3 + 0]),
            Math.abs(replay20Pos[i * 3 + 1] - tick20Pos[i * 3 + 1]),
            Math.abs(replay20Pos[i * 3 + 2] - tick20Pos[i * 3 + 2])
        );
        const dv = Math.max(
            Math.abs(replay20Vel[i * 3 + 0] - tick20Vel[i * 3 + 0]),
            Math.abs(replay20Vel[i * 3 + 1] - tick20Vel[i * 3 + 1]),
            Math.abs(replay20Vel[i * 3 + 2] - tick20Vel[i * 3 + 2])
        );
        maxPosReplayErr = Math.max(maxPosReplayErr, dp);
        maxVelReplayErr = Math.max(maxVelReplayErr, dv);
        // Body N-1 is in isolated free flight (zero contacts) -> exact deterministic reproduction
        if (i === N - 1) {
            maxFreeFlightPosErr = Math.max(maxFreeFlightPosErr, dp);
        }
    }

    // Verify GPU tint actually wrote varied RGB colors into the table
    const rgb10 = tl.toTensorAt(10, ['r', 'g', 'b'], { dtype: 'f32' }).download();
    let minR = 1e9, maxR = -1e9;
    for (let i = 0; i < N; i++) {
        minR = Math.min(minR, rgb10[i * 3]);
        maxR = Math.max(maxR, rgb10[i * 3]);
    }

    console.log('Table/Timeline GPU ECS:', JSON.stringify({
        entities: N,
        diffMod10to20: spanDiff.modified.length,
        maxScrubPosErr: Number(maxScrubPosErr.toFixed(7)),
        maxScrubVelErr: Number(maxScrubVelErr.toFixed(7)),
        rewoundImgMae: Number(imgMae.toFixed(6)),
        eyeDiff: Number(eyeDiff.score.toFixed(5)),
        maxFreeFlightPosErr: Number(maxFreeFlightPosErr.toFixed(7)),
        maxPosReplayErr: Number(maxPosReplayErr.toFixed(6)),
        maxVelReplayErr: Number(maxVelReplayErr.toFixed(6)),
        tintRRange: [Number(minR.toFixed(3)), Number(maxR.toFixed(3))],
    }));

    assert(imgMae < 0.01 && eyeDiff.score < 0.05, `rewound tick-10 viewport mismatch: mae=${imgMae}, eye=${eyeDiff.score}`);
    assert(maxFreeFlightPosErr < 1e-5, `free-flight deterministic replay pos err too high: ${maxFreeFlightPosErr}`);
    assert(maxPosReplayErr < 0.02, `colliding pile replay pos err too high: ${maxPosReplayErr}`);
    assert(maxVelReplayErr < 0.1, `colliding pile replay vel err too high: ${maxVelReplayErr}`);
    assert(maxR - minR > 0.05, `expected varied GPU velocity tint in table RGB, got [${minR}, ${maxR}]`);

    world.destroy();
    console.log('PASS test_table_timeline_gpu_ecs');
})();
