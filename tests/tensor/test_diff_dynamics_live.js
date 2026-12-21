// Gradients through live Box3D steps (`tape.stepDynamics`), checked against central finite
// differences of the real simulation, per scenario and per input (applied force, torque,
// initial velocity, spin and position). The loss weighs every output: positions,
// quaternions, velocities and spins.
//
// Each scenario's tolerances are what box3d's step model (box3d/diff.h) reaches against
// the real solver. Free flight, frictionless/sticking/sliding contacts, and rigid joints
// (including soft-constraint Baumgarte bias wrt initial position and warm-start carry across
// multi-step rollouts) match closely. The remaining gap is the turn of a swinging joint's
// lever arm within a step (`d(J)/dq` held fixed at the start of the step, so swinging ball
// and hinge initial positions and out-of-plane ball velocity stay wider/omitted).
// The last section drives a live world to a target with fitGrad.

const T = bro.tensor;
const D = bro.dynamics;
T.init();
const dev = String(T.defaultDevice()).toLowerCase();

function makeT(arr, rows, cols) {
    const t = T.createTensor(rows, cols);
    t.upload(new Float32Array(arr));
    return t;
}

const WP = makeT([0.7, -0.4, 0.5], 1, 3), WV = makeT([0.3, 0.6, -0.2], 1, 3), WA = makeT([0.5, -0.3, 0.4], 1, 3);
// quaternion (1x4) -> 1x3, so it joins the same sum
const WQ = makeT([0.2, 0, 0, -0.5, 0, 0, 0.3, 0, 0, 0.1, 0, 0], 4, 3);
const STEP = { steps: 6, dt: 1 / 60, substeps: 4 };
const KEYS = ['forces', 'torques', 'velocity', 'angular', 'position'];
// Absolute slack per input, in the loss's units, below which a gradient counts as zero.
const FLOOR = { forces: 3e-3, torques: 1e-2, velocity: 1.5e-2, angular: 1e-2, position: 1e-2 };

function run(sc, inputs, withGrad) {
    const { w, b } = sc.build();
    const v = w.velocity(b);
    w.setVelocity(b, inputs.velocity || [v[0], v[1], v[2]], inputs.angular || [v[3], v[4], v[5]]);
    if (inputs.position) {
        const p = Array.from(w.pose(b));
        p[0] = inputs.position[0]; p[1] = inputs.position[1]; p[2] = inputs.position[2];
        w.setPose(b, p);
    }
    const tape = T.createTape();
    const bound = withGrad ? tape.bindDynamicsBody(w, b, ['position', 'velocity', 'angular']) : null;
    const fP = withGrad ? tape.param(makeT(inputs.forces, 1, 3)) : makeT(inputs.forces, 1, 3);
    const tP = withGrad ? tape.param(makeT(inputs.torques, 1, 3)) : makeT(inputs.torques, 1, 3);
    tape.begin();
    const o = tape.stepDynamics(w, [b], Object.assign({ forces: fP, torques: tP }, STEP));
    const loss = tape.sumLoss(tape.add(tape.add(tape.mul(o.positions, WP), tape.mul(o.velocities, WV)),
                                       tape.add(tape.mul(o.angulars, WA), tape.matmul(o.quaternions, WQ))));
    let grads = null;
    if (withGrad) {
        tape.backward();
        const read = (p) => Array.from(tape.gradOf(p).download());
        grads = { forces: read(fP), torques: read(tP), velocity: read(bound.velocity),
                  angular: read(bound.angular), position: read(bound.position) };
    }
    const stats = { contacts: o.activeContacts, sticking: o.stickingContacts, sliding: o.slidingContacts,
                    joints: o.activeJoints, unmodeled: o.unmodeledJoints };
    w.destroy();
    return { loss, grads, stats };
}

