// Test: Differentiable Hierarchical Skeleton Forward Kinematics (`tape.skeletonFk`)
// 1. Exact analytical reverse-mode VJP vs central finite differences (true relative error < 2e-3)
//    across a 4-bone articulated kinematic chain for:
//      - Euler XYZ joint rotations (B, 3) against both bonePos and boneQuat losses
//      - Delta-quaternion joint rotations (B, 4)
//      - Rest bone offsets `restLocalPos` (B, 3) and `rootPos` (1, 3)
// 2. End-to-end Inverse Kinematics + Differentiable GPU Dual-Quaternion Skinning (`tape.skinMesh`)
//    + Differentiable SoftRas Rendering (`tape.rasterizeMesh`) optimizing hierarchical joint angles
//    from rendered pixels alone + live `pushToNode` skinning matrix dispatch!

const T = bro.tensor;
T.init();
const dev = String(T.defaultDevice()).toLowerCase();

function toDev(arr, r, c) {
    const t = T.createTensor(r, c);
    t.upload(new Float32Array(arr));
    return t;
}

function checkFd(label, initArr, rows, cols, buildLoss, tol = 2e-3, eps = 1e-3) {
    const tape = T.createTape();
    const p = tape.param(toDev(initArr, rows, cols));
    tape.begin();
    buildLoss(tape, p);
    tape.backward();
    const g = Array.from(tape.gradOf(p).download());

    const fd = new Array(initArr.length).fill(0);
    for (let i = 0; i < initArr.length; ++i) {
        const up = initArr.slice(); up[i] += eps;
        const um = initArr.slice(); um[i] -= eps;
        const tp = T.createTape(); tp.begin();
        const lp = buildLoss(tp, toDev(up, rows, cols));
        const tm = T.createTape(); tm.begin();
        const lm = buildLoss(tm, toDev(um, rows, cols));
        fd[i] = (lp - lm) / (2 * eps);
    }
    let scale = 0;
    for (let i = 0; i < initArr.length; ++i) scale = Math.max(scale, Math.abs(fd[i]), Math.abs(g[i]));
    let maxRel = 0;
    for (let i = 0; i < initArr.length; ++i) {
        if (Math.max(Math.abs(fd[i]), Math.abs(g[i])) > scale * 1e-2) {
            const r = Math.abs(g[i] - fd[i]) / Math.max(Math.abs(g[i]), Math.abs(fd[i]), 1e-6);
            if (r > maxRel) maxRel = r;
        }
    }
    assert(maxRel < tol, `${label}: VJP relErr=${maxRel.toExponential(2)} >= ${tol}`);
    return maxRel;
}

// 4-bone kinematic arm: 0=root -> 1=upperArm -> 2=forearm -> 3=hand
const parents = [-1, 0, 1, 2];
const restPosArr = [
    0.0, -0.6, 0.0,
    0.0,  0.4, 0.0,
    0.0,  0.4, 0.0,
    0.0,  0.3, 0.0,
];
const restQuatArr = [
    0, 0, 0, 1,
    0, 0, 0, 1,
    0, 0, 0, 1,
    0, 0, 0, 1,
];
const anglesInit = [
    0.10, -0.15, 0.25,
   -0.20,  0.12, 0.35,
    0.18, -0.22, -0.30,
    0.05,  0.10, -0.12,
];
const deltaQuatInit = [
    0.10, -0.05, 0.15, 0.98,
   -0.12,  0.08, 0.20, 0.96,
    0.08, -0.14, -0.15, 0.97,
    0.04,  0.06, -0.08, 0.99,
];
const rootInit = [0.05, -0.02, 0.03];

const targetPos = toDev([
    0.1, -0.5, 0.0,
    0.2, -0.1, 0.1,
    0.4,  0.2, 0.2,
    0.6,  0.5, 0.1,
], 4, 3);
const targetQuat = toDev([
    0.1, 0.0, 0.2, 0.97468,
    0.0, 0.2, 0.1, 0.97468,
    0.2, 0.1, 0.0, 0.97468,
   -0.1, 0.1, 0.2, 0.96954,
], 4, 4);

const restPosT = toDev(restPosArr, 4, 3);
const restQuatT = toDev(restQuatArr, 4, 4);
const anglesT = toDev(anglesInit, 4, 3);

// ---------------------------------------------------------------------------
// 1. Exact analytical VJP vs central finite differences
// ---------------------------------------------------------------------------
const relAngPos = checkFd('fk.euler->pos', anglesInit, 4, 3, (tp, p) => {
    const fk = tp.skeletonFk(parents, restPosT, restQuatT, p);
    return tp.mseLoss(fk.bonePos, targetPos);
});
const relAngQuat = checkFd('fk.euler->quat', anglesInit, 4, 3, (tp, p) => {
    const fk = tp.skeletonFk(parents, restPosT, restQuatT, p);
    return tp.mseLoss(fk.boneQuat, targetQuat);
});
const relQuatPos = checkFd('fk.quat->pos', deltaQuatInit, 4, 4, (tp, p) => {
    const fk = tp.skeletonFk(parents, restPosT, restQuatT, p);
    return tp.mseLoss(fk.bonePos, targetPos);
});
const relRp = checkFd('fk.restPos->pos', restPosArr, 4, 3, (tp, p) => {
    const fk = tp.skeletonFk(parents, p, restQuatT, anglesT);
    return tp.mseLoss(fk.bonePos, targetPos);
});
const relRoot = checkFd('fk.rootPos->pos', rootInit, 1, 3, (tp, p) => {
    const fk = tp.skeletonFk(parents, restPosT, restQuatT, anglesT, { rootPos: p });
    return tp.mseLoss(fk.bonePos, targetPos);
});

