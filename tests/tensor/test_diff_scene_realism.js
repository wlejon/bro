// Test: Differentiable Full-Scene Realism (`renderScene` v2 + `tape.fitSplats`)
// 1. Live PBR `albedoMap` inverse texture painting on a live `MeshNode`
// 2. Live `SkinnedMeshNode` `skinPalette` analytical VJP + pose recovery
// 3. Live `GaussianSplatNode` + hybrid Mesh+Splat alpha-over compositing VJP
// 4. Multi-view 3D Gaussian Splat reconstruction (`tape.fitSplats`) with adaptive
//    densification (clone/split) and opacity pruning

const T = bro.tensor;
T.init();
const dev = String(T.defaultDevice()).toLowerCase();

function toDev(arr, r, c) {
    const t = T.createTensor(r, c);
    t.upload(new Float32Array(arr));
    return t;
}

function makeScene() {
    const cv = document.createElement('canvas');
    cv.width = 64; cv.height = 64;
    const sc = cv.getContext('scene');
    if (!sc) missingGpuContext('scene');
    return sc;
}

function relErr(a, b) {
    return Math.abs(a - b) / Math.max(1e-4, Math.abs(a), Math.abs(b));
}

function checkFdParam(label, tape, paramTensor, evalLossFn, indices, h, maxRel) {
    tape.begin();
    evalLossFn(tape);
    tape.backward();
    const grad = tape.gradOf(paramTensor).download();
    const base = new Float32Array(paramTensor.download());
    let worstRel = 0;
    for (const idx of indices) {
        const up = new Float32Array(base); up[idx] += h;
        paramTensor.upload(up);
        tape.begin();
        const lp = evalLossFn(tape);
        const dn = new Float32Array(base); dn[idx] -= h;
        paramTensor.upload(dn);
        tape.begin();
        const lm = evalLossFn(tape);
        paramTensor.upload(base);
        const fd = (lp - lm) / (2 * h);
        const ana = grad[idx];
        assert(Math.abs(fd) > 1e-4 || Math.abs(ana) > 1e-4,
            `${label}[${idx}]: gradient unexpectedly zero (ana=${ana}, fd=${fd})`);
        const r = relErr(ana, fd);
        if (r > worstRel) worstRel = r;
        assert(r < maxRel,
            `${label}[${idx}] FD mismatch: analytical=${ana.toFixed(6)} vs fd=${fd.toFixed(6)} (rel=${(r * 100).toFixed(2)}%)`);
    }
    return worstRel;
}

// ---------------------------------------------------------------------------
// 1. Live PBR `albedoMap` inverse texture painting on a live `MeshNode`
// ---------------------------------------------------------------------------
{
    const s1 = makeScene();
    s1.setCamera({ eye: [0, 0, 2.2], target: [0, 0, 0], up: [0, 1, 0], fov: 50 });
    s1.createLight({ name: 'key', type: 'directional', direction: [0, 0, -1], intensity: 1.4 });

    const quad = s1.createMesh({
        name: 'texQuad',
        positions: new Float32Array([-0.8, -0.8, 0,  0.8, -0.8, 0,  0.8, 0.8, 0,  -0.8, 0.8, 0]),
        normals:   new Float32Array([0, 0, 1,  0, 0, 1,  0, 0, 1,  0, 0, 1]),
        uvs:       new Float32Array([0, 0,  1, 0,  1, 1,  0, 1]),
        indices:   new Uint32Array([0, 1, 2,  0, 2, 3]),
        color:     [1, 1, 1, 1],
        roughness: 0.8,
        emissive:  0.2,
    });

    // Target 4x4 checkerboard texture
    const tw = 4, th = 4;
    const tgtTex = new Uint8Array(tw * th * 4);
    for (let y = 0; y < th; ++y) {
        for (let x = 0; x < tw; ++x) {
            const p = (y * tw + x) * 4;
            const c = ((x + y) & 1) === 0;
            tgtTex[p + 0] = c ? 230 : 30;
            tgtTex[p + 1] = c ? 60  : 200;
            tgtTex[p + 2] = c ? 40  : 230;
            tgtTex[p + 3] = 255;
        }
    }
    quad.setBaseColorTexture({ width: tw, height: th, data: tgtTex });
    const rOpts = { width: 24, height: 24, sigma: 2e-3, gamma: 2e-2 };
    const gtTape = T.createTape(); gtTape.begin();
    const gtImg = toDev(Array.from(gtTape.renderScene(s1, rOpts).download()), 24 * 24, 4);

    // Reset live texture to uniform gray and recover checkerboard via `albedoMap`
    const grayTex = new Uint8Array(tw * th * 4);
    grayTex.fill(128);
    for (let i = 3; i < grayTex.length; i += 4) grayTex[i] = 255;
    quad.setBaseColorTexture({ width: tw, height: th, data: grayTex });

    const opt = T.createTape();
    const { albedoMap } = opt.bindSceneNode(quad, ['albedoMap']);
    // Central-difference gradient check on albedoMap texels
    const albedoFdRel = checkFdParam('albedoMap', opt, albedoMap,
        (tp) => tp.mseLoss(tp.renderScene(s1, rOpts), gtImg), [0, 1, 15, 30], 2e-3, 0.03);
    const fit = opt.fitGrad((tp) => tp.mseLoss(tp.renderScene(s1, rOpts), gtImg), { steps: 90, lr: 0.08 });
    assert(fit.initialLoss > 1e-3 && fit.finalLoss < fit.initialLoss * 0.05,
        `albedoMap inverse paint failed: ${fit.initialLoss.toFixed(5)} -> ${fit.finalLoss.toFixed(5)}`);
    const learnedTex = albedoMap.download();
    assert(learnedTex[0] > 0.7 && learnedTex[3] < 0.35,
        `albedoMap texels did not converge: [${learnedTex[0].toFixed(2)}, ${learnedTex[3].toFixed(2)}]`);
}

