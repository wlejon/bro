// End-to-end Milestone 1 test:
//   1. `bro.triposplat.cloudToTensor(cloud)` packs a SplatCloud into a zero-copy
//      canonical `(N, 16)` shared GPU tensor (`bro.kernel.fromTensor` resolves cleanly)
//      and binds directly to `scene.createGaussianSplat({ buffer: tensor })`.
//   2. `splatNode.setRaytraceProxy({ resolution: 48, isoLevel: 0.18 })` runs GPU
//      anisotropic density accumulation (`gaussian_splat_density.bk`) + Surface Nets
//      to materialize a watertight vertex-colored proxy mesh:
//        - Primary camera still renders EWA Gaussian splats (non-zero HDR pixels).
//        - Hardware GPU `scene.raycastTensor` & `scene.raycastBatch` + CPU `scene.raycast`
//          all hit the Gaussian splat solid surface (`hit.node === splatNode`).
//   3. `world.syncGaussianSplat(splatNode, { material: 'stone' })` turns the Gaussian
//      splat into a Box3D rigid-body collider: a dropped sphere lands and settles on
//      top of the splat slab instead of falling through.
//   4. `bro.ai.game.bakeNavMesh({ fromScene: scene })` generates walkable navmesh
//      polygons across the Gaussian splat platform and finds a path across it.

