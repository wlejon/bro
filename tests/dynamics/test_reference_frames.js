// Milestone 1 tests: nested f64 ReferenceFrames, zero-cost sleeping inside
// orbiting/rotating vessels, clamped inertial jolt waking, spatial gravity zones
// (directional/zero/spin/radial), World.transferBody, and orbital f64 precision.

function approx(a, b, eps, msg) {
    assert(Math.abs(a - b) <= eps, `${msg}: got ${a}, expected ${b} (eps ${eps})`);
}

function qAxisAngle(ax, ay, az, rad) {
    const l = Math.hypot(ax, ay, az) || 1;
    const s = Math.sin(rad * 0.5) / l;
    return [ax * s, ay * s, az * s, Math.cos(rad * 0.5)];
}

// 1. Nested f64 ReferenceFrame math at orbital altitude (6,800 km)
{
    const R_ORBIT = 6800000.0;
    const carrier = bro.dynamics.createFrame({
        position: [0, R_ORBIT, 0],
        rotation: qAxisAngle(0, 1, 0, Math.PI * 0.5),
        velocity: [7800, 0, 0],
        angular: [0, 0.1, 0],
    });
    const ring = bro.dynamics.createFrame({
        parent: carrier,
        position: [100.25, -12.5, 42.125],
        rotation: qAxisAngle(0, 0, 1, Math.PI * 0.25),
    });

    const localPt = [1.234567, -2.345678, 3.456789];
    const rootPt = ring.localToRootPoint(localPt);
    assert(rootPt instanceof Float64Array && rootPt.length === 3, 'localToRootPoint returns Float64Array(3)');
    assert(Math.abs(rootPt[1] - R_ORBIT) < 200, 'rootPt sits near orbital altitude');
    const backPt = ring.rootToLocalPoint(rootPt);
    approx(backPt[0], localPt[0], 1e-6, 'nested f64 round-trip x');
    approx(backPt[1], localPt[1], 1e-6, 'nested f64 round-trip y');
    approx(backPt[2], localPt[2], 1e-6, 'nested f64 round-trip z');

    // Velocity handoff includes v_ship + omega x r
    const vParent = carrier.localToParentVelocity([0, 0, 10], [0, 0, 0], [0, 0, 0]);
    // local [0, 0, 10] rotated +90 deg around Y -> world [10, 0, 0]; omega=[0,0.1,0] x [10,0,0] = [0, 0, -1]
    approx(vParent.linear[0], 7800.0, 1e-2, 'orbital velocity x');
    approx(vParent.linear[1], 0.0, 1e-3, 'orbital velocity y');
    approx(vParent.linear[2], -1.0, 1e-3, 'tangential omega x r z');

    // Ray round-trip
    const rayOut = carrier.localToParentRay([1, 2, 3], [0, 0, -1]);
    const rayBack = carrier.parentToLocalRay(rayOut.origin, rayOut.direction);
    approx(rayBack.origin[0], 1, 1e-6, 'ray origin round-trip x');
    approx(rayBack.origin[1], 2, 1e-6, 'ray origin round-trip y');
    approx(rayBack.origin[2], 3, 1e-6, 'ray origin round-trip z');
    approx(rayBack.direction[2], -1, 1e-6, 'ray dir round-trip z');
}

// 2. Zero-cost sleeping inside an orbiting vessel + combat inertial jolt wake
{
    const shipWorld = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    const shipFrame = bro.dynamics.createFrame({
        position: [0, 6800000, 0],
        velocity: [7800, 0, 0],
        angular: [0, 0, 0],
        linearAcc: [0, -8.5, 0],
        externalGravity: [0, -8.5, 0], // free-fall orbit -> proper acc = 0
    });
    shipWorld.setFrame(shipFrame, {
        linearScale: 1.0,
        angularScale: 1.0,
        coriolisScale: 1.0,
        maxLinearAcc: 40.0,
        wakeAccThreshold: 0.5,
    });

    // Static deck + 12 crates
    shipWorld.addBox({ position: [0, -0.5, 0], half: [50, 0.5, 50], mass: 0 });
    const crates = [];
    for (let i = 0; i < 12; i++) {
        crates.push(shipWorld.addBox({
            position: [-6 + i * 1.1, 0.52, 0],
            half: [0.4, 0.4, 0.4],
            mass: 20,
            friction: 0.4,
        }));
    }

    // Settle crates while ship flies steadily in orbit at 7,800 m/s
    let px = 0;
    for (let i = 0; i < 150; i++) {
        px += 7800 / 60;
        shipFrame.setMotion({
            position: [px, 6800000, 0],
            velocity: [7800, 0, 0],
            linearAcc: [0, -8.5, 0],
            externalGravity: [0, -8.5, 0],
        });
        shipWorld.step(1 / 60, 4);
    }
    assert(shipWorld.counts.awake === 0, `all crates sleep in steady orbit (awake=${shipWorld.counts.awake})`);

    // Continue flying steadily for 30 more frames: must stay 100% asleep!
    const preX = shipWorld.poseD(crates[0])[0];
    for (let i = 0; i < 30; i++) {
        px += 7800 / 60;
        shipFrame.setMotion({
            position: [px, 6800000, 0],
            velocity: [7800, 0, 0],
            linearAcc: [0, -8.5, 0],
            externalGravity: [0, -8.5, 0],
        });
        shipWorld.step(1 / 60, 4);
    }
    assert(shipWorld.counts.awake === 0, 'crates remain asleep during steady orbital cruise');
    approx(shipWorld.poseD(crates[0])[0], preX, 1e-4, 'sleeping crate does not drift');

    // Sudden 30 m/s^2 forward burn (+X proper accel -> -X fictitious force) wakes crates & slides them -X!
    for (let i = 0; i < 20; i++) {
        shipFrame.setMotion({
            position: [px, 6800000, 0],
            velocity: [7800 + i * 0.5, 0, 0],
            linearAcc: [30, -8.5, 0],
            externalGravity: [0, -8.5, 0],
        });
        shipWorld.step(1 / 60, 4);
    }
    assert(shipWorld.counts.awake > 0, 'hard thruster burn wakes crates on deck');
    assert(shipWorld.poseD(crates[0])[0] < preX - 0.5,
           `crates slide aft (-X) under +X burn (from ${preX.toFixed(2)} to ${shipWorld.poseD(crates[0])[0].toFixed(2)})`);
    shipWorld.destroy();
}