// ---------------------------------------------------------------------------
// 2. Live `SkinnedMeshNode` `skinPalette` VJP + pose recovery
// ---------------------------------------------------------------------------
{
    const s2 = makeScene();
    s2.setCamera({ eye: [0, 0, 2.8], target: [0, 0, 0], up: [0, 1, 0], fov: 50 });
    s2.createLight({ name: 'k2', type: 'directional', direction: [0, 0, -1], intensity: 1.3 });

    const skin = new SkinData({
        boneCount: 2,
        boneIndices: new Uint32Array([0,0,0,0,  1,0,0,0,  1,0,0,0,  0,0,0,0]),
        boneWeights: new Float32Array([1,0,0,0, 1,0,0,0, 1,0,0,0, 1,0,0,0]),
        inverseBindMatrices: new Float32Array([
            1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1,
            1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1,
        ]),
    });
    const sm = s2.createSkinnedMesh({
        name: 'arm',
        positions: new Float32Array([-0.5, -0.5, 0,  0.5, -0.5, 0,  0.5, 0.5, 0,  -0.5, 0.5, 0]),
        normals:   new Float32Array([0, 0, 1,  0, 0, 1,  0, 0, 1,  0, 0, 1]),
        indices:   new Uint32Array([0, 1, 2,  0, 2, 3]),
        color:     [0.25, 0.75, 0.9, 1],
        skin,
    });
    assert(sm.skinReady === true, 'SkinnedMeshNode must be skinReady');

    // Target pose: bone 1 shifted +0.35 in X
    const tgtPal = new Float32Array([
        1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1,
        1,0,0,0, 0,1,0,0, 0,0,1,0, 0.35,0,0,1,
    ]);
    sm.setSkinningMatrices(tgtPal);
    const rOpts = { width: 24, height: 24, sigma: 8e-3, gamma: 5e-2 };
    const gtTp = T.createTape(); gtTp.begin();
    const gtImg = toDev(Array.from(gtTp.renderScene(s2, rOpts).download()), 24 * 24, 4);

    // Start at identity palette and recover bone 1 translation via renderScene VJP
    const idPal = new Float32Array([
        1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1,
        1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1,
    ]);
    sm.setSkinningMatrices(idPal);
    const opt = T.createTape();
    const { skinPalette } = opt.bindSceneNode(sm, ['skinPalette']);
    // Central-difference gradient check on bone-1 translation X & scale X entries
    const skinFdRel = checkFdParam('skinPalette', opt, skinPalette,
        (tp) => tp.mseLoss(tp.renderScene(s2, rOpts), gtImg), [16 + 0, 16 + 12], 3e-3, 0.05);
    const fit = opt.fitGrad((tp) => tp.mseLoss(tp.renderScene(s2, rOpts), gtImg), { steps: 60, lr: 0.04 });
    const palOut = skinPalette.download();
    // Deformed X coordinate of bone-1 vertex at bind (0.5, 0, 0) must match target 0.5 + 0.35 = 0.85
    const deformedX = palOut[16 + 0] * 0.5 + palOut[16 + 12];
    assert(fit.initialLoss > 1e-4 && fit.finalLoss < fit.initialLoss * 0.05 && Math.abs(deformedX - 0.85) < 0.04,
        `SkinnedMesh pose recovery failed: loss ${fit.initialLoss.toFixed(5)}->${fit.finalLoss.toFixed(5)}, deformedX=${deformedX.toFixed(3)} (target 0.850)`);
}

