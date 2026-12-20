// Real Differentiable Box3D (`bro.dynamics`) Active-Set KKT/LCP Adjoint Verification:
//   1. Exact finite-difference grad check on 3D rigid body forces, torques, initial velocity,
//      and initial position with Box3D linear/angular damping + gravity.
//   2. Active contact KKT adjoints: rigid box sliding/resting on a real Box3D floor plane
//      (verifies vertical normal constraint projection + horizontal control sensitivity).
//   3. Active bilateral joint KKT adjoints: 3D distance-joint pendulum body!
//   4. End-to-end live Box3D inverse control: optimize launch velocity + continuous force
//      to steer a real Box3D rigid box into a 3D target, mutating live world state in place!

const T = bro.tensor;
const D = bro.dynamics;
T.init();
const initDev = T.defaultDevice();
const dev = (initDev && initDev.indexOf('vulkan') === 0) ? 'vulkan' : 'cpu';
T.setDefaultDevice(dev);

function makeT(arr, rows, cols) {
    const t = T.createTensor(rows, cols);
    t.upload(new Float32Array(arr));
    return t;
}

// 1. Free-flight damped rigid body: exact grad check on forces, torques, initial velocity & position!
{
    function makeBallWorld(pos, vel, ang) {
        const w = D.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
        const b = w.addBox({
            position: pos, velocity: vel, angular: ang,
            mass: 2.0, linearDamping: 0.4, angularDamping: 0.3,
            half: [0.3, 0.3, 0.3],
        });
        return { w, b };
    }
    const pos0 = [0.2, 3.0, -0.1], vel0 = [1.0, 2.0, -0.5], ang0 = [0.3, -0.4, 0.2];
    const f0 = [3.5, 4.0, -2.0], t0 = [0.6, -0.5, 0.8];
    const wPos = makeT([1.0, 0.8, -0.6], 1, 3);
    const wVel = makeT([0.4, -0.5, 0.3], 1, 3);
    const wAng = makeT([0.5, 0.7, -0.4], 1, 3);

    const { w, b } = makeBallWorld(pos0, vel0, ang0);
    const tape = T.createTape();
    const bound = tape.bindDynamicsBody(w, b, ['position', 'velocity', 'angular']);
    const fP = tape.param(makeT(f0, 1, 3));
    const tP = tape.param(makeT(t0, 1, 3));
    tape.begin();
    const out = tape.stepDynamics(w, [b], { steps: 10, dt: 1 / 60, substeps: 2, forces: fP, torques: tP });
    tape.sumLoss(tape.add(tape.add(tape.mul(out.positions, wPos), tape.mul(out.velocities, wVel)),
                          tape.mul(out.angulars, wAng)));
    tape.backward();

    const gPos = Array.from(tape.gradOf(bound.position).download());
    const gVel = Array.from(tape.gradOf(bound.velocity).download());
    const gAng = Array.from(tape.gradOf(bound.angular).download());
    const gF = Array.from(tape.gradOf(fP).download());
    const gT = Array.from(tape.gradOf(tP).download());

    const evalLoss = (p, v, a, f, tq) => {
        const { w: ww, b: bb } = makeBallWorld(p, v, a);
        const tp = T.createTape(); tp.begin();
        const o = tp.stepDynamics(ww, [bb], { steps: 10, dt: 1 / 60, substeps: 2, forces: makeT(f, 1, 3), torques: makeT(tq, 1, 3) });
        const l = tp.sumLoss(tp.add(tp.add(tp.mul(o.positions, wPos), tp.mul(o.velocities, wVel)),
                                    tp.mul(o.angulars, wAng)));
        ww.destroy();
        return l;
    };

    const eps = 1e-2;
    const checkVec = (label, g, fn) => {
        let maxRel = 0;
        for (let i = 0; i < 3; i++) {
            const fd = (fn(i, +eps) - fn(i, -eps)) / (2 * eps);
            const rel = Math.abs(g[i] - fd) / (1 + Math.max(Math.abs(g[i]), Math.abs(fd)));
            if (rel > maxRel) maxRel = rel;
            assert(rel < 2e-2, `${label}[${i}] grad=${g[i].toFixed(5)} fd=${fd.toFixed(5)} rel=${rel.toFixed(4)}`);
        }
        console.log(`  [PASS] Box3D.${label} (${dev}): maxRelErr=${maxRel.toExponential(2)}`);
    };
    checkVec('position0', gPos, (i, d) => { const x = pos0.slice(); x[i] += d; return evalLoss(x, vel0, ang0, f0, t0); });
    checkVec('velocity0', gVel, (i, d) => { const x = vel0.slice(); x[i] += d; return evalLoss(pos0, x, ang0, f0, t0); });
    checkVec('angular0', gAng, (i, d) => { const x = ang0.slice(); x[i] += d; return evalLoss(pos0, vel0, x, f0, t0); });
    checkVec('forces', gF, (i, d) => { const x = f0.slice(); x[i] += d; return evalLoss(pos0, vel0, ang0, x, t0); });
    checkVec('torques', gT, (i, d) => { const x = t0.slice(); x[i] += d; return evalLoss(pos0, vel0, ang0, f0, x); });
    w.destroy();
}