// 3. Spatial GravityZones (directional, zero-G hangar override, spin centrifuge, radial planet)
{
    const w = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    const zeroId = w.addGravityZone({
        kind: 'zero', bounds: 'box', center: [0, 5, 0], half: [10, 5, 10], priority: 10,
    });
    const spinId = w.addGravityZone({
        kind: 'spin', bounds: 'cylinder', center: [100, 0, 0], radius: 30, halfHeight: 10,
        axis: [0, 1, 0], omega: 1.0, priority: 5,
    });
    const radialId = w.addGravityZone({
        kind: 'radial', bounds: 'sphere', center: [-200, 0, 0], radius: 100,
        surfaceGravity: 10.0, surfaceRadius: 20.0, minRadius: 2.0, priority: 5,
    });

    const gZero = w.sampleGravity([0, 5, 0]);
    approx(gZero[0], 0, 1e-4, 'zero-G x');
    approx(gZero[1], 0, 1e-4, 'zero-G y');
    approx(gZero[2], 0, 1e-4, 'zero-G z');

    const gAmb = w.sampleGravity([0, 30, 0]);
    approx(gAmb[1], -9.81, 1e-4, 'ambient deck gravity outside zones');

    // Spin zone at r = 10 m along +X from center [100, 0, 0], omega = 1 -> +10 m/s^2 outward along +X
    const gSpin = w.sampleGravity([110, 0, 0]);
    approx(gSpin[0], 10.0, 1e-3, 'spin centrifuge outward accel x');
    approx(gSpin[1], 0.0, 1e-3, 'spin centrifuge y');

    // Radial zone at r = 40 m (2x surfaceRadius=20) -> -10 / 4 = -2.5 m/s^2 along +X (toward center)
    const gRad = w.sampleGravity([-160, 0, 0]);
    approx(gRad[0], -2.5, 1e-3, 'radial inverse-square gravity x');

    // Dynamic sphere inside zero-G hangar floats freely
    const floater = w.addSphere({ position: [0, 5, 0], radius: 0.4, mass: 5 });
    for (let i = 0; i < 30; i++) w.step(1 / 60, 4);
    approx(w.poseD(floater)[1], 5.0, 1e-3, 'sphere floats in zero-G hangar bay');

    // Dynamic sphere inside spin zone accelerates radially outward (+X)
    const spinner = w.addSphere({ position: [110, 0, 0], radius: 0.4, mass: 5 });
    for (let i = 0; i < 30; i++) w.step(1 / 60, 4);
    assert(w.poseD(spinner)[0] > 111.0, `sphere pushed outward by centrifuge (x=${w.poseD(spinner)[0].toFixed(2)})`);

    w.removeGravityZone(zeroId);
    w.removeGravityZone(spinId);
    w.removeGravityZone(radialId);
    w.destroy();
}