// ---------------------------------------------------------------------------
// 3. Live `GaussianSplatNode` + Hybrid Mesh+Splat Compositing VJP
// ---------------------------------------------------------------------------
{
    const s3 = makeScene();
    s3.setCamera({ eye: [0, 0, 3.0], target: [0, 0, 0], up: [0, 1, 0], fov: 50 });
    s3.createLight({ name: 'k3', type: 'directional', direction: [0, 0, -1], intensity: 1.2 });

    const bgQuad = s3.createMesh({
        name: 'bg',
        positions: new Float32Array([-1.5, -1.5, -0.5,  1.5, -1.5, -0.5,  1.5, 1.5, -0.5,  -1.5, 1.5, -0.5]),
        normals:   new Float32Array([0, 0, 1,  0, 0, 1,  0, 0, 1,  0, 0, 1]),
        indices:   new Uint32Array([0, 1, 2,  0, 2, 3]),
        color:     [0.1, 0.2, 0.5, 1],
    });

    const sn = s3.createGaussianSplat({
        name: 'cloud',
        cloud: {
            positions: new Float32Array([0.0, 0.0, 0.2]),
            scales:    new Float32Array([0.25, 0.25, 0.25]),
            rotations: new Float32Array([0, 0, 0, 1]),
            opacities: new Float32Array([0.85]),
            sh:        new Float32Array([1.2, -1.2, -1.2]),
            shDegree:  0,
        },
    });

    const tp = T.createTape();
    const { splats } = tp.bindSceneNode(sn, ['splats']);
    const { albedo } = tp.bindSceneNode(bgQuad, ['albedo']);
    // Spatially asymmetric target image so splat x/y position gradients are non-zero (not translation-invariant)
    const asymArr = new Float32Array(24 * 24 * 4);
    for (let y = 0; y < 24; ++y) {
        for (let x = 0; x < 24; ++x) {
            const p = (y * 24 + x) * 4;
            asymArr[p + 0] = x / 23;
            asymArr[p + 1] = y / 23;
            asymArr[p + 2] = 0.25;
            asymArr[p + 3] = 1.0;
        }
    }
    const asymTgt = toDev(asymArr, 24 * 24, 4);
    // Central-difference gradient check on hybrid Mesh+Splat compositing (splat pos, opacity, color & bg albedo)
    const splatFdRel = checkFdParam('hybridSplat', tp, splats,
        (t) => t.mseLoss(t.renderScene(s3, { width: 24, height: 24, zRef: 4.5 }), asymTgt), [0, 3, 12, 13], 2e-3, 0.05);
    const bgFdRel = checkFdParam('hybridBgAlbedo', tp, albedo,
        (t) => t.mseLoss(t.renderScene(s3, { width: 24, height: 24, zRef: 4.5 }), asymTgt), [0, 1, 2], 2e-3, 0.03);
    assert(splatFdRel < 0.05 && bgFdRel < 0.03, `hybrid FD err too large: splat=${splatFdRel}, bg=${bgFdRel}`);
}

// ---------------------------------------------------------------------------
// 3b. Hierarchical parent-child transform chain FD gradient verification
// ---------------------------------------------------------------------------
{
    const sH = makeScene();
    sH.setCamera({ eye: [0, 0, 3.0], target: [0, 0, 0], up: [0, 1, 0], fov: 50 });
    sH.createLight({ name: 'kh', type: 'directional', direction: [0, 0, -1], intensity: 1.3 });
    const parent = sH.createNode({ name: 'parent', position: [0.1, -0.05, 0] });
    const child = sH.createMesh({
        name: 'childQuad',
        position: [-0.2, 0.1, 0],
        positions: new Float32Array([-0.35, -0.35, 0,  0.35, -0.35, 0,  0.35, 0.35, 0,  -0.35, 0.35, 0]),
        normals:   new Float32Array([0, 0, 1,  0, 0, 1,  0, 0, 1,  0, 0, 1]),
        indices:   new Uint32Array([0, 1, 2,  0, 2, 3]),
        color:     [0.85, 0.35, 0.25, 1],
    });
    parent.addChild(child);
    const rOpts = { width: 24, height: 24, sigma: 8e-3, gamma: 5e-2 };
    const tgtArr = new Float32Array(24 * 24 * 4);
    for (let y = 0; y < 24; ++y) {
        for (let x = 0; x < 24; ++x) {
            const p = (y * 24 + x) * 4;
            tgtArr[p + 0] = x / 23;
            tgtArr[p + 1] = y / 23;
            tgtArr[p + 2] = 0.2;
            tgtArr[p + 3] = 1.0;
        }
    }
    const tgtImg = toDev(tgtArr, 24 * 24, 4);

    const tp = T.createTape();
    const { position: parentPos } = tp.bindSceneNode(parent, ['position']);
    const { position: childPos } = tp.bindSceneNode(child, ['position']);
    const pRel = checkFdParam('hierarchyParentPos', tp, parentPos,
        (t) => t.mseLoss(t.renderScene(sH, rOpts), tgtImg), [0, 1], 3e-3, 0.05);
    const cRel = checkFdParam('hierarchyChildPos', tp, childPos,
        (t) => t.mseLoss(t.renderScene(sH, rOpts), tgtImg), [0, 1], 3e-3, 0.05);
    assert(pRel < 0.05 && cRel < 0.05, `hierarchy FD err: parent=${pRel}, child=${cRel}`);
}

