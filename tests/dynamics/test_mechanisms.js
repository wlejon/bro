// bro.dynamics mechanical joints & compound bodies:
//   - addCompound: multi-box rigid cluster with combined mass and inertia
//   - hinge: limits, motor, and clamped implicit spring servo (torque cap under overload)
//   - slider (prismatic): limits, spring servo, and force cap under load
//   - wheel: suspension spring/limits and motorized rolling wheel
//   - distance: cable/winch/spring tension & limits
//   - filter: disables collision between linked bodies without changing layers
//   - applyForce / applyTorque / jointState

function near(a, b, eps, msg) {
    assert(Math.abs(a - b) <= eps, msg + ' (got ' + a + ', want ' + b + ')');
}

// --- addCompound + applyTorque --------------------------------------------------
{
    const w = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
    const c = w.addCompound({
        position: [0, 2, 0],
        parts: [
            { center: [-1, 0, 0], half: [0.5, 0.25, 0.25], mass: 12 },
            { center: [1, 0, 0], half: [0.5, 0.25, 0.25], mass: 18 },
        ],
    });
    near(w.mass(c), 30, 1e-2, 'compound mass sums part masses');
    w.applyTorque(c, [0, 300, 0]);
    w.step(1 / 60, 4);
    const vel = w.velocity(c);
    assert(vel[4] > 0.05, 'applyTorque spins compound body about Y (wy=' + vel[4] + ')');
    w.destroy();
    console.log('PASS compound + applyTorque');
}

// --- hinge clamped servo + limits ----------------------------------------------
{
    const w = bro.dynamics.createWorld();
    const base = w.addBox({ position: [0, 5, 0], half: [0.5, 0.5, 0.5], mass: 0 });
    const arm = w.addBox({ position: [1, 5, 0], half: [1, 0.1, 0.1], mass: 20 });
    // Torque needed to hold 20 kg at 1 m horizontally against g=9.81 is ~196.2 N*m.
    // A servo capped at 400 N*m holds near target 0.3 rad; capped at 40 N*m yields/droops!
    const hStrong = w.addJoint({
        kind: 'hinge', a: base, b: arm, anchor: [0, 5, 0], axis: [0, 0, 1],
        lower: -1.2, upper: 1.2, target: 0.3, hertz: 12, damping: 1.0, maxSpring: 600,
    });
    for (let i = 0; i < 60; i++) w.step(1 / 60, 4);
    const st1 = w.jointState(hStrong);
    near(st1.position, 0.3, 0.06, 'clamped hinge servo reaches target when within torque budget');

    // Now drop torque limit below static gravity torque (196 N*m) -> arm must yield downward.
    w.setJointTarget(hStrong, 0.3, 12, 1.0, 40, true);
    for (let i = 0; i < 60; i++) w.step(1 / 60, 4);
    const st2 = w.jointState(hStrong);
    assert(st2.position < -0.5, 'overloaded clamped hinge servo yields under gravity (angle=' + st2.position.toFixed(3) + ')');
    assert(st2.position >= -1.28, 'and respects lower angle limit');

    // A cap of 0 is no cap: the servo lifts the arm back to its target.
    w.setJointTarget(hStrong, 0.3, 12, 1.0, 0, true);
    for (let i = 0; i < 120; i++) w.step(1 / 60, 4);
    near(w.jointState(hStrong).position, 0.3, 0.06, 'hinge servo retargeted with no cap holds its target');
    w.destroy();
    console.log('PASS hinge clamped servo + limits');
}

// --- hinge servo made without a cap ---------------------------------------------
{
    const w = bro.dynamics.createWorld();
    const base = w.addBox({ position: [0, 5, 0], half: [0.5, 0.5, 0.5], mass: 0 });
    const arm = w.addBox({ position: [1, 5, 0], half: [1, 0.1, 0.1], mass: 20 });
    const h = w.addJoint({
        kind: 'hinge', a: base, b: arm, anchor: [0, 5, 0], axis: [0, 0, 1],
        lower: -1.2, upper: 1.2, target: 0.3, hertz: 12, damping: 1.0,
    });
    for (let i = 0; i < 60; i++) w.step(1 / 60, 4);
    near(w.jointState(h).position, 0.3, 0.06, 'hinge servo made without maxSpring holds its target');
    w.destroy();
    console.log('PASS hinge uncapped servo');
}