function checkScenario(sc) {
    const probe = sc.build();
    const v = probe.w.velocity(probe.b), p = probe.w.pose(probe.b);
    probe.w.destroy();
    const base = { forces: sc.forces, torques: sc.torques, velocity: [v[0], v[1], v[2]],
                   angular: [v[3], v[4], v[5]], position: [p[0], p[1], p[2]] };
    const { grads, stats } = run(sc, base, true);
    sc.expect(stats);
    const eps = 1e-2;
    const report = [];
    for (const key of KEYS) {
        const tol = sc.tol[key];
        if (tol === undefined) continue;
        // Use a small position step on resting/jointed bodies so +eps stays inside the active contact set.
        const stepEps = (key === 'position' && sc.posEps) ? sc.posEps : eps;
        const fd = [];
        for (let i = 0; i < 3; i++) {
            const up = JSON.parse(JSON.stringify(base)), dn = JSON.parse(JSON.stringify(base));
            up[key][i] += stepEps; dn[key][i] -= stepEps;
            fd.push((run(sc, up).loss - run(sc, dn).loss) / (2 * stepEps));
        }
        const g = grads[key];
        const scale = Math.max(...fd.map(Math.abs), ...g.map(Math.abs));
        let worst = 0;
        for (let i = 0; i < 3; i++) {
            const err = Math.abs(g[i] - fd[i]);
            assert(err <= tol * scale + FLOOR[key],
                   `${sc.name}: d/d${key}[${i}] grad=${g[i].toFixed(5)} fd=${fd[i].toFixed(5)} (tol ${tol} of ${scale.toFixed(4)} + ${FLOOR[key]})`);
            worst = Math.max(worst, err / Math.max(scale, 1e-9));
        }
        report.push(scale < FLOOR[key] ? `${key} ~0` : `${key} ${worst.toExponential(1)}`);
    }
    console.log(`  [PASS] ${sc.name} (${dev}): ${report.join(', ')}`);
}

const world = () => D.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
const F = [1.0, 2.0, -1.5], TQ = [0.3, -0.2, 0.25];
const hasJoints = (n) => (s) => assert(s.joints === n * STEP.steps && s.unmodeled === 0 && s.contacts === 0,
                                       `expected ${n} modeled joint(s) a step: ${JSON.stringify(s)}`);

