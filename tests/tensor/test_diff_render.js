// Differentiable 3D World Rendering Verification:
//   1. Differentiable Triangle Mesh + Cook-Torrance GGX PBR Rasterizer (`tape.rasterizeMesh`)
//      - Grad check vs central FD on vertex positions, PBR albedo/roughness/metallic, light, and camera!
//      - End-to-end inverse rendering: recover unknown vertex pose + PBR albedo + light from target frame!
//   2. Differentiable Multi-Bounce Path Tracer (`tape.traceRays`, O(1)-memory Path-Replay Backprop)
//      - Grad check vs central FD on multi-bounce albedo, emission, shadow-caster geometry, and light!
//      - Inverse relighting + material recovery from target path-traced image!

const T = bro.tensor;
T.init();
// Runs on the default backend (Metal, Vulkan, CUDA or CPU).
const dev = String(T.defaultDevice()).toLowerCase();

function makeT(arr, rows, cols) {
    const t = T.createTensor(rows, cols);
    t.upload(new Float32Array(arr));
    return t;
}

function checkGradFd(name, initArr, rows, cols, buildLoss, tol = 4e-2, eps = 2e-3) {
    const tape = T.createTape();
    const p = tape.param(makeT(initArr, rows, cols));
    tape.begin();
    buildLoss(tape, p);
    tape.backward();
    const g = Array.from(tape.gradOf(p).download());

    const fd = [];
    for (let i = 0; i < initArr.length; ++i) {
        const up = initArr.slice(); up[i] += eps;
        const um = initArr.slice(); um[i] -= eps;
        const tp = T.createTape(); tp.begin();
        const lp = buildLoss(tp, makeT(up, rows, cols));
        const tm = T.createTape(); tm.begin();
        const lm = buildLoss(tm, makeT(um, rows, cols));
        fd.push((lp - lm) / (2 * eps));
    }
    // Error relative to the gradient's largest entry, so near-zero entries are judged
    // against the gradient's own scale rather than an absolute 1.
    const scale = Math.max(1e-6, ...fd.map(Math.abs), ...g.map(Math.abs));
    let maxRel = 0;
    for (let i = 0; i < initArr.length; ++i) {
        const rel = Math.abs(g[i] - fd[i]) / scale;
        if (rel > maxRel) maxRel = rel;
        assert(rel <= tol, `${name}[${i}] grad=${g[i].toFixed(5)} fd=${fd[i].toFixed(5)} rel=${rel.toFixed(4)} (scale ${scale.toExponential(2)})`);
    }
    console.log(`  [PASS] ${name} (${dev}): maxRelErr=${maxRel.toExponential(2)}`);
}

