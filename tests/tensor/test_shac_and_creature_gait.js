// Test: SHAC Differentiable Physics RL (`bro.prob.createShacTrainer`) +
// Live Procedural Creature Gait Optimization (`creature.optimizeGait`)

// ---------------------------------------------------------------------------
// 1. SHAC over live Box3D rigid-body physics (contact + friction + witness ball)
// ---------------------------------------------------------------------------
{
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    world.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.35 });

    // Controlled dynamic box on the ground + uncontrolled witness ball falling from y = 5
    const box = world.addBox({
        half: [0.3, 0.3, 0.3],
        position: [0.0, 0.30, 0.0],
        mass: 1.0,
        friction: 0.35,
    });
    const witness = world.addSphere({ radius: 0.25, position: [4.0, 5.0, 0.0], mass: 1.0 });
    // Put box in sliding contact so Box3D sliding-friction analytical gradient is active
    world.applyImpulse(box, [0.5, 0.0, 0.0]);
    world.step(1 / 60, 2);
    const witnessBefore = Array.from(world.pose(witness));
    const boxBefore = Array.from(world.pose(box));

    // Reward: drive box smoothly to x = 1.4 with low control effort
    const shac = bro.prob.createShacTrainer(
        world,
        [box],
        (x, u) => {
            const dx = x[0] - 1.4;
            const vz = x[9];
            return -(dx * dx * 4.0 + 0.1 * vz * vz + 0.002 * (u[0] * u[0] + u[1] * u[1] + u[2] * u[2]));
        },
        {
            horizon: 18,
            dt: 1 / 60,
            substeps: 2,
            controlMode: 'force',
            actionScale: 24.0,
            hiddenSize: 24,
            actorLr: 0.02,
            criticLr: 0.01,
            seed: 7,
        }
    );

    const tr = shac.train(45);
    assert(tr.finalReward > tr.initialReward + 2.0,
        `SHAC failed to improve reward: ${tr.initialReward.toFixed(3)} -> ${tr.finalReward.toFixed(3)}`);

    // Non-destructive guarantee: both box and uncontrolled witness ball untouched!
    const witnessAfter = Array.from(world.pose(witness));
    const boxAfter = Array.from(world.pose(box));
    assert(Math.hypot(witnessAfter[0] - witnessBefore[0], witnessAfter[1] - witnessBefore[1], witnessAfter[2] - witnessBefore[2]) < 1e-6,
        `SHAC mutated uncontrolled witness ball: y ${witnessBefore[1]} -> ${witnessAfter[1]}`);
    assert(Math.hypot(boxAfter[0] - boxBefore[0], boxAfter[1] - boxBefore[1], boxAfter[2] - boxBefore[2]) < 1e-6,
        'SHAC mutated controlled box pose');

    const evRoll = shac.evalRollout(36);
    const finalX = evRoll.finalState[0];
    assert(finalX > 0.85, `SHAC trained policy failed to drive box toward x=1.4 (reached x=${finalX.toFixed(3)})`);
    const act0 = shac.act();
    assert(act0.length === 3 && act0[0] > 0.5, `expected positive +X force from trained actor, got ${act0[0]}`);
    console.log(
        `PASS SHAC (jitReward=${shac.usedJitReward}): reward ${tr.initialReward.toFixed(2)}->${tr.finalReward.toFixed(2)}, ` +
        `rollout x=${finalX.toFixed(2)} (target 1.40), witnessUntouched=true`
    );
}

