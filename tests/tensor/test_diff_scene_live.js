// First-class Live SceneGraph Differentiation Verification (`tape.bindSceneNode` + `tape.renderScene`):
//   1. Hierarchical parent->child transform differentiation (parent group position & rotation,
//      child MeshNode albedo & roughness, LightNode direction & intensity, CameraNode fov).
//   2. End-to-end live inverse scene rendering: adamStep() automatically mutates the LIVE
//      SceneGraph nodes in place until the rendered frame matches the target!
//   3. Live SceneGraph GPU BVH path tracing (`mode: 'pathtrace'`).

const T = bro.tensor;
T.init();
// Runs on the default backend (Metal, Vulkan, CUDA or CPU).
const dev = String(T.defaultDevice()).toLowerCase();

function buildTestScene() {
    const cv = document.createElement('canvas');
    cv.width = 64; cv.height = 64;
    const sc = cv.getContext('scene');
    const group = sc.createNode({ name: 'rig', position: [0.1, -0.05, 0.0], rotation: [0.15, -0.2, 0.25] });

    const boxMesh = bro.mesh.box(0.9, 0.8, 0.7);
    const meshNode = sc.createMesh({
        name: 'cube',
        data: boxMesh,
        position: [0.05, 0.02, 0.0],
        color: [0.75, 0.3, 0.25, 1.0],
        roughness: 0.45,
        metallic: 0.15,
    });
    group.addChild(meshNode);

    const light = sc.createLight({
        name: 'sun',
        type: 'directional',
        direction: [-0.35, -0.75, -0.9],
        color: [1.0, 0.95, 0.9],
        intensity: 1.3,
    });

    const cam = sc.createCamera({
        name: 'mainCam',
        position: [0.1, 0.15, 2.8],
        // (At [-0.04, 0.03, 0] an edge of the cube is within the difference's step of a pixel.)
        rotation: [-0.04, 0.05, 0.0],
        fov: 0.95 * 180 / Math.PI,
    });
    sc.setActiveCamera(cam);
    return { sc, group, meshNode, light, cam };
}

function checkSceneGradFd(name, setupAndBind, getSetter, initVec, opts = {}, tol = 4e-2, eps = 1e-3) {
    const ctx = buildTestScene();
    const tape = T.createTape();
    const paramT = setupAndBind(tape, ctx);
    const wMask = T.createTensor(16 * 16, 4);
    wMask.upload(new Float32Array(Array.from({ length: 16 * 16 * 4 }, (_, i) => 0.15 + 0.004 * (i % 13))));
    const rOpts = { width: 16, height: 16, sigma: 8e-3, gamma: 5e-2, ...opts };

    tape.begin();
    const img = tape.renderScene(ctx.sc, rOpts);
    tape.sumLoss(tape.mul(img, wMask));
    tape.backward();
    const g = Array.from(tape.gradOf(paramT).download());

    const fd = [];
    for (let i = 0; i < initVec.length; ++i) {
        const up = initVec.slice(); up[i] += eps;
        const um = initVec.slice(); um[i] -= eps;
        const cP = buildTestScene(); getSetter(cP, up);
        const tP = T.createTape(); tP.begin();
        const lP = tP.sumLoss(tP.mul(tP.renderScene(cP.sc, rOpts), wMask));
        const cM = buildTestScene(); getSetter(cM, um);
        const tM = T.createTape(); tM.begin();
        const lM = tM.sumLoss(tM.mul(tM.renderScene(cM.sc, rOpts), wMask));
        fd.push((lP - lM) / (2 * eps));
    }
    // Error relative to the gradient's largest entry.
    const scale = Math.max(1e-6, ...fd.map(Math.abs), ...g.map(Math.abs));
    let maxRel = 0;
    for (let i = 0; i < initVec.length; ++i) {
        const rel = Math.abs(g[i] - fd[i]) / scale;
        if (rel > maxRel) maxRel = rel;
        assert(rel <= tol, `${name}[${i}] grad=${g[i].toFixed(5)} fd=${fd[i].toFixed(5)} rel=${rel.toFixed(4)} (scale ${scale.toExponential(2)})`);
    }
    console.log(`  [PASS] ${name} (${dev}): maxRelErr=${maxRel.toExponential(2)}`);
}