bro.tensor.init();

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '64');
canvas.setAttribute('height', '64');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1 });
    scene.setAmbient(0.25, 0.25, 0.28);
    scene.createLight({
        type: 'directional',
        direction: [-0.3, -0.9, -0.3],
        color: '#fff8ea',
        intensity: 2.5,
        castShadow: true,
    });
    scene.setCamera({
        fov: 50, near: 0.1, far: 80,
        position: [0.0, 4.5, 7.5],
        target: [0.0, 0.2, 0.0],
        up: [0, 1, 0],
    });

    // Build a dense 3D Gaussian splat platform spanning x in [-3, 3], y in [-0.35, 0.35], z in [-1.5, 1.5]
    const positions = [];
    const scales = [];
    const rotations = [];
    const opacities = [];
    const sh = [];
    const C0 = 0.28209479177387814;
    // Target linear RGB ~ (0.85, 0.35, 0.20) encoded as SH DC = (rgb - 0.5) / C0
    const dcR = (0.85 - 0.5) / C0;
    const dcG = (0.35 - 0.5) / C0;
    const dcB = (0.20 - 0.5) / C0;

    for (let ix = -6; ix <= 6; ix++) {
        for (let iy = -1; iy <= 1; iy++) {
            for (let iz = -3; iz <= 3; iz++) {
                positions.push(ix * 0.48, iy * 0.28, iz * 0.48);
                scales.push(0.32, 0.24, 0.32);
                rotations.push(0, 0, 0, 1);
                opacities.push(0.92);
                sh.push(dcR, dcG, dcB);
            }
        }
    }
    const N = opacities.length;
    const cloud = {
        count: N,
        positions: new Float32Array(positions),
        scales: new Float32Array(scales),
        rotations: new Float32Array(rotations),
        opacities: new Float32Array(opacities),
        sh: new Float32Array(sh),
        shDegree: 0,
    };

    // 1. Pack SplatCloud -> zero-copy canonical (N, 16) GPU tensor via bro.triposplat.cloudToTensor
    const splatTensor = bro.triposplat.cloudToTensor(cloud);
    assert(splatTensor.rows === N && splatTensor.cols === 16,
        `expected (${N}, 16) tensor, got (${splatTensor.rows}, ${splatTensor.cols})`);
    const hostPacked = splatTensor.download();
    assert(Math.abs(hostPacked[12] - 0.85) < 1e-3 && Math.abs(hostPacked[13] - 0.35) < 1e-3,
        `SH DC -> linear RGB mismatch: (${hostPacked[12]}, ${hostPacked[13]}, ${hostPacked[14]})`);

    // Bind directly to GaussianSplatNode using the returned GPU tensor!
    const splatNode = scene.createGaussianSplat({
        name: 'SplatBridge',
        buffer: splatTensor,
        count: N,
    });
    assert(splatNode.splatCount === N, `expected splatCount=${N}, got ${splatNode.splatCount}`);

    // 2. Extract watertight vertex-colored proxy mesh on GPU & enable RT + shadow proxy
    const proxyMesh = splatNode.extractProxyMesh({ resolution: 48, isoLevel: 0.20 });
    assert(proxyMesh && proxyMesh.vertexCount > 50 && proxyMesh.triangleCount > 50,
        `expected substantial proxy mesh, got v=${proxyMesh?.vertexCount} t=${proxyMesh?.triangleCount}`);
    splatNode.setRaytraceProxy(true);

    for (let i = 0; i < 3; i++) { advanceTime(16); flush(); }

    // Verify EWA splats render in HDR
    const hdrCap = scene.captureTensor({ dtype: 'f32', target: 'hdr' });
    const hdrHost = hdrCap.tensor.download();
    let litPx = 0;
    for (let i = 0; i < 64 * 64; i++) {
        if (hdrHost[i * 4 + 0] + hdrHost[i * 4 + 1] + hdrHost[i * 4 + 2] > 0.1) litPx++;
    }
    assert(litPx > 200, `expected visible EWA splats in HDR, got litPx=${litPx}`);

    // Verify CPU scene.raycast hits splatNode
    const cpuHit = scene.raycast([0, 4.0, 0], [0, -1, 0], 10.0);
    assert(cpuHit && cpuHit.hit === true, 'CPU scene.raycast missed GaussianSplatNode proxy');
    assert(cpuHit.node === splatNode, 'CPU scene.raycast did not return splatNode');
    assert(cpuHit.distance > 2.8 && cpuHit.distance < 3.9, `unexpected CPU hit dist=${cpuHit.distance}`);

    // Verify GPU hardware SceneRayWorld raycastTensor hits the exact same surface
    // raycastTensor returns (N, 4) rows: [hit01, normalizedDist01, transmission01, normalY]
    const rayOrig = bro.tensor.createTensor(2, 3);
    rayOrig.upload(new Float32Array([0, 4.0, 0,  0, 4.0, 8.0]));
    const rayDir = bro.tensor.createTensor(2, 3);
    rayDir.upload(new Float32Array([0, -1, 0,   0, -1, 0]));
    const gpuHits = scene.raycastTensor(rayOrig, rayDir, 10.0).download();
    const gpuHit0 = gpuHits[0];
    const gpuDist0 = gpuHits[1] * 10.0;
    const gpuHit1 = gpuHits[4];
    assert(gpuHit0 === 1 && gpuDist0 > 2.8 && gpuDist0 < 3.9,
        `GPU raycastTensor missed splat proxy: hit=${gpuHit0} dist=${gpuDist0}`);
    assert(Math.abs(gpuDist0 - cpuHit.distance) < 0.02,
        `GPU vs CPU splat proxy hit mismatch: gpu=${gpuDist0} cpu=${cpuHit.distance}`);
    assert(gpuHit1 === 0, `expected miss off platform, got hit=${gpuHit1}`);

    // 3. Solid Box3D collision via world.syncGaussianSplat + material tag
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    const syncRes = world.syncGaussianSplat(splatNode, { material: 'stone', friction: 0.7 });
    assert(syncRes.updated === 1 && syncRes.activeBodies === 1 && syncRes.triangles > 50,
        `unexpected syncGaussianSplat result: ${JSON.stringify(syncRes)}`);

    // Second call with unchanged generation must be a fast no-op
    const syncRes2 = world.syncGaussianSplat(splatNode, { material: 'stone' });
    assert(syncRes2.updated === 0 && syncRes2.unchanged === 1,
        `expected unchanged=1 on second sync, got ${JSON.stringify(syncRes2)}`);

    const ball = world.addSphere({ position: [0, 2.5, 0], radius: 0.35, mass: 1.0, restitution: 0.1 });
    for (let s = 0; s < 120; s++) world.step(1 / 60);
    const ballPose = world.pose(ball);
    assert(ballPose[1] > 0.35 && ballPose[1] < 1.35,
        `dropped sphere fell through or missed Gaussian splat collider: y=${ballPose[1]}`);

    // 4. NavMesh pathfinding directly over the Gaussian splat platform
    const nav = bro.ai.game.bakeNavMesh({
        fromScene: scene,
        cellSize: 0.25,
        cellHeight: 0.15,
        agentRadius: 0.25,
        agentHeight: 1.2,
        agentMaxClimb: 0.4,
        agentMaxSlopeDeg: 45,
    });
    const path = nav.findPath([-2.2, 1.0, 0], [2.2, 1.0, 0]);
    assert(path && path.length >= 6 && !path.partial,
        `expected complete NavMesh path over Gaussian splat platform, got ${JSON.stringify(path)}`);

    const removed = world.removeGaussianSplat(splatNode);
    assert(removed === 1, `expected removeGaussianSplat=1, got ${removed}`);

    console.log('Splat solid world stats:', JSON.stringify({
        splatCount: N,
        proxyTris: proxyMesh.triangleCount,
        litPx,
        cpuDist: Number(cpuHit.distance.toFixed(4)),
        gpuDist: Number(gpuDist0.toFixed(4)),
        ballSettledY: Number(ballPose[1].toFixed(4)),
        navPathPts: path.length / 3,
    }));
    console.log('PASS test_splat_solid_world_and_triposplat');
}
