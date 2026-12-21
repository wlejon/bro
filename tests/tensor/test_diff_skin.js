// GPU Differentiable Skeletal Skinning (`tape.skinMesh` LBS & DQS) + End-to-End
// Box3D -> GPU DQS Skinning -> GPU SoftRas PBR Rendering Verification:
//   1. True relative-error FD checks on `mode: 'lbs'` across restVerts, bonePos,
//      boneQuat, and jointWeights on the active GPU backend.
//   2. True relative-error FD checks on `mode: 'dqs'` with large 120-deg twist &
//      antipodal quaternion sign flip across all 4 differentiable inputs.
//   3. End-to-end physics-to-pixels optimization: live Box3D hinged 2-bone arm ->
//      GPU DQS skinning -> GPU SoftRas+PBR mesh rasterizer -> pixel MSE loss ->
//      gradients flow backward through pixels -> DQS -> Box3D KKT -> arm torque!

const T = bro.tensor;
const D = bro.dynamics;
T.init();
const dev = String(T.defaultDevice()).toLowerCase();

function makeT(arr, rows, cols) {
    const t = T.createTensor(rows, cols);
    t.upload(new Float32Array(arr));
    return t;
}

function checkSkinFd(name, initArr, rows, cols, buildLoss, tol = 2e-3, eps = 2e-3) {
    const tape = T.createTape();
    const p = tape.param(makeT(initArr, rows, cols));
    tape.begin();
    buildLoss(tape, p);
    tape.backward();
    const g = Array.from(tape.gradOf(p).download());

    const fd = new Array(initArr.length).fill(0);
    for (let i = 0; i < initArr.length; ++i) {
        const up = initArr.slice(); up[i] += eps;
        const um = initArr.slice(); um[i] -= eps;
        const tp = T.createTape(); tp.begin();
        const lp = buildLoss(tp, makeT(up, rows, cols));
        const tm = T.createTape(); tm.begin();
        const lm = buildLoss(tm, makeT(um, rows, cols));
        fd[i] = (lp - lm) / (2 * eps);
    }
    let scale = 0;
    for (let i = 0; i < initArr.length; ++i) scale = Math.max(scale, Math.abs(g[i]), Math.abs(fd[i]));
    assert(scale > 1e-6, `${name}: degenerate zero gradient`);
    let maxRel = 0;
    for (let i = 0; i < initArr.length; ++i) {
        const rel = Math.abs(g[i] - fd[i]) / scale;
        if (rel > maxRel) maxRel = rel;
        assert(rel <= tol, `${name}[${i}] grad=${g[i].toFixed(5)} fd=${fd[i].toFixed(5)} rel=${rel.toFixed(4)}`);
    }
    console.log(`  [PASS] ${name} (${dev}): maxRelErr=${maxRel.toExponential(2)}`);
}

// 2-bone skinned bar (6 vertices, 2 bones with bind positions)
const restArr = [
    -0.5, -0.1, 0.0,   0.0, -0.1, 0.0,   0.5, -0.1, 0.0,
    -0.5,  0.1, 0.0,   0.0,  0.1, 0.0,   0.5,  0.1, 0.0,
];
const bindArr = [-0.25, 0.0, 0.0,   0.25, 0.0, 0.0];
const bPosArr = [-0.20, 0.05, 0.1,  0.35, 0.18, -0.05];
// Bone 0 rotated ~35 deg about Z; Bone 1 rotated ~115 deg with negated antipodal sign for DQS check!
const bQuatArr = [
    0.05, 0.10, 0.30, 0.947,
    -0.15, -0.25, -0.78, -0.553,
];
const jIdxArr = [
    0, 1, 0, 0,   0, 1, 0, 0,   0, 1, 0, 0,
    0, 1, 0, 0,   0, 1, 0, 0,   0, 1, 0, 0,
];
const jWArr = [
    0.9, 0.1, 0, 0,   0.5, 0.5, 0, 0,   0.15, 0.85, 0, 0,
    0.85, 0.15, 0, 0, 0.45, 0.55, 0, 0, 0.1, 0.9, 0, 0,
];
const targetVerts = makeT(restArr.map((v, i) => v * 1.1 + 0.07 * Math.sin(i)), 6, 3);

