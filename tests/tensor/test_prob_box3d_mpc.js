// Analytical Contact-Aware Box3D Receding-Horizon MPC (`bro.prob.createMpcFromWorld`):
//   1. Frictional sliding box on a static Box3D floor (friction=0.45): closed-loop
//      receding-horizon MPC with bounded forces steers the box onto target [1.2, -0.7]
//      using exact Box3D sliding-friction KKT Jacobians + JIT-compiled cost Hessians.
//   2. Articulated revolute-hinged Box3D arm: bounded torque control (`controlMode: 'torque'`)
//      swings and brakes the hinged body to a target orientation using exact joint KKT Jacobians.

const D = bro.dynamics;

// ---- 1. Sliding Box on Frictional Floor under Bounded Force MPC -------------
{
    const world = D.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    // Static floor with top surface at y = 0
    world.addBox({ half: [10, 0.5, 10], position: [0, -0.5, 0], mass: 0, friction: 0.45 });
    // Dynamic 1x1x1 box resting on the floor (center at y = 0.5)
    const box = world.addBox({ half: [0.5, 0.5, 0.5], position: [0, 0.5, 0], mass: 1, friction: 0.45 });

    // Settle box cleanly onto the floor, then give it a small initial sliding velocity
    // so it is in the active Coulomb sliding regime (static sticking has exact zero local d(v)/d(F)).
    for (let i = 0; i < 10; ++i) world.step(1 / 60, 4);
    world.setVelocity(box, [0.5, 0, -0.3], [0, 0, 0]);

    function stageCost(x, u) {
        let ex = x[0] - 1.2;
        let ez = x[2] + 0.7;
        let vx = x[7], vz = x[9];
        return 4.0 * (ex * ex + ez * ez) + 0.4 * (vx * vx + vz * vz) + 0.002 * (u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    }
    function termCost(x) {
        let ex = x[0] - 1.2;
        let ez = x[2] + 0.7;
        let vx = x[7], vz = x[9];
        return 40.0 * (ex * ex + ez * ez) + 4.0 * (vx * vx + vz * vz);
    }

    const mpc = bro.prob.createMpcFromWorld(world, [box], stageCost, termCost, {
        horizon: 14,
        dt: 1 / 30,
        substeps: 4,
        controlMode: 'force',
        uMin: [-25, 0, -25],
        uMax: [25, 0, 25],
        maxIters: 10,
    });
    assert(mpc.usedAnalyticalBox3d === true, 'must use analytical Box3D Jacobians');
    assert(mpc.usedJitCosts === true, 'cost functions must JIT-compile via bro.ad');

    // Verify .solve() is non-destructive on live world state
    const pBefore = world.pose(box);
    const probe = mpc.solve();
    const pAfter = world.pose(box);
    assert(Math.abs(pBefore[0] - pAfter[0]) < 1e-5 && Math.abs(pBefore[2] - pAfter[2]) < 1e-5,
           'WorldMpc.solve() must restore live world state');
    assert(probe.activeContacts > 0, `expected active floor contacts during MPC rollout, got ${probe.activeContacts}`);
    assert(typeof probe.converged === 'boolean' && probe.finalCost <= probe.initialCost,
           `solve() result: converged=${probe.converged}, cost ${probe.initialCost} -> ${probe.finalCost}`);

    // solve() steps the whole world: a body it does not control (here falling, with a force
    // applied for the next step) must come back as it was, force included.
    {
        const ball = world.addBox({ half: [0.2, 0.2, 0.2], position: [5, 4, 5], mass: 1 });
        const twinWorld = D.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
        const twinBall = twinWorld.addBox({ half: [0.2, 0.2, 0.2], position: [5, 4, 5], mass: 1 });
        world.applyForce(ball, [60, 0, 0]);
        twinWorld.applyForce(twinBall, [60, 0, 0]);
        mpc.solve({ maxIters: 3 });
        const pb = world.pose(ball);
        assert(Math.abs(pb[1] - 4) < 1e-6, `solve() moved a body it does not control: y=${pb[1]}`);
        world.step(1 / 30, 4);
        twinWorld.step(1 / 30, 4);
        const a = world.pose(ball), b = twinWorld.pose(twinBall);
        assert(Math.abs(a[0] - b[0]) < 1e-6 && Math.abs(a[1] - b[1]) < 1e-6 && a[0] > 5 + 1e-4,
               `after solve() the next step must match a world that never ran it: [${a[0]}, ${a[1]}] vs [${b[0]}, ${b[1]}]`);
        world.removeBody(ball);
    }

    // Run 30 closed-loop MPC steps on the REAL Box3D world!
    let maxForce = 0;
    for (let step = 0; step < 30; ++step) {
        const sol = mpc.solve({ maxIters: 6 });
        const f = sol.action;
        maxForce = Math.max(maxForce, Math.abs(f[0]), Math.abs(f[2]));
        assert(f[0] >= -25 - 1e-6 && f[0] <= 25 + 1e-6 && Math.abs(f[1]) < 1e-6 && f[2] >= -25 - 1e-6 && f[2] <= 25 + 1e-6,
               `MPC force violated bounds: [${f[0]}, ${f[1]}, ${f[2]}]`);
        world.applyForce(box, [f[0], f[1], f[2]]);
        world.step(1 / 30, 4);
    }

    const pEnd = world.pose(box);
    const dist = Math.hypot(pEnd[0] - 1.2, pEnd[2] + 0.7);
    assert(dist < 0.15, `Box3D sliding MPC failed to reach target [1.2, -0.7]: got [${pEnd[0].toFixed(3)}, ${pEnd[2].toFixed(3)}] (dist=${dist.toFixed(3)})`);
    console.log(`  [PASS] Analytical Box3D Frictional Sliding MPC: pos=[${pEnd[0].toFixed(3)}, ${pEnd[2].toFixed(3)}] (target [1.20, -0.70]), contacts=${probe.activeContacts}, max|F|=${maxForce.toFixed(1)} <= 25.0`);
}

// ---- 2. Articulated Revolute-Hinged Pendulum Arm under Torque MPC -----------
{
    const world = D.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    const anchor = world.addBox({ half: [0.1, 0.1, 0.1], position: [0, 2.0, 0], mass: 0 });
    // Pendulum arm hanging horizontally along +X from pivot at [0, 2, 0]
    const arm = world.addBox({ half: [0.5, 0.08, 0.08], position: [0.5, 2.0, 0], mass: 1 });
    world.addJoint({
        kind: 'hinge',
        a: anchor,
        b: arm,
        anchor: [0, 2.0, 0],
        axis: [0, 0, 1],
    });

    // Goal: lift & hold arm center above pivot height (y -> 2.45, x -> 0.22) with bounded z-torque
    function stageCost(x, u) {
        let ex = x[0] - 0.0;
        let ey = x[1] - 2.5;
        let wz = x[12];
        return 6.0 * (ex * ex + ey * ey) + 0.3 * wz * wz + 0.002 * u[2] * u[2];
    }
    function termCost(x) {
        let ex = x[0] - 0.0;
        let ey = x[1] - 2.5;
        let wz = x[12];
        return 50.0 * (ex * ex + ey * ey) + 3.0 * wz * wz;
    }

    const mpc = bro.prob.createMpcFromWorld(world, [arm], stageCost, termCost, {
        horizon: 16,
        dt: 1 / 30,
        substeps: 4,
        controlMode: 'torque',
        uMin: [0, 0, -18],
        uMax: [0, 0, 18],
        maxIters: 10,
    });

    const p0 = world.pose(arm);
    const initDist = Math.hypot(p0[0] - 0.0, p0[1] - 2.5);
    let sawJoints = 0;
    for (let step = 0; step < 30; ++step) {
        const sol = mpc.solve({ maxIters: 6 });
        sawJoints = Math.max(sawJoints, sol.activeJoints);
        const tau = sol.action;
        assert(tau[2] >= -18 - 1e-6 && tau[2] <= 18 + 1e-6, `torque out of bounds: ${tau[2]}`);
        world.applyTorque(arm, [tau[0], tau[1], tau[2]]);
        world.step(1 / 30, 4);
    }
    const p1 = world.pose(arm);
    const finDist = Math.hypot(p1[0] - 0.0, p1[1] - 2.5);
    assert(sawJoints > 0, 'expected active revolute joint in Box3D MPC');
    assert(finDist < initDist * 0.35, `Hinged arm MPC did not swing upright: dist ${initDist.toFixed(3)} -> ${finDist.toFixed(3)}`);
    console.log(`  [PASS] Analytical Box3D Revolute-Joint Torque MPC: dist ${initDist.toFixed(3)} -> ${finDist.toFixed(3)}, pos=[${p1[0].toFixed(3)}, ${p1[1].toFixed(3)}], joints=${sawJoints}`);
}

console.log('test_prob_box3d_mpc OK');