// ---------------------------------------------------------------------------
// 2. End-to-End Inverse Kinematics through GPU DQS Skinning + SoftRas Pixels
// ---------------------------------------------------------------------------
const restVerts = [];
const indices = [];
const jIdx = [];
const jW = [];
const pbrArr = [];
const rings = 6;
const segs = 6;
const bindY = [-0.6, -0.2, 0.2, 0.5];
const bindPosT = toDev([
    0.0, bindY[0], 0.0,
    0.0, bindY[1], 0.0,
    0.0, bindY[2], 0.0,
    0.0, bindY[3], 0.0,
], 4, 3);

for (let r = 0; r <= rings; ++r) {
    const t = r / rings;
    const y = -0.6 + t * 1.1;
    const rad = 0.14 - 0.03 * t;
    const bFloat = t * 3.0;
    const b0 = Math.min(3, Math.floor(bFloat));
    const b1 = Math.min(3, b0 + 1);
    const frac = bFloat - b0;
    for (let s = 0; s < segs; ++s) {
        const phi = (s / segs) * Math.PI * 2;
        restVerts.push(Math.cos(phi) * rad, y, Math.sin(phi) * rad);
        jIdx.push(b0, b1, 0, 0);
        jW.push(1.0 - frac, frac, 0.0, 0.0);
        pbrArr.push(0.85, 0.35 + 0.3 * t, 0.20, 0.45, 0.05, 0.15);
    }
}
for (let r = 0; r < rings; ++r) {
    for (let s = 0; s < segs; ++s) {
        const s1 = (s + 1) % segs;
        const a = r * segs + s, b = r * segs + s1;
        const c = (r + 1) * segs + s, d = (r + 1) * segs + s1;
        indices.push(a, c, b, b, c, d);
    }
}
const V = restVerts.length / 3;
const restVertsT = toDev(restVerts, V, 3);
const jIdxT = toDev(jIdx, V, 4);
const jWT = toDev(jW, V, 4);
const pbrT = toDev(pbrArr, V, 6);
const lightT = toDev([0.6, 1.0, 1.8, 1.2, 1.2, 1.2, 0.3], 1, 7);
const camT = toDev([0.0, 0.0, 2.4, 0.0, 0.0, 0.0, 0, 1, 0, 45], 1, 10);
const renderOpts = { width: 28, height: 28, sigma: 4e-3, gamma: 4e-3 };

const trueAngles = toDev([
    0.0, 0.0, 0.20,
    0.0, 0.0, 0.40,
    0.0, 0.0, 0.30,
    0.0, 0.0, 0.0,
], 4, 3);

function renderFromAngles(tape, angTensor) {
    const fk = tape.skeletonFk(parents, restPosT, restQuatT, angTensor);
    const skinned = tape.skinMesh(restVertsT, fk.bonePos, fk.boneQuat, jIdxT, jWT, {
        mode: 'dqs',
        bindPositions: bindPosT,
    });
    return tape.rasterizeMesh(skinned, indices, pbrT, lightT, camT, renderOpts);
}

const gtTape = T.createTape();
gtTape.begin();
const targetImg = toDev(Array.from(renderFromAngles(gtTape, trueAngles).download()), 28 * 28, 4);

const optTape = T.createTape();
const jointParam = optTape.param(toDev(new Array(12).fill(0.0), 4, 3));
const fit = optTape.fitGrad((tp) => {
    const img = renderFromAngles(tp, jointParam);
    return tp.mseLoss(img, targetImg);
}, { steps: 50, lr: 0.05, optimizer: 'adam' });

assert(fit.finalLoss < fit.initialLoss * 0.25,
    'FK+DQS+SoftRas IK did not converge: ' + fit.initialLoss + ' -> ' + fit.finalLoss);

// Verify live pushToNode integration against a mock SkinnedMeshNode receiver
let pushedLen = 0;
const mockNode = {
    setSkinningMatrices(mats) {
        pushedLen = mats.length;
        return mats.length / 16;
    }
};
const pushTape = T.createTape();
pushTape.begin();
pushTape.skeletonFk(parents, restPosT, restQuatT, jointParam, { pushToNode: mockNode });
assert(pushedLen === 4 * 16, 'pushToNode should push 4x16 floats, got ' + pushedLen);

console.log(
    'PASS test_diff_skeleton_fk: dev=' + dev +
    ', relErr(angPos=' + relAngPos.toExponential(2) +
    ', angQuat=' + relAngQuat.toExponential(2) +
    ', quatPos=' + relQuatPos.toExponential(2) +
    ', rp=' + relRp.toExponential(2) +
    ', root=' + relRoot.toExponential(2) + ')' +
    ', ikLoss=' + fit.initialLoss.toFixed(5) + '->' + fit.finalLoss.toFixed(5) +
    ', pushedMats=' + (pushedLen / 16)
);