// ---- 1. LBS & DQS FD Gradient Checks ----------------------------------------
for (const mode of ['lbs', 'dqs']) {
    const opts = { mode, bindPositions: makeT(bindArr, 2, 3) };
    checkSkinFd(`skinMesh(${mode}).restVerts`, restArr, 6, 3, (tp, p) =>
        tp.mseLoss(tp.skinMesh(p, makeT(bPosArr, 2, 3), makeT(bQuatArr, 2, 4), makeT(jIdxArr, 6, 4), makeT(jWArr, 6, 4), opts), targetVerts));
    checkSkinFd(`skinMesh(${mode}).bonePos`, bPosArr, 2, 3, (tp, p) =>
        tp.mseLoss(tp.skinMesh(makeT(restArr, 6, 3), p, makeT(bQuatArr, 2, 4), makeT(jIdxArr, 6, 4), makeT(jWArr, 6, 4), opts), targetVerts));
    checkSkinFd(`skinMesh(${mode}).boneQuat`, bQuatArr, 2, 4, (tp, p) =>
        tp.mseLoss(tp.skinMesh(makeT(restArr, 6, 3), makeT(bPosArr, 2, 3), p, makeT(jIdxArr, 6, 4), makeT(jWArr, 6, 4), opts), targetVerts));
    checkSkinFd(`skinMesh(${mode}).jointWeights`, jWArr, 6, 4, (tp, p) =>
        tp.mseLoss(tp.skinMesh(makeT(restArr, 6, 3), makeT(bPosArr, 2, 3), makeT(bQuatArr, 2, 4), makeT(jIdxArr, 6, 4), p, opts), targetVerts));
}

// ---- 2. End-to-End: Box3D Hinged Arm -> GPU DQS Skinning -> GPU Rasterizer --
{
    const world = D.createWorld({ gravity: [0, -2.0, 0], workers: 1 });
    const anchor = world.addBox({ half: [0.1, 0.1, 0.1], position: [0, 0, 0], mass: 0 });
    const bone = world.addBox({ half: [0.4, 0.1, 0.1], position: [0.4, 0, 0], mass: 1 });
    world.addJoint({ kind: 'hinge', a: anchor, b: bone, anchor: [0, 0, 0], axis: [0, 0, 1] });

    // Quad mesh skinned to the hinged bone
    const quadRest = makeT([
        0.0, -0.18, 0.0,   0.85, -0.18, 0.0,   0.85, 0.18, 0.0,   0.0, 0.18, 0.0,
    ], 4, 3);
    const quadIdx = [0, 1, 2, 0, 2, 3];
    const quadJIdx = makeT([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0], 4, 4);
    const quadJW = makeT([1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0], 4, 4);
    const bindP = makeT([0.4, 0.0, 0.0], 1, 3);
    const pbr = makeT([
        0.9, 0.35, 0.2, 0.4, 0.1, 0.15,
        0.9, 0.35, 0.2, 0.4, 0.1, 0.15,
        0.9, 0.35, 0.2, 0.4, 0.1, 0.15,
        0.9, 0.35, 0.2, 0.4, 0.1, 0.15,
    ], 4, 6);
    const light = makeT([0.3, 0.6, 1.0, 1.2, 1.2, 1.2, 0.3], 1, 7);
    const cam = makeT([0.4, 0.1, 2.2, 0.4, 0.1, 0.0, 0, 1, 0, 45], 1, 10);
    const renderOpts = { width: 24, height: 24, sigma: 2e-3, gamma: 2e-3 };

    function renderWithTorque(tp, torqueT) {
        const dyn = tp.stepDynamics(world, [bone], {
            steps: 10, dt: 1 / 60, substeps: 4, torques: torqueT, restoreAfter: true,
        });
        const skinned = tp.skinMesh(quadRest, dyn.positions, dyn.quaternions, quadJIdx, quadJW, {
            mode: 'dqs', bindPositions: bindP,
        });
        return tp.rasterizeMesh(skinned, quadIdx, pbr, light, cam, renderOpts);
    }

    // Generate target image rendered with torque = +3.5 Nm
    const refTp = T.createTape(); refTp.begin();
    const tgtImg = makeT(Array.from(renderWithTorque(refTp, makeT([0, 0, 3.5], 1, 3)).download()), 24 * 24, 4);

    // Optimize torque starting from 0.0 solely from PIXEL MSE through rasterizer -> DQS -> Box3D!
    const optTp = T.createTape();
    const tauP = optTp.param(makeT([0, 0, 0.0], 1, 3));
    const fit = optTp.fitGrad((tp) => {
        const img = renderWithTorque(tp, tauP);
        return tp.mseLoss(img, tgtImg);
    }, { steps: 30, lr: 0.25, optimizer: 'adam' });

    const tauFin = tauP.download();
    assert(fit.finalLoss < fit.initialLoss * 0.2,
           `End-to-end physics->DQS->pixels fit failed: ${fit.initialLoss.toFixed(5)} -> ${fit.finalLoss.toFixed(5)}`);
    console.log(`  [PASS] End-to-End Box3D -> GPU DQS Skinning -> GPU Rasterizer (${dev}): pixel loss ${fit.initialLoss.toFixed(5)} -> ${fit.finalLoss.toFixed(5)}, tauZ=${tauFin[2].toFixed(2)} (true 3.50)`);
}

console.log('test_diff_skin OK');