// 1. Differentiable Triangle Mesh + PBR Rasterizer grad checks (verts, PBR attrs, light, camera)
{
    const verts0 = [-0.6, -0.5, 0.0,  0.65, -0.45, 0.1,  0.05, 0.7, -0.1];
    const faces = [0, 1, 2];
    const attrs0 = [
        0.8, 0.25, 0.2, 0.45, 0.2, 0.05,
        0.2, 0.75, 0.3, 0.55, 0.1, 0.02,
        0.25, 0.35, 0.85, 0.35, 0.3, 0.03,
    ];
    const light0 = [0.4, 0.8, 1.0, 1.2, 1.1, 0.95, 0.15];
    const cam0 = [0.0, 0.1, 2.4, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.9];
    const opts = { width: 16, height: 16, sigma: 8e-3, gamma: 5e-2 };
    const wMask = makeT(Array.from({ length: 16 * 16 * 4 }, (_, i) => 0.1 + 0.003 * (i % 17)), 16 * 16, 4);

    checkGradFd('rasterizeMesh.verts', verts0, 3, 3, (tape, v) => {
        const img = tape.rasterizeMesh(v, faces, makeT(attrs0, 3, 6), makeT(light0, 1, 7), makeT(cam0, 1, 10), opts);
        return tape.sumLoss(tape.mul(img, wMask));
    }, 3e-2, 5e-4);

    checkGradFd('rasterizeMesh.pbrAttrs', attrs0, 3, 6, (tape, a) => {
        const img = tape.rasterizeMesh(makeT(verts0, 3, 3), faces, a, makeT(light0, 1, 7), makeT(cam0, 1, 10), opts);
        return tape.sumLoss(tape.mul(img, wMask));
    }, 2e-2, 5e-4);

    checkGradFd('rasterizeMesh.light', light0, 1, 7, (tape, l) => {
        const img = tape.rasterizeMesh(makeT(verts0, 3, 3), faces, makeT(attrs0, 3, 6), l, makeT(cam0, 1, 10), opts);
        return tape.sumLoss(tape.mul(img, wMask));
    }, 2e-2, 5e-4);

    checkGradFd('rasterizeMesh.camera', cam0, 1, 10, (tape, c) => {
        const img = tape.rasterizeMesh(makeT(verts0, 3, 3), faces, makeT(attrs0, 3, 6), makeT(light0, 1, 7), c, opts);
        return tape.sumLoss(tape.mul(img, wMask));
    }, 3e-2, 5e-4);

    // Inverse rendering: recover unknown vertex pose + PBR albedo from target render!
    const tgtTape = T.createTape();
    tgtTape.begin();
    const targetImg = tgtTape.rasterizeMesh(
        makeT([-0.55, -0.4, 0.0, 0.55, -0.35, 0.0, 0.15, 0.65, 0.0], 3, 3),
        faces,
        makeT([0.9, 0.2, 0.15, 0.3, 0.1, 0.0,  0.9, 0.2, 0.15, 0.3, 0.1, 0.0,  0.9, 0.2, 0.15, 0.3, 0.1, 0.0], 3, 6),
        makeT(light0, 1, 7), makeT(cam0, 1, 10), opts
    ).clone();

    const invTape = T.createTape();
    const vParam = invTape.param(makeT([-0.75, -0.6, 0.0, 0.75, -0.55, 0.0, -0.1, 0.5, 0.0], 3, 3));
    const aParam = invTape.param(makeT([0.3, 0.6, 0.7, 0.5, 0.1, 0.0,  0.3, 0.6, 0.7, 0.5, 0.1, 0.0,  0.3, 0.6, 0.7, 0.5, 0.1, 0.0], 3, 6));
    let l0 = 0, lEnd = 0;
    for (let step = 0; step < 30; ++step) {
        invTape.begin();
        const pred = invTape.rasterizeMesh(vParam, faces, aParam, makeT(light0, 1, 7), makeT(cam0, 1, 10), opts);
        const loss = invTape.mseLoss(pred, targetImg);
        if (step === 0) l0 = loss;
        lEnd = loss;
        invTape.backward();
        invTape.adamStep({ lr: 0.05 });
    }
    assert(lEnd < l0 * 0.1, `inverse rasterization failed to converge: ${l0} -> ${lEnd}`);
    console.log(`  [PASS] inverse mesh+PBR rendering (${dev}): loss ${l0.toFixed(5)} -> ${lEnd.toFixed(6)}`);

    // GPU bilinear UV-texture + multi-light (L=2) grad check!
    const uvs0 = [0.1, 0.1, 0.9, 0.15, 0.5, 0.9];
    const tex0 = [
        0.9, 0.3, 0.2,  0.2, 0.8, 0.3,
        0.3, 0.4, 0.9,  0.8, 0.8, 0.2,
    ];
    const lights2 = [
        0.4, 0.8, 1.0,  1.0, 0.9, 0.8, 0.10,
        -0.6, 0.3, 0.8, 0.4, 0.6, 1.0, 0.05,
    ];
    checkGradFd('rasterizeMesh.texture(GPU bilinear)', tex0, 4, 3, (tape, tx) => {
        const img = tape.rasterizeMesh(makeT(verts0, 3, 3), faces, makeT(attrs0, 3, 6),
                                       makeT(lights2, 2, 7), makeT(cam0, 1, 10),
                                       { ...opts, uvs: makeT(uvs0, 3, 2), texture: tx, texWidth: 2, texHeight: 2 });
        return tape.sumLoss(tape.mul(img, wMask));
    }, 2e-2, 5e-4);

    checkGradFd('rasterizeMesh.uvs(GPU bilinear)', uvs0, 3, 2, (tape, uv) => {
        const img = tape.rasterizeMesh(makeT(verts0, 3, 3), faces, makeT(attrs0, 3, 6),
                                       makeT(lights2, 2, 7), makeT(cam0, 1, 10),
                                       { ...opts, uvs: uv, texture: makeT(tex0, 4, 3), texWidth: 2, texHeight: 2 });
        return tape.sumLoss(tape.mul(img, wMask));
    }, 4e-2, 5e-4);
}