// ---------------------------------------------------------------------------
// 2. Live CreatureRig Gait Optimization (`creature.optimizeGait`)
// ---------------------------------------------------------------------------
{
    const cv = document.createElement('canvas');
    cv.width = 64; cv.height = 64;
    const sc = cv.getContext('scene');
    if (!sc) missingGpuContext('scene');

    // Build a simple quadruped skeleton (root + 4 two-segment legs)
    const bones = [
        { name: 'root', at: [0, 0.70, 0], parent: -1 },
        { name: 'fl_hip',  at: [ 0.25, 0.65,  0.40], parent: 0 },
        { name: 'fl_knee', at: [ 0.25, 0.34,  0.44], parent: 1 },
        { name: 'fl_foot', at: [ 0.25, 0.04,  0.40], parent: 2 },
        { name: 'fr_hip',  at: [-0.25, 0.65,  0.40], parent: 0 },
        { name: 'fr_knee', at: [-0.25, 0.34,  0.44], parent: 4 },
        { name: 'fr_foot', at: [-0.25, 0.04,  0.40], parent: 5 },
        { name: 'bl_hip',  at: [ 0.25, 0.65, -0.40], parent: 0 },
        { name: 'bl_knee', at: [ 0.25, 0.34, -0.44], parent: 7 },
        { name: 'bl_foot', at: [ 0.25, 0.04, -0.40], parent: 8 },
        { name: 'br_hip',  at: [-0.25, 0.65, -0.40], parent: 0 },
        { name: 'br_knee', at: [-0.25, 0.34, -0.44], parent: 10 },
        { name: 'br_foot', at: [-0.25, 0.04, -0.40], parent: 11 },
    ];
    const mesh = bro.mesh.box(0.5, 0.3, 0.8);
    const vCount = mesh.positions.length / 3;
    const boneIndices = new Uint32Array(vCount * 4);
    const boneWeights = new Float32Array(vCount * 4);
    for (let i = 0; i < vCount; ++i) boneWeights[i * 4] = 1.0;
    const ibm = new Float32Array(bones.length * 16);
    for (let b = 0; b < bones.length; ++b) {
        ibm[b * 16 + 0] = 1; ibm[b * 16 + 5] = 1; ibm[b * 16 + 10] = 1; ibm[b * 16 + 15] = 1;
        ibm[b * 16 + 12] = -bones[b].at[0];
        ibm[b * 16 + 13] = -bones[b].at[1];
        ibm[b * 16 + 14] = -bones[b].at[2];
    }
    const skin = new SkinData({ boneCount: bones.length, boneIndices, boneWeights, inverseBindMatrices: ibm });

    // Start with a deliberately strained gait (huge stride, excessive bob, low duty)
    const creature = sc.createCreature({
        positions: mesh.positions,
        normals: mesh.normals,
        indices: mesh.indices,
        skin,
        bones,
        legs: [
            { bones: ['fl_hip', 'fl_knee', 'fl_foot'] },
            { bones: ['fr_hip', 'fr_knee', 'fr_foot'] },
            { bones: ['bl_hip', 'bl_knee', 'bl_foot'] },
            { bones: ['br_hip', 'br_knee', 'br_foot'] },
        ],
        gaits: [
            {
                name: 'trot',
                speed: 2.0,
                duty: 0.30,
                lift: 0.03,
                bob: 0.16,
                stride: [2.2, 0.8],
                phases: [0.0, 0.5, 0.5, 0.0],
            },
        ],
        step: 'manual',
    });

    const opt = creature.optimizeGait({ gaitIndex: 0, targetSpeed: 2.0, steps: 28, simSteps: 40, lr: 0.14 });
    assert(opt.finalCost < opt.initialCost * 0.5,
        `Creature gait optimization did not reduce strain enough: ${opt.initialCost.toFixed(4)} -> ${opt.finalCost.toFixed(4)}`);
    console.log(
        `PASS Creature.optimizeGait: cost ${opt.initialCost.toFixed(4)}->${opt.finalCost.toFixed(4)}, ` +
        `stretch ${opt.metricsBefore.meanStretch.toFixed(3)}->${opt.metricsAfter.meanStretch.toFixed(3)}, ` +
        `dip ${opt.metricsBefore.meanDip.toFixed(3)}->${opt.metricsAfter.meanDip.toFixed(3)}`
    );
}