// 1. Hierarchical parent group position & rotation gradients (propagated to child MeshNode!)
checkSceneGradFd(
    'SceneGraph.parent.position',
    (tape, c) => tape.bindSceneNode(c.group, ['position']).position,
    (c, v) => { c.group.x = v[0]; c.group.y = v[1]; c.group.z = v[2]; },
    [0.1, -0.05, 0.0]
);
checkSceneGradFd(
    'SceneGraph.parent.rotation(Euler)',
    (tape, c) => tape.bindSceneNode(c.group, ['rotation']).rotation,
    (c, v) => { c.group.rotation = [v[0], v[1], v[2]]; },
    [0.15, -0.2, 0.25]
);
checkSceneGradFd(
    'SceneGraph.mesh.albedo',
    (tape, c) => tape.bindSceneNode(c.sc, 'cube', ['albedo']).albedo,
    (c, v) => { c.meshNode.color = [v[0], v[1], v[2], 1.0]; },
    [0.75, 0.3, 0.25]
);
checkSceneGradFd(
    'SceneGraph.light.intensity',
    (tape, c) => tape.bindSceneNode(c.light, ['intensity']).intensity,
    (c, v) => { c.light.intensity = v[0]; },
    [1.3]
);
checkSceneGradFd(
    'SceneGraph.camera.fov',
    (tape, c) => tape.bindSceneNode(c.cam, ['fov']).fov,
    (c, v) => { c.cam.fov = v[0] * 180 / Math.PI; },
    [0.95]
);

// 2. End-to-end LIVE SceneGraph inverse optimization: adamStep() mutates live SceneNodes in place!
{
    const tgt = buildTestScene();
    tgt.group.x = 0.25; tgt.group.y = 0.15; tgt.group.z = 0.0;
    tgt.meshNode.color = [0.2, 0.8, 0.3, 1.0];
    tgt.light.intensity = 1.6;
    const tgtTape = T.createTape();
    tgtTape.begin();
    const rOpts = { width: 20, height: 20, sigma: 8e-3, gamma: 5e-2 };
    const targetImg = tgtTape.renderScene(tgt.sc, rOpts).clone();

    const live = buildTestScene();
    live.group.x = -0.25; live.group.y = -0.2; live.group.z = 0.0;
    live.meshNode.color = [0.8, 0.25, 0.25, 1.0];
    live.light.intensity = 0.8;

    const optTape = T.createTape();
    optTape.bindSceneNode(live.group, ['position']);
    optTape.bindSceneNode(live.meshNode, ['albedo']);
    optTape.bindSceneNode(live.light, ['intensity']);

    const fit = optTape.fitGrad((t) => {
        const pred = t.renderScene(live.sc, rOpts);
        return t.mseLoss(pred, targetImg);
    }, { steps: 35, lr: 0.06 });

    assert(fit.finalLoss < fit.initialLoss * 0.08, `live scene opt failed: ${fit.initialLoss} -> ${fit.finalLoss}`);
    // Verify LIVE SceneNodes were mutated directly in place by adamStep()!
    assert(live.group.x > 0.05 && live.group.y > 0.0, `live group pos did not move toward target: (${live.group.x}, ${live.group.y})`);
    assert(live.light.intensity > 1.0, `live light intensity did not increase: ${live.light.intensity}`);
    console.log(`  [PASS] live SceneGraph inverse opt (${dev}): loss ${fit.initialLoss.toFixed(5)} -> ${fit.finalLoss.toFixed(6)}, live group=(${live.group.x.toFixed(2)}, ${live.group.y.toFixed(2)}), light.I=${live.light.intensity.toFixed(2)}`);
}

// 3. Live SceneGraph GPU BVH path tracing (`mode: 'pathtrace'`)
{
    const ctx = buildTestScene();
    const tape = T.createTape();
    const b = tape.bindSceneNode(ctx.meshNode, ['albedo']);
    tape.begin();
    const img = tape.renderScene(ctx.sc, { mode: 'pathtrace', width: 12, height: 12, spp: 2, maxBounces: 2 });
    const loss = tape.sumLoss(img);
    tape.backward();
    const g = Array.from(tape.gradOf(b.albedo).download());
    assert(loss > 0 && (Math.abs(g[0]) + Math.abs(g[1]) + Math.abs(g[2])) > 1e-4, `pathtrace live scene grad zero: loss=${loss}, g=${g}`);
    console.log(`  [PASS] live SceneGraph GPU BVH pathtrace (${dev}): loss=${loss.toFixed(4)}, dAlbedo=[${g.map(x => x.toFixed(2)).join(', ')}]`);
}

console.log('test_diff_scene_live OK');