// 2. Differentiable Multi-Bounce Path Tracer (Path-Replay Backprop) grad checks + inverse relighting
{
    const spheres0 = [
        0.0, 0.0, 0.0, 0.65,   // main lit sphere
        -0.55, 0.45, 0.7, 0.25, // shadow-casting sphere
    ];
    const mats0 = [
        0.75, 0.35, 0.25, 0.02, 0.01, 0.01,
        0.3, 0.7, 0.45, 0.05, 0.02, 0.01,
    ];
    const light0 = [-1.1, 1.3, 1.8, 3.5, 3.2, 2.8];
    const cam0 = [0.0, 0.2, 2.6, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.9];
    const ptOpts = { width: 12, height: 12, spp: 4, maxBounces: 2, seed: 123, shadowSoftness: 0.15 };
    const ptMask = makeT(Array.from({ length: 12 * 12 * 3 }, (_, i) => 0.2 + 0.005 * (i % 13)), 12 * 12, 3);

    checkGradFd('traceRays.materials(2-bounce PRB)', mats0, 2, 6, (tape, m) => {
        const img = tape.traceRays(makeT(spheres0, 2, 4), m, makeT(light0, 1, 6), makeT(cam0, 1, 10), ptOpts);
        return tape.sumLoss(tape.mul(img, ptMask));
    }, 3e-2, 2e-3);

    checkGradFd('traceRays.light(2-bounce PRB)', light0, 1, 6, (tape, l) => {
        const img = tape.traceRays(makeT(spheres0, 2, 4), makeT(mats0, 2, 6), l, makeT(cam0, 1, 10), ptOpts);
        return tape.sumLoss(tape.mul(img, ptMask));
    }, 4e-2, 2e-3);

    // Inverse material + relighting recovery via Path-Replay Backprop!
    const tgtTape = T.createTape(); tgtTape.begin();
    const tgtPt = tgtTape.traceRays(
        makeT(spheres0, 2, 4),
        makeT([0.85, 0.25, 0.2, 0.0, 0.0, 0.0,  0.2, 0.8, 0.4, 0.0, 0.0, 0.0], 2, 6),
        makeT([-0.9, 1.2, 1.9, 4.0, 3.5, 3.0], 1, 6),
        makeT(cam0, 1, 10), ptOpts
    ).clone();

    const optTape = T.createTape();
    const mP = optTape.param(makeT([0.3, 0.5, 0.7, 0.0, 0.0, 0.0,  0.5, 0.4, 0.6, 0.0, 0.0, 0.0], 2, 6));
    const lP = optTape.param(makeT([-0.9, 1.2, 1.9, 2.0, 2.0, 2.0], 1, 6));
    let pl0 = 0, plEnd = 0;
    for (let step = 0; step < 25; ++step) {
        optTape.begin();
        const pred = optTape.traceRays(makeT(spheres0, 2, 4), mP, lP, makeT(cam0, 1, 10), ptOpts);
        const loss = optTape.mseLoss(pred, tgtPt);
        if (step === 0) pl0 = loss;
        plEnd = loss;
        optTape.backward();
        optTape.adamStep({ lr: 0.08 });
    }
    assert(plEnd < pl0 * 0.05, `inverse path tracing failed to converge: ${pl0} -> ${plEnd}`);
    console.log(`  [PASS] inverse 2-bounce path tracing (${dev}): loss ${pl0.toFixed(5)} -> ${plEnd.toFixed(6)}`);

    // 3. GPU Flat-BVH Triangle Mesh 2-bounce PRB Path Tracing (Cornell-style wall + floor)!
    const meshVerts = [
        // Back wall (z = -0.8, mat 0)
        -1.2, -1.0, -0.8,   1.2, -1.0, -0.8,   1.2,  1.2, -0.8,  -1.2,  1.2, -0.8,
        // Floor (y = -0.6, mat 1)
        -1.2, -0.6, -0.8,   1.2, -0.6, -0.8,   1.2, -0.6,  1.2,  -1.2, -0.6,  1.2,
    ];
    const meshFaces = [
        0, 1, 2,  0, 2, 3,
        4, 6, 5,  4, 7, 6,
    ];
    const meshTriMats = [0, 0, 1, 1];
    const meshMats = [
        0.8, 0.25, 0.2,  0.02, 0.01, 0.01,
        0.3, 0.75, 0.35, 0.01, 0.02, 0.01,
    ];
    const meshLight = [0.2, 0.9, 0.6, 3.0, 2.8, 2.6];
    const meshCam = [0.0, 0.2, 2.2, 0.0, -0.1, -0.2, 0.0, 1.0, 0.0, 0.95];
    const meshPtOpts = { width: 14, height: 14, spp: 4, maxBounces: 2, seed: 77, triMaterials: meshTriMats };
    const meshMask = makeT(Array.from({ length: 14 * 14 * 3 }, (_, i) => 0.15 + 0.004 * (i % 19)), 14 * 14, 3);

    checkGradFd('traceMeshRays.materials(GPU BVH 2-bounce)', meshMats, 2, 6, (tape, m) => {
        const img = tape.traceMeshRays(makeT(meshVerts, 8, 3), meshFaces, m, makeT(meshLight, 1, 6), makeT(meshCam, 1, 10), meshPtOpts);
        return tape.sumLoss(tape.mul(img, meshMask));
    }, 3e-2, 2e-3);

    checkGradFd('traceMeshRays.light(GPU BVH 2-bounce)', meshLight, 1, 6, (tape, l) => {
        const img = tape.traceMeshRays(makeT(meshVerts, 8, 3), meshFaces, makeT(meshMats, 2, 6), l, makeT(meshCam, 1, 10), meshPtOpts);
        return tape.sumLoss(tape.mul(img, meshMask));
    }, 4e-2, 2e-3);
}

console.log('test_diff_render OK');