const scenarios = [
    {
        // Anisotropic inertia: Box3D's implicit gyroscopic step is in play.
        name: 'free anisotropic box', forces: F, torques: TQ,
        tol: { forces: 0.01, torques: 0.01, velocity: 0.01, angular: 0.06, position: 0.01 },
        expect: (s) => assert(s.joints === 0 && s.contacts === 0, JSON.stringify(s)),
        build: () => { const w = world();
            const b = w.addBox({ position: [0.2, 3, -0.1], velocity: [1, 2, -0.5], angular: [0.3, -0.4, 0.2], mass: 2,
                                 linearDamping: 0.4, angularDamping: 0.3, half: [0.5, 0.2, 0.1] });
            return { w, b }; },
    },
    {
        name: 'hinge about z', forces: F, torques: TQ,
        tol: { forces: 0.03, torques: 0.03, velocity: 0.03, angular: 0.03 }, expect: hasJoints(1),
        build: () => { const w = world();
            const a = w.addBox({ position: [0, 2, 0], mass: 0, half: [0.1, 0.1, 0.1] });
            const b = w.addBox({ position: [0.6, 2, 0], mass: 1, half: [0.4, 0.1, 0.1] });
            w.addJoint({ kind: 'hinge', a, b, anchor: [0, 2, 0], axis: [0, 0, 1] });
            return { w, b }; },
    },
    {
        name: 'hinge about x', forces: F, torques: TQ,
        tol: { forces: 0.03, torques: 0.01, velocity: 0.03, angular: 0.01 }, expect: hasJoints(1),
        build: () => { const w = world();
            const a = w.addBox({ position: [0, 2, 0], mass: 0, half: [0.1, 0.1, 0.1] });
            const b = w.addBox({ position: [0.6, 2, 0], mass: 1, half: [0.4, 0.1, 0.1] });
            w.addJoint({ kind: 'hinge', a, b, anchor: [0, 2, 0], axis: [1, 0, 0] });
            return { w, b }; },
    },
    {
        // Off-axis starting velocity & initial position: Box3D's ordered soft-solve + warm-start carry.
        name: 'slider along x', forces: F, torques: TQ, posEps: 1e-4,
        tol: { forces: 0.01, torques: 0.01, velocity: 0.01, angular: 0.01, position: 0.01 }, expect: hasJoints(1),
        build: () => { const w = world();
            const a = w.addBox({ position: [0, 2, 0], mass: 0, half: [0.1, 0.1, 0.1] });
            const b = w.addBox({ position: [0.5, 2, 0], mass: 1, half: [0.2, 0.2, 0.2] });
            w.addJoint({ kind: 'slider', a, b, anchor: [0, 2, 0], axis: [1, 0, 0] });
            return { w, b }; },
    },
    {
        // A swinging ball joint: its arm turns within each step, which the model holds fixed.
        name: 'ball joint pendulum', forces: F, torques: TQ,
        tol: { forces: 0.12, torques: 0.04, velocity: 0.3, angular: 0.04 }, expect: hasJoints(1),
        build: () => { const w = world();
            const a = w.addBox({ position: [1, 3, 0.5], mass: 0, half: [0.1, 0.1, 0.1] });
            const b = w.addBox({ position: [1.5, 2.5, 0.5], mass: 1, half: [0.3, 0.1, 0.1] });
            w.addJoint({ kind: 'ball', a, b, anchor: [1, 3, 0.5] });
            return { w, b }; },
    },
    {
        // The static anchor is away from the world origin.
        name: 'distance joint pendulum', forces: F, torques: TQ,
        tol: { forces: 0.04, torques: 0.01, velocity: 0.07, angular: 0.01 }, expect: hasJoints(1),
        build: () => { const w = world();
            const a = w.addBox({ position: [1, 3, 0.5], mass: 0, half: [0.1, 0.1, 0.1] });
            const b = w.addSphere({ position: [1.6, 2.2, 0.5], mass: 1, radius: 0.2 });
            w.addJoint({ kind: 'distance', a, b, anchor: [1, 3, 0.5], anchorB: [1.6, 2.2, 0.5] });
            return { w, b }; },
    },
    {
        name: 'weld to a static body', forces: F, torques: TQ, posEps: 1e-4,
        tol: { forces: 0.05, torques: 0.05, velocity: 0.05, angular: 0.05, position: 0.01 }, expect: hasJoints(1),
        build: () => { const w = world();
            const a = w.addBox({ position: [0, 2, 0], mass: 0, half: [0.1, 0.1, 0.1] });
            const b = w.addBox({ position: [0.5, 2, 0], mass: 1, half: [0.3, 0.1, 0.1] });
            w.addJoint({ a, b, anchor: [0.2, 2, 0] });
            return { w, b }; },
    },
    {
        name: 'box resting on a floor, friction 0.6', forces: [1.0, -3.0, 0.5], torques: [0.1, 0.1, 0.1], posEps: 1e-4,
        tol: { forces: 0.05, torques: 0.05, velocity: 0.05, angular: 0.05, position: 0.05 },
        expect: (s) => assert(s.contacts > 0 && s.sticking > 0 && s.sliding === 0, `expected sticking contact: ${JSON.stringify(s)}`),
        build: () => { const w = world();
            w.addBox({ position: [0, -0.5, 0], mass: 0, friction: 0.6, half: [10, 0.5, 10] });
            const b = w.addBox({ position: [0, 0.5, 0], mass: 1, friction: 0.6, half: [0.5, 0.5, 0.5] });
            for (let k = 0; k < 20; k++) w.step(1 / 60, 4);
            return { w, b }; },
    },
    {
        name: 'box sliding on a floor, friction 0.5', forces: [3.0, -2.0, 1.0], torques: [0.1, 0.1, 0.1], posEps: 1e-4,
        tol: { forces: 0.02, torques: 0.05, velocity: 0.02, angular: 0.05, position: 0.12 },
        expect: (s) => assert(s.contacts > 0 && s.sliding > 0 && s.sticking === 0, `expected sliding contact: ${JSON.stringify(s)}`),
        build: () => { const w = world();
            w.addBox({ position: [0, -0.5, 0], mass: 0, friction: 0.5, half: [10, 0.5, 10] });
            const b = w.addBox({ position: [0, 0.5, 0], velocity: [2, 0, 0], mass: 1, friction: 0.5, half: [0.5, 0.5, 0.5] });
            for (let k = 0; k < 10; k++) w.step(1 / 60, 4);
            return { w, b }; },
    },
    {
        name: 'box resting on a frictionless floor', forces: [2.0, -5.0, 0.5], torques: [0.1, 0.2, 0.1], posEps: 1e-4,
        tol: { forces: 0.01, torques: 0.01, velocity: 0.01, angular: 0.01, position: 0.05 },
        expect: (s) => assert(s.contacts > 0 && s.sticking === 0 && s.sliding === 0, `expected frictionless contact: ${JSON.stringify(s)}`),
        build: () => { const w = world();
            w.addBox({ position: [0, -0.5, 0], mass: 0, friction: 0, half: [10, 0.5, 10] });
            const b = w.addBox({ position: [0, 0.5, 0], mass: 1, friction: 0, half: [0.5, 0.5, 0.5] });
            for (let k = 0; k < 20; k++) w.step(1 / 60, 4);
            return { w, b }; },
    },
];
for (const sc of scenarios) checkScenario(sc);