// 4. World.transferBody across frames (hangar -> planetary orbital space) + syncInstances({ frame })
{
    const R = 6800000.0;
    const spaceWorld = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
    spaceWorld.maxSpeed = 20000;
    const shipWorld = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
    const shipFrame = bro.dynamics.createFrame({
        position: [12.5, R + 0.25, -4.125],
        rotation: qAxisAngle(0, 1, 0, Math.PI * 0.5),
        velocity: [7800, -12, 34],
        angular: [0, 0.2, 0],
    });
    shipWorld.setFrame(shipFrame, { linearScale: 0, angularScale: 0, coriolisScale: 0 });

    const shuttle = shipWorld.addBox({
        position: [0, 1.5, 10.0],
        half: [2.0, 1.0, 3.0],
        mass: 500,
        velocity: [0, 0, 25], // launching +Z out of ship hangar
        material: 'titanium',
    });

    // Test syncInstances with frame + camera origin before transfer
    const pose7 = new Float32Array(7);
    shipWorld.syncInstances([shuttle], pose7, {
        format: 'pose7',
        frame: shipFrame,
        origin: [12.5, R, -4.125],
    });
    // local [0, 1.5, 10] rotated +90 deg around Y -> [10, 1.5, 0] + [0, 0.25, 0] = [10, 1.75, 0]
    approx(pose7[0], 10.0, 1e-3, 'syncInstances framed x');
    approx(pose7[1], 1.75, 1e-3, 'syncInstances framed y');
    approx(pose7[2], 0.0, 1e-3, 'syncInstances framed z');

    // Transfer shuttle from shipWorld to spaceWorld
    const spaceShuttle = shipWorld.transferBody(shuttle, spaceWorld);
    assert(spaceShuttle >= 0, 'transferBody returned valid body id');
    assert(!shipWorld.hasBody(shuttle), 'source body removed from shipWorld');
    assert(spaceWorld.hasBody(spaceShuttle), 'new body exists in spaceWorld');
    approx(spaceWorld.mass(spaceShuttle), 500, 1.0, 'transferred body preserves mass');

    const sp = spaceWorld.poseD(spaceShuttle);
    approx(sp[0], 12.5 + 10.0, 1e-4, 'transferred f64 x');
    approx(sp[1], R + 1.75, 1e-4, 'transferred f64 y');
    approx(sp[2], -4.125, 1e-4, 'transferred f64 z');

    const sv = spaceWorld.velocity(spaceShuttle);
    // local vel [0,0,25] rotated +90 deg Y -> [+25, 0, 0]; omega=[0,0.2,0] x [10, 1.5, 0] = [0, 0, -2]
    approx(sv[0], 7800 + 25, 1e-2, 'transferred world vx');
    approx(sv[1], -12, 1e-2, 'transferred world vy');
    approx(sv[2], 34 - 2, 1e-2, 'transferred world vz');

    // Step spaceWorld and verify shuttle moves smoothly at 6,800 km
    spaceWorld.step(1 / 60, 4);
    const sp2 = spaceWorld.poseD(spaceShuttle);
    approx(sp2[0] - sp[0], (7825) / 60, 1e-2, 'transferred body integrates cleanly in orbital space');

    shipWorld.destroy();
    spaceWorld.destroy();
}

// 5. Orbital f64 precision fixes: moveTo, applyImpulse, addJoint anchor, and Solid({ ground: null })
{
    const R = 6800000.0;
    const w = bro.dynamics.createWorld({ gravity: [0, 0, 0] });

    // Kinematic moveTo at 6,800 km with 0.01 m step (f32 would snap to 0.5 m!)
    const kin = w.addBox({ position: [0, R, 0], half: [1, 1, 1], kinematic: true });
    w.moveTo(kin, new Float64Array([0, R + 0.01, 0, 0, 0, 0, 1]), 1 / 60);
    w.step(1 / 60, 4);
    approx(w.poseD(kin)[1] - R, 0.01, 1e-4, 'moveToD preserves 1 cm step at 6,800 km');

    // Off-center applyImpulse at 6,800 km produces exact torque (f32 would snap lever arm to 0!)
    const dyn = w.addBox({ position: [10, R, 0], half: [1, 1, 1], mass: 10 });
    w.applyImpulse(dyn, [0, 0, 50], new Float64Array([10, R + 0.5, 0]));
    w.step(1 / 60, 4);
    assert(Math.abs(w.velocity(dyn)[3]) > 0.5, 'applyImpulseD preserves 0.5 m lever arm at 6,800 km');

    // Weld joint at 6,800 km with f64 anchor
    const a = w.addBox({ position: [30, R, 0], half: [0.5, 0.5, 0.5], mass: 0 });
    const b = w.addBox({ position: [30, R + 1.0, 0], half: [0.5, 0.5, 0.5], mass: 5 });
    const j = w.addJoint({ kind: 'weld', a, b, anchor: new Float64Array([30, R + 0.5, 0]) });
    assert(j >= 0 && w.hasJoint(j), 'f64 weld joint created at 6,800 km');
    w.applyImpulse(b, [10, 0, 0], new Float64Array([30, R + 1.0, 0]));
    w.step(1 / 60, 4);
    approx(w.poseD(b)[1] - R, 1.0, 0.05, 'f64 weld joint holds body b at 6,800 km');
    w.destroy();

    // Solid({ ground: null, gravity: [0, 0, 0] }) floats freely below y = 0 without invisible floor
    const s = bro.dynamics.createSolid({ gravity: [0, 0, 0], ground: null });
    const sb = s.addBox({ position: [0, -5, 0], half: [0.5, 0.5, 0.5], mass: 10, velocity: [0, -2, 0] });
    for (let i = 0; i < 30; i++) s.step(1 / 60);
    assert(s.pose(sb)[1] < -5.8, `Solid with ground:null passes freely below y=0 (y=${s.pose(sb)[1].toFixed(2)})`);
    s.destroy();
}

console.log('test_reference_frames: ALL PASSED');