// ---------------------------------------------------------------------------
// 4. Multi-View 3D Gaussian Splat Reconstruction (`tape.fitSplats`) + Densify/Prune
// ---------------------------------------------------------------------------
{
    const gtRows = new Float32Array([
        -0.35, 0.0, 0.0, 0.92,  0.16, 0.16, 0.16, 0,  0, 0, 0, 1,  0.95, 0.2, 0.15, 0,
         0.35, 0.0, 0.0, 0.92,  0.16, 0.16, 0.16, 0,  0, 0, 0, 1,  0.15, 0.85, 0.95, 0,
    ]);
    const gtT = toDev(gtRows, 2, 16);
    const cams = [
        { eye: [0.0, 0.0, 2.5], target: [0, 0, 0], up: [0, 1, 0], fov: 50, background: [0, 0, 0, 1] },
        { eye: [1.4, 0.4, 2.1], target: [0, 0, 0], up: [0, 1, 0], fov: 50, background: [0, 0, 0, 1] },
        { eye: [-1.4, -0.3, 2.1], target: [0, 0, 0], up: [0, 1, 0], fov: 50, background: [0, 0, 0, 1] },
    ];
    const views = cams.map((camera) => {
        const gtTp = T.createTape(); gtTp.begin();
        const tgt = toDev(Array.from(gtTp.splatRender(gtT, camera, 24, 24).download()), 24 * 24, 4);
        return { camera, target: tgt, width: 24, height: 24 };
    });

    const initRows = new Float32Array([
        0.0, 0.0, 0.0, 0.75,  0.32, 0.25, 0.25, 0,  0, 0, 0, 1,  0.5, 0.5, 0.5, 0,
        0.8, 0.8, 0.0, 0.01,  0.10, 0.10, 0.10, 0,  0, 0, 0, 1,  0.5, 0.5, 0.5, 0,
    ]);
    const optTp = T.createTape();
    const fit = optTp.fitSplats(views, toDev(initRows, 2, 16), {
        steps: 90,
        lr: 0.05,
        densifyInterval: 20,
        densifyUntil: 65,
        gradThresh: 1e-4,
        splitScale: 0.18,
        minOpacity: 0.03,
        maxSplats: 32,
    });
    assert(fit.finalLoss < fit.initialLoss * 0.15,
        `fitSplats multi-view reconstruction failed: ${fit.initialLoss.toFixed(5)} -> ${fit.finalLoss.toFixed(5)}`);
    assert(fit.pruned >= 1 && (fit.cloned + fit.split) >= 1,
        `expected adaptive prune & densify: pruned=${fit.pruned}, cloned=${fit.cloned}, split=${fit.split}`);
    assert(fit.gpuResident === (dev !== 'cpu'),
        `expected fit.gpuResident=${dev !== 'cpu'}, got ${fit.gpuResident}`);
    assert(fit.hostSyncs <= 4,
        `expected GPU-resident fitSplats to sync only on densify steps (<=4), got ${fit.hostSyncs}`);
    console.log(
        `PASS test_diff_scene_realism (${dev}): albedoMap+skinPalette+hybridSplat+hierarchy FD verified, ` +
        `fitSplats gpuResident=${fit.gpuResident} hostSyncs=${fit.hostSyncs} loss ${fit.initialLoss.toFixed(5)}->${fit.finalLoss.toFixed(5)} ` +
        `(count ${fit.initialCount}->${fit.finalCount}, split=${fit.split}, cloned=${fit.cloned}, pruned=${fit.pruned})`
    );
}
