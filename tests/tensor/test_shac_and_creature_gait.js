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

    const before = shac.evalRollout(72);
    const tr = shac.train(45);
    const after = shac.evalRollout(72);
    assert(after.totalReward > before.totalReward + 2.0,
        `SHAC failed to improve its 72-step return: ${before.totalReward.toFixed(3)} -> ${after.totalReward.toFixed(3)}`);

    assert(tr.finalReward >= tr.initialReward && Math.abs(tr.finalReward - after.totalReward) < 1e-9,
        `train() keeps the actor it says it does: ${tr.finalReward} vs ${after.totalReward}`);
    // Whatever the start: the seed chooses the nets' first weights, not whether it learns.
    for (let seed = 1; seed <= 8; ++seed) {
        const s = bro.prob.createShacTrainer(world, [box],
            (x, u) => { const dx = x[0] - 1.4; return -(dx * dx * 4.0 + 0.1 * x[9] * x[9] + 0.002 * (u[0] * u[0] + u[1] * u[1] + u[2] * u[2])); },
            { horizon: 18, dt: 1 / 60, substeps: 2, actionScale: 24.0, hiddenSize: 24, actorLr: 0.02, criticLr: 0.01, seed });
        s.train(90);
        const x = s.evalRollout(72).finalState[0];
        assert(Math.abs(x - 1.4) < 0.35, `SHAC from seed ${seed} did not hold the box near x=1.4 (x=${x.toFixed(3)})`);
    }

    // Non-destructive guarantee: both box and uncontrolled witness ball untouched!
    const witnessAfter = Array.from(world.pose(witness));
    const boxAfter = Array.from(world.pose(box));
    assert(Math.hypot(witnessAfter[0] - witnessBefore[0], witnessAfter[1] - witnessBefore[1], witnessAfter[2] - witnessBefore[2]) < 1e-6,
        `SHAC mutated uncontrolled witness ball: y ${witnessBefore[1]} -> ${witnessAfter[1]}`);
    assert(Math.hypot(boxAfter[0] - boxBefore[0], boxAfter[1] - boxBefore[1], boxAfter[2] - boxBefore[2]) < 1e-6,
        'SHAC mutated controlled box pose');

    // Past its 18-step window: the windows carry on along the trajectory, so the policy learns to stop at the target, not to fly past it.
    const finalX = after.finalState[0];
    assert(Math.abs(finalX - 1.4) < 0.35, `SHAC trained policy did not hold the box near x=1.4 over 72 steps (x=${finalX.toFixed(3)})`);
    const act0 = shac.act();
    assert(act0.length === 3 && act0[0] > 0.5, `expected positive +X force from trained actor, got ${act0[0]}`);

    // 1b. exportPolicy() / loadPolicy() JSON round-trip + atomic validation
    const serialized = JSON.parse(JSON.stringify(shac.exportPolicy()));
    assert(serialized.stateDim === 13 && serialized.controlDim === 3 && serialized.hiddenSize === 24,
        `unexpected exported policy metadata: ${JSON.stringify({ s: serialized.stateDim, c: serialized.controlDim, h: serialized.hiddenSize })}`);
    const shacReloaded = bro.prob.createShacTrainer(
        world,
        [box],
        (x, u) => {
            const dx = x[0] - 1.4;
            const vz = x[9];
            return -(dx * dx * 4.0 + 0.1 * vz * vz + 0.002 * (u[0] * u[0] + u[1] * u[1] + u[2] * u[2]));
        },
        { horizon: 18, dt: 1 / 60, substeps: 2, controlMode: 'force', actionScale: 24.0, hiddenSize: 24, seed: 999 }
    );
    assert(shacReloaded.loadPolicy(serialized) === true, 'loadPolicy must return true');
    const actReloaded = shacReloaded.act();
    for (let i = 0; i < act0.length; ++i) {
        assert(Math.abs(act0[i] - actReloaded[i]) < 1e-10,
            `reloaded policy act[${i}] mismatch: ${act0[i]} vs ${actReloaded[i]}`);
    }
    const evalReloaded = shacReloaded.evalRollout(72);
    assert(Math.abs(evalReloaded.totalReward - after.totalReward) < 1e-8,
        `reloaded policy rollout reward mismatch: ${evalReloaded.totalReward} vs ${after.totalReward}`);

    // Malformed loadPolicy must throw AND leave existing weights untouched
    let badLoadThrew = false;
    try {
        shacReloaded.loadPolicy({ actor: { W1: [1, 2], b1: [], W2: [], b2: [] } });
    } catch (e) { badLoadThrew = true; }
    assert(badLoadThrew, 'malformed loadPolicy must throw');
    const actAfterBad = shacReloaded.act();
    for (let i = 0; i < act0.length; ++i) {
        assert(Math.abs(actAfterBad[i] - act0[i]) < 1e-10, 'failed loadPolicy mutated existing actor weights');
    }

    // 1c. Deterministic seed reproducibility
    const makeDet = () => bro.prob.createShacTrainer(
        world,
        [box],
        (x, u) => -(x[0] * x[0] + 0.01 * u[0] * u[0]),
        { horizon: 8, dt: 1 / 60, substeps: 2, hiddenSize: 12, seed: 1337 }
    );
    const d1 = makeDet(), d2 = makeDet();
    const r1 = d1.train(5), r2 = d2.train(5);
    assert(Math.abs(r1.finalReward - r2.finalReward) < 1e-12,
        `SHAC seed determinism mismatch: ${r1.finalReward} vs ${r2.finalReward}`);

    // 1d. Exception in rewardFn must restore live Box3D world cleanly (both trainStep & evalRollout)
    let callCount = 0;
    const throwingShac = bro.prob.createShacTrainer(
        world,
        [box],
        (x, u, t) => {
            ++callCount;
            if (t >= 3) throw new Error('synthetic reward boom');
            return -(x[0] * x[0]);
        },
        { horizon: 10, dt: 1 / 60, substeps: 2, hiddenSize: 8, seed: 5 }
    );
    let trainThrew = false, evalThrew = false;
    try { throwingShac.trainStep(); } catch (e) { trainThrew = true; }
    try { throwingShac.evalRollout(10); } catch (e) { evalThrew = true; }
    assert(trainThrew && evalThrew, `expected reward exception in trainStep (${trainThrew}) and evalRollout (${evalThrew})`);
    const witnessAfterThrow = Array.from(world.pose(witness));
    const boxAfterThrow = Array.from(world.pose(box));
    assert(Math.hypot(witnessAfterThrow[0] - witnessBefore[0], witnessAfterThrow[1] - witnessBefore[1], witnessAfterThrow[2] - witnessBefore[2]) < 1e-6,
        'reward exception leaked mutation onto witness body');
    assert(Math.hypot(boxAfterThrow[0] - boxBefore[0], boxAfterThrow[1] - boxBefore[1], boxAfterThrow[2] - boxBefore[2]) < 1e-6,
        'reward exception leaked mutation onto controlled box');

    // 1e. Coupled 2-body jointed SHAC control
    const w2 = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    w2.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.3 });
    const bA = w2.addBox({ half: [0.25, 0.25, 0.25], position: [-0.5, 0.25, 0], mass: 1.0, friction: 0.3 });
    const bB = w2.addBox({ half: [0.25, 0.25, 0.25], position: [0.5, 0.25, 0], mass: 1.0, friction: 0.3 });
    w2.addJoint({ kind: 'distance', a: bA, b: bB, anchor: [-0.5, 0.25, 0], anchorB: [0.5, 0.25, 0], length: 1.0 });
    const bABefore = Array.from(w2.pose(bA));
    const shac2 = bro.prob.createShacTrainer(
        w2,
        [bA, bB],
        (x, u) => {
            const cx = 0.5 * (x[0] + x[13]) - 0.9;
            return -(cx * cx * 4.0 + 0.002 * (u[0] * u[0] + u[3] * u[3]));
        },
        { horizon: 12, dt: 1 / 60, substeps: 2, controlMode: 'force', actionScale: 20.0, hiddenSize: 24, actorLr: 0.02, seed: 11 }
    );
    assert(shac2.stateDim === 26 && shac2.controlDim === 6, `unexpected 2-body dims: ${shac2.stateDim}/${shac2.controlDim}`);
    const b2Before = shac2.evalRollout(24);
    shac2.train(25);
    const b2After = shac2.evalRollout(24);
    assert(b2After.totalReward > b2Before.totalReward + 1.0,
        `2-body jointed SHAC failed to improve: ${b2Before.totalReward.toFixed(3)} -> ${b2After.totalReward.toFixed(3)}`);
    const bAAfter = Array.from(w2.pose(bA));
    assert(Math.hypot(bAAfter[0] - bABefore[0], bAAfter[1] - bABefore[1], bAAfter[2] - bABefore[2]) < 1e-6,
        '2-body SHAC mutated live world');

    console.log(
        `PASS SHAC (jitReward=${shac.usedJitReward}): return ${before.totalReward.toFixed(2)}->${after.totalReward.toFixed(2)}, ` +
        `rollout x=${finalX.toFixed(2)} (target 1.40), policyRoundTrip=ok, exceptionSafe=ok, 2body=${b2Before.totalReward.toFixed(2)}->${b2After.totalReward.toFixed(2)}`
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

    // The trial rollouts pose the creature's own node; with apply: false nothing of it may change.
    creature.place(0.5, -0.25, 0.3);
    creature.step(1 / 30);
    const nodeBefore = Array.from(creature.node.position), footBefore = Array.from(creature.boneWorld('fl_foot'));
    const dry = creature.optimizeGait({ gaitIndex: 0, targetSpeed: 2.0, steps: 3, simSteps: 20, apply: false });
    assert(dry.applied === false, 'optimizeGait({apply: false}) applied its parameters');
    const nodeAfter = Array.from(creature.node.position), footAfter = Array.from(creature.boneWorld('fl_foot'));
    assert(nodeAfter.every((v, i) => Math.abs(v - nodeBefore[i]) < 1e-6) && footAfter.every((v, i) => Math.abs(v - footBefore[i]) < 1e-5),
        `optimizeGait moved the live creature: node ${nodeBefore} -> ${nodeAfter}, foot ${footBefore} -> ${footAfter}`);
    // The baseline is the gait as given, not a copy brought inside the search's bounds (lift 0.03 is in them, duty 0.30 too).
    assert(Math.abs(dry.initialParams.strideA - 2.2) < 1e-6 && Math.abs(dry.initialParams.duty - 0.3) < 1e-6, 'initialParams are the gait as given');

    const opt = creature.optimizeGait({ gaitIndex: 0, targetSpeed: 2.0, steps: 28, simSteps: 40, lr: 0.14 });
    assert(opt.applied === true, 'optimizeGait improved the gait but did not apply it');
    assert(opt.finalCost < opt.initialCost * 0.5,
        `Creature gait optimization did not reduce strain enough: ${opt.initialCost.toFixed(4)} -> ${opt.finalCost.toFixed(4)}`);

    // 2b. Rough/sloped Ground terrain optimization
    const ground = new bro.creature.Ground();
    const gCols = 32, gRows = 32;
    const heights = new Float32Array(gCols * gRows);
    for (let r = 0; r < gRows; ++r) {
        for (let c = 0; c < gCols; ++c) {
            heights[r * gCols + c] = 0.08 * Math.sin(c * 0.45) + 0.04 * (r / gRows);
        }
    }
    ground.set('hills', -4.0, -4.0, 0.25, gCols, gRows, heights);
    const hillCreature = sc.createCreature({
        positions: mesh.positions,
        normals: mesh.normals,
        indices: mesh.indices,
        skin,
        bones,
        ground,
        legs: [
            { bones: ['fl_hip', 'fl_knee', 'fl_foot'] },
            { bones: ['fr_hip', 'fr_knee', 'fr_foot'] },
            { bones: ['bl_hip', 'bl_knee', 'bl_foot'] },
            { bones: ['br_hip', 'br_knee', 'br_foot'] },
        ],
        gaits: [
            {
                name: 'trot',
                speed: 1.8,
                duty: 0.30,
                lift: 0.03,
                bob: 0.15,
                stride: [2.1, 0.7],
                phases: [0.0, 0.5, 0.5, 0.0],
            },
        ],
        step: 'manual',
    });
    const hillOpt = hillCreature.optimizeGait({ gaitIndex: 0, targetSpeed: 1.8, steps: 24, simSteps: 35, lr: 0.14 });
    assert(hillOpt.applied === true && hillOpt.finalCost < hillOpt.initialCost * 0.6,
        `Rough-ground gait optimization failed: ${hillOpt.initialCost.toFixed(4)} -> ${hillOpt.finalCost.toFixed(4)}`);

    console.log(
        `PASS Creature.optimizeGait: flat=${opt.initialCost.toFixed(4)}->${opt.finalCost.toFixed(4)}, ` +
        `roughGround=${hillOpt.initialCost.toFixed(4)}->${hillOpt.finalCost.toFixed(4)}, ` +
        `stretch ${opt.metricsBefore.meanStretch.toFixed(3)}->${opt.metricsAfter.meanStretch.toFixed(3)}`
    );
}