// 2. Active Contact KKT Adjoint: rigid box resting/sliding on a real Box3D floor!
{
    const w = D.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    w.addBox({ position: [0, -0.5, 0], mass: 0, friction: 0.0, half: [10, 0.5, 10] });
    const box = w.addBox({ position: [0, 0.5, 0], mass: 1.0, friction: 0.0, half: [0.5, 0.5, 0.5] });
    // Settle onto floor
    for (let k = 0; k < 10; k++) w.step(1 / 60, 4);

    const tape = T.createTape();
    const fP = tape.param(makeT([2.0, -5.0, 0.0], 1, 3)); // pushes down into floor + right
    tape.begin();
    const out = tape.stepDynamics(w, [box], { steps: 6, dt: 1 / 60, substeps: 4, forces: fP, restoreAfter: true });
    assert(out.activeContacts > 0, `expected active Box3D floor contacts, got ${out.activeContacts}`);
    // Loss on final position (x + y): horizontal force moves x, vertical downward force is blocked by floor!
    tape.sumLoss(tape.mul(out.positions, makeT([1.0, 1.0, 0.0], 1, 3)));
    tape.backward();
    const gF = Array.from(tape.gradOf(fP).download());
    assert(gF[0] > 1e-3, `expected positive horizontal force grad on floor, got ${gF[0]}`);
    assert(Math.abs(gF[1]) < Math.abs(gF[0]) * 0.2, `expected KKT floor normal to block vertical force grad: gF=[${gF.join(', ')}]`);
    console.log(`  [PASS] Box3D active-contact KKT projection (${dev}): contacts=${out.activeContacts}, dF=[${gF.map(v => v.toFixed(4)).join(', ')}]`);
    w.destroy();
}

// 3. Active Bilateral Joint KKT Adjoint: 3D hinged/spherical pendulum!
{
    const w = D.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    const anchor = w.addBox({ position: [0, 2.0, 0], mass: 0, half: [0.1, 0.1, 0.1] });
    const bob = w.addSphere({ position: [0, 1.0, 0], mass: 1.0, radius: 0.2 });
    w.addJoint({ kind: 'distance', a: anchor, b: bob, anchor: [0, 2.0, 0], anchorB: [0, 1.0, 0] });

    const tape = T.createTape();
    const fP = tape.param(makeT([1.0, -2.0, 0.0], 1, 3));
    tape.begin();
    const out = tape.stepDynamics(w, [bob], { steps: 6, dt: 1 / 60, substeps: 4, forces: fP, restoreAfter: true });
    assert(out.activeJoints > 0, `expected active Box3D joint, got ${out.activeJoints}`);
    tape.sumLoss(tape.mul(out.positions, makeT([1.0, 1.0, 0.0], 1, 3)));
    tape.backward();
    const gF = Array.from(tape.gradOf(fP).download());
    assert(gF[0] > 1e-3 && Math.abs(gF[1]) < Math.abs(gF[0]) * 0.25,
           `expected distance joint KKT to project vertical force: dF=[${gF.join(', ')}]`);
    console.log(`  [PASS] Box3D active-joint KKT projection (${dev}): joints=${out.activeJoints}, dF=[${gF.map(v => v.toFixed(4)).join(', ')}]`);
    w.destroy();
}

// 4. End-to-end LIVE Box3D inverse control: optimize launch velocity + continuous force to hit 3D target!
{
    const w = D.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    w.addBox({ position: [0, -0.5, 0], mass: 0, friction: 0.2, half: [20, 0.5, 20] });
    const box = w.addBox({ position: [0, 1.2, 0], velocity: [0.5, 0.5, 0.0], mass: 1.0, friction: 0.2, half: [0.25, 0.25, 0.25] });

    const targetPos = makeT([2.4, 1.0, -0.8], 1, 3);
    const tape = T.createTape();
    const bound = tape.bindDynamicsBody(w, box, ['velocity']);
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
    console.log(`  [PASS] live Box3D inverse rigid-body control (${dev}): loss ${fit.initialLoss.toFixed(4)} -> ${fit.finalLoss.toFixed(6)}, live v0=[${liveVel.slice(0, 3).map(v => v.toFixed(2)).join(', ')}]`);
    w.destroy();
}

console.log('test_diff_dynamics_live OK');