// --- ball joint servo: a turn in a's frame, capped ------------------------------
{
    const w = bro.dynamics.createWorld();
    // a turned a quarter about y, so its z is the world's x.
    const s45 = Math.SQRT1_2;
    const base = w.addBox({ position: [0, 5, 0], rotation: [0, s45, 0, s45], half: [0.3, 0.3, 0.3], mass: 0 });
    const arm = w.addBox({ position: [0, 4, 0], half: [0.1, 1, 0.1], mass: 20 });
    const ball = w.addJoint({ kind: 'ball', a: base, b: arm, anchor: [0, 5, 0] });
    // 0.5 rad about a's z (the world's x): the arm's middle swings to z = -sin 0.5. Holding it
    // there takes 20 kg * g * sin 0.5 ~ 94 N m.
    const turn = [0, 0, Math.sin(0.25), Math.cos(0.25)];
    w.setJointRotation(ball, turn, 12, 1, 600);
    for (let i = 0; i < 90; i++) w.step(1 / 60, 4);
    const p = w.pose(arm);
    near(p[2], -Math.sin(0.5), 0.06, 'ball servo turns its arm about the parent\'s own axis');
    near(p[1], 5 - Math.cos(0.5), 0.06, 'and holds it there');
    near(p[0], 0, 0.03, 'and nowhere else');
    // Capped below what holding it takes, it sags back toward hanging.
    w.setJointRotation(ball, turn, 12, 1, 20);
    for (let i = 0; i < 90; i++) w.step(1 / 60, 4);
    assert(w.pose(arm)[2] > -0.25, 'an overloaded ball servo yields (z=' + w.pose(arm)[2].toFixed(3) + ')');
    // Held strongly again, then let go: it swings free, past hanging.
    w.setJointRotation(ball, turn, 12, 1, 600);
    for (let i = 0; i < 90; i++) w.step(1 / 60, 4);
    w.setJointRotation(ball, turn, 12, 1, 0, false);
    let past = -1;
    for (let i = 0; i < 120; i++) { w.step(1 / 60, 4); past = Math.max(past, w.pose(arm)[2]); }
    assert(past > 0.3, 'a ball joint let go of swings free (z reached ' + past.toFixed(3) + ')');
    w.destroy();
    console.log('PASS ball joint servo');
}

// --- slider (prismatic) clamped servo -------------------------------------------
{
    const w = bro.dynamics.createWorld();
    const base = w.addBox({ position: [0, 0, 0], half: [1, 0.5, 1], mass: 0 });
    const sled = w.addBox({ position: [0, 2, 0], half: [0.4, 0.4, 0.4], mass: 100 });
    // Vertical slider along +Y: weight is 981 N. Servo with maxSpring 3000 N lifts to +0.8 m.
    const s = w.addJoint({
        kind: 'slider', a: base, b: sled, anchor: [0, 2, 0], axis: [0, 1, 0],
        lower: -0.5, upper: 1.5, target: 0.8, hertz: 10, damping: 1.0, maxSpring: 3000,
    });
    for (let i = 0; i < 90; i++) w.step(1 / 60, 4);
    near(w.jointState(s).position, 0.8, 0.06, 'clamped slider lifts payload to target');

    // Clamp maxSpring below weight (981 N) -> payload drops to lower limit -0.5 m.
    w.setJointTarget(s, 0.8, 10, 1.0, 200, true);
    for (let i = 0; i < 90; i++) w.step(1 / 60, 4);
    assert(w.jointState(s).position < -0.35, 'underpowered clamped slider settles to lower stop');
    w.destroy();
    console.log('PASS slider clamped servo');
}