// A body id that no longer exists is refused, not stepped.
{
    const w = world();
    const b = w.addBox({ position: [0, 1, 0], mass: 1, half: [0.2, 0.2, 0.2] });
    w.removeBody(b);
    const tape = T.createTape();
    tape.begin();
    let threw = false;
    try { tape.stepDynamics(w, [b], STEP); } catch (e) { threw = true; }
    assert(threw, 'stepDynamics should refuse a removed body');
    w.destroy();
}

// Live control: optimise a constant force that steers a box across a floor to a target; the
// world keeps the optimised state.
{
    const w = world();
    w.addBox({ position: [0, -0.5, 0], mass: 0, friction: 0.2, half: [20, 0.5, 20] });
    const box = w.addBox({ position: [0, 1.2, 0], velocity: [0.5, 0.5, 0.0], mass: 1.0, friction: 0.2, half: [0.25, 0.25, 0.25] });

    const targetPos = makeT([2.4, 1.0, -0.8], 1, 3);
    const tape = T.createTape();
    tape.bindDynamicsBody(w, box, ['velocity']);
    const ctrlF = tape.param(makeT([0.0, 0.0, 0.0], 1, 3));

    const fit = tape.fitGrad((t) => {
        w.setPose(box, [0, 1.2, 0, 0, 0, 0, 1]);
        w.setVelocity(box, [0, 0, 0], [0, 0, 0]);
        const out = t.stepDynamics(w, [box], { steps: 25, dt: 1 / 50, substeps: 2, forces: ctrlF });
        return t.mseLoss(out.positions, targetPos);
    }, { steps: 60, lr: 0.25 });

    assert(fit.finalLoss < fit.initialLoss * 0.01, `Box3D live control failed: ${fit.initialLoss} -> ${fit.finalLoss}`);
    const liveVel = Array.from(w.velocity(box));
    assert(liveVel[0] > 1.5 && liveVel[2] < -0.3, `live Box3D body velocity not updated: [${liveVel.join(', ')}]`);
    console.log(`  [PASS] live Box3D control (${dev}): loss ${fit.initialLoss.toFixed(4)} -> ${fit.finalLoss.toFixed(6)}`);
    w.destroy();
}

console.log('test_diff_dynamics_live OK');