// --- wheel suspension + motorized drive -----------------------------------------
{
    const w = bro.dynamics.createWorld();
    w.addBox({ position: [0, -0.5, 0], half: [100, 0.5, 100], mass: 0, friction: 1.0 });
    const chassis = w.addBox({ position: [0, 1.2, 0], half: [1.5, 0.3, 1.0], mass: 400 });
    const wheels = [];
    for (const [wx, wz] of [[-1.1, -1.2], [1.1, -1.2], [-1.1, 1.2], [1.1, 1.2]]) {
        const wheel = w.addSphere({ position: [wx, 0.6, wz], radius: 0.55, mass: 30, friction: 1.2 });
        w.addJoint({ kind: 'filter', a: chassis, b: wheel });
        const j = w.addJoint({
            kind: 'wheel', a: chassis, b: wheel,
            anchor: [wx, 0.6, wz], axis: [0, 1, 0], axisB: [0, 0, 1],
            lower: -0.35, upper: 0.25, hertz: 8, damping: 0.9,
            motorSpeed: -10, maxMotor: 1500,
        });
        wheels.push(j);
    }
    for (let i = 0; i < 120; i++) w.step(1 / 60, 4);
    const p = w.pose(chassis);
    assert(p[0] > 3.0 && p[1] > 0.5 && p[1] < 2.0, 'wheeled vehicle drives cleanly forward (x=' + p[0].toFixed(2) + ', y=' + p[1].toFixed(2) + ')');
    w.destroy();
    console.log('PASS wheel + filter');
}

// --- distance cable / winch -----------------------------------------------------
{
    const w = bro.dynamics.createWorld();
    const ceiling = w.addBox({ position: [0, 10, 0], half: [0.5, 0.5, 0.5], mass: 0 });
    const load = w.addBox({ position: [0, 6, 0], half: [0.4, 0.4, 0.4], mass: 20 });
    const cable = w.addJoint({
        kind: 'distance', a: ceiling, b: load,
        anchor: [0, 10, 0], anchorB: [0, 6, 0],
        lower: 1.0, upper: 4.5, target: 4.0, hertz: 8, damping: 0.9,
    });
    for (let i = 0; i < 60; i++) w.step(1 / 60, 4);
    assert(w.pose(load)[1] > 5.0, 'distance spring holds suspended mass');
    w.setJointTarget(cable, 2.0, 8, 0.9, 2000, true);
    for (let i = 0; i < 90; i++) w.step(1 / 60, 4);
    near(w.jointState(cable).position, 2.0, 0.3, 'distance target winches load up');
    w.destroy();
    console.log('PASS distance cable');
}

// --- rope: a distance spring that pulls and never pushes ---------------------------
{
    const w = bro.dynamics.createWorld();
    w.addBox({ position: [0, -0.5, 0], half: [20, 0.5, 20], mass: 0 });
    const post = w.addBox({ position: [0, 3, 0], half: [0.2, 0.2, 0.2], mass: 0 });
    // A 100 kg block on the ground under a 4 m rope from the post's foot at 3 m: slack.
    const block = w.addBox({ position: [0, 0.25, 0], half: [0.25, 0.25, 0.25], mass: 100 });
    const rope = w.addJoint({
        kind: 'distance', a: post, b: block, anchor: [0, 3, 0], anchorB: [0, 0.5, 0],
        target: 4, lower: 0, upper: 6, hertz: 6, damping: 0.3, maxPush: 0,
    });
    for (let i = 0; i < 60; i++) w.step(1 / 60, 4);
    near(w.pose(block)[1], 0.25, 0.01, 'a slack rope leaves the block on the ground');
    // Shortened to 1 m it lifts the block and holds it, stretched a little by its weight.
    w.setJointTarget(rope, 1, 6, 0.3, 0, true);
    for (let i = 0; i < 240; i++) w.step(1 / 60, 4);
    const y = w.pose(block)[1];
    assert(y > 1.4 && y < 1.75, 'a taut rope holds the block up under it (y=' + y.toFixed(3) + ')');
    w.destroy();
    console.log('PASS rope');
}
