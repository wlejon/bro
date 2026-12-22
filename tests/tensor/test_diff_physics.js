// Differentiable XPBD + Smooth SDF-Contact Physics Verification:
//   1. Finite-difference grad checks on pos0, vel0, external forces, XPBD constraint
//      restLen & compliance, and spherical SDF obstacles across multi-step contact rollouts.
//   2. End-to-end inverse physics control: optimize launch velocity + actuator force so a
//      2-node elastic tether bounces off the ground + obstacle and hits a 3D target!

const T = bro.tensor;
T.init();
// Runs on the default backend (Metal, Vulkan, CUDA or CPU).
const dev = String(T.defaultDevice()).toLowerCase();

function makeT(arr, rows, cols) {
    const t = T.createTensor(rows, cols);
    t.upload(new Float32Array(arr));
    return t;
}

// eps 1e-2: smaller central differences of the float32 rollout are dominated by rounding.
function checkGradFd(name, initArr, rows, cols, activeMask, buildLoss, tol = 2e-2, eps = 1e-2) {
    const tape = T.createTape();
    const p = tape.param(makeT(initArr, rows, cols));
    tape.begin();
    buildLoss(tape, p);
    tape.backward();
    const g = Array.from(tape.gradOf(p).download());

    const fd = [];
    for (let i = 0; i < initArr.length; ++i) {
        if (activeMask && !activeMask[i]) { fd.push(null); continue; }
        const up = initArr.slice(); up[i] += eps;
        const um = initArr.slice(); um[i] -= eps;
        const tp = T.createTape(); tp.begin();
        const lp = buildLoss(tp, makeT(up, rows, cols));
        const tm = T.createTape(); tm.begin();
        const lm = buildLoss(tm, makeT(um, rows, cols));
        fd.push((lp - lm) / (2 * eps));
    }
    // Error relative to the gradient's largest checked entry.
    let scale = 1e-6;
    for (let i = 0; i < fd.length; ++i) {
        if (fd[i] !== null) scale = Math.max(scale, Math.abs(fd[i]), Math.abs(g[i]));
    }
    let maxRel = 0;
    for (let i = 0; i < fd.length; ++i) {
        if (fd[i] === null) continue;
        const rel = Math.abs(g[i] - fd[i]) / scale;
        if (rel > maxRel) maxRel = rel;
        assert(rel <= tol, `${name}[${i}] grad=${g[i].toFixed(5)} fd=${fd[i].toFixed(5)} rel=${rel.toFixed(4)} (scale ${scale.toExponential(2)})`);
    }
    console.log(`  [PASS] ${name} (${dev}): maxRelErr=${maxRel.toExponential(2)}`);
}

const pos0 = [0.0, 0.35, 0.0,  0.55, 0.45, 0.0];
const vel0 = [0.6, -1.2, 0.2,  0.4, -0.9, -0.1];
const invMass = [1.0, 1.0];
const forces0 = [0.3, 0.5, -0.2,  -0.1, 0.2, 0.4];
const cons0 = [0, 1, 0.55, 0.02];
const obs0 = [0.35, 0.2, 0.0, 0.22];
const opts = { steps: 8, substeps: 2, xpbdIters: 3, dt: 0.025, groundY: 0.0, contactBeta: 25.0, friction: 0.25 };
const wPos = makeT([1.0, 0.7, -0.4, 0.5, 1.2, 0.3], 2, 3);
const wVel = makeT([0.2, -0.3, 0.1, -0.2, 0.4, 0.2], 2, 3);

checkGradFd('physicsRollout.pos0', pos0, 2, 3, null, (tape, p) => {
    const out = tape.physicsRollout(p, makeT(vel0, 2, 3), makeT(invMass, 2, 1), makeT(forces0, 2, 3), makeT(cons0, 1, 4), makeT(obs0, 1, 4), opts);
    return tape.sumLoss(tape.add(tape.mul(out.pos, wPos), tape.mul(out.vel, wVel)));
});

checkGradFd('physicsRollout.vel0', vel0, 2, 3, null, (tape, v) => {
    const out = tape.physicsRollout(makeT(pos0, 2, 3), v, makeT(invMass, 2, 1), makeT(forces0, 2, 3), makeT(cons0, 1, 4), makeT(obs0, 1, 4), opts);
    return tape.sumLoss(tape.add(tape.mul(out.pos, wPos), tape.mul(out.vel, wVel)));
});

checkGradFd('physicsRollout.forces', forces0, 2, 3, null, (tape, f) => {
    const out = tape.physicsRollout(makeT(pos0, 2, 3), makeT(vel0, 2, 3), makeT(invMass, 2, 1), f, makeT(cons0, 1, 4), makeT(obs0, 1, 4), opts);
    return tape.sumLoss(tape.add(tape.mul(out.pos, wPos), tape.mul(out.vel, wVel)));
});

checkGradFd('physicsRollout.constraints', cons0, 1, 4, [false, false, true, true], (tape, c) => {
    const out = tape.physicsRollout(makeT(pos0, 2, 3), makeT(vel0, 2, 3), makeT(invMass, 2, 1), makeT(forces0, 2, 3), c, makeT(obs0, 1, 4), opts);
    return tape.sumLoss(tape.add(tape.mul(out.pos, wPos), tape.mul(out.vel, wVel)));
}, 2e-2, 2e-3); // compliance is 0.02: a wider step would swing it by half

checkGradFd('physicsRollout.obstacles', obs0, 1, 4, null, (tape, o) => {
    const out = tape.physicsRollout(makeT(pos0, 2, 3), makeT(vel0, 2, 3), makeT(invMass, 2, 1), makeT(forces0, 2, 3), makeT(cons0, 1, 4), o, opts);
    return tape.sumLoss(tape.add(tape.mul(out.pos, wPos), tape.mul(out.vel, wVel)));
});

// End-to-end inverse physics control: bounce a 2-node elastic tether off ground+obstacle onto a target!
{
    const targetPos = makeT([1.4, 0.25, 0.0,  1.9, 0.35, 0.0], 2, 3);
    const tape = T.createTape();
    const launchV = tape.param(makeT([0.5, 1.5, 0.0,  0.5, 1.5, 0.0], 2, 3));
    const ctrlF = tape.param(makeT([0.0, 0.0, 0.0,  0.0, 0.0, 0.0], 2, 3));
    const simOpts = { steps: 25, substeps: 2, xpbdIters: 3, dt: 0.025, groundY: 0.0, contactBeta: 30.0, friction: 0.2 };
    let l0 = 0, lEnd = Infinity;
    for (let it = 0; it < 50 && !(lEnd < l0 * 0.008); ++it) {
        tape.begin();
        const out = tape.physicsRollout(makeT([0.0, 0.5, 0.0, 0.5, 0.6, 0.0], 2, 3),
                                        launchV, makeT([1.0, 1.0], 2, 1), ctrlF,
                                        makeT([0, 1, 0.52, 0.01], 1, 4), makeT([0.8, 0.15, 0.0, 0.2], 1, 4), simOpts);
        const loss = tape.mseLoss(out.pos, targetPos);
        if (it === 0) l0 = loss;
        lEnd = loss;
        tape.backward();
        tape.adamStep({ lr: 0.2 });
    }
    assert(lEnd < l0 * 0.01, `inverse physics control failed to converge: ${l0} -> ${lEnd}`);
    console.log(`  [PASS] 25-step inverse XPBD+contact control (${dev}): loss ${l0.toFixed(4)} -> ${lEnd.toFixed(6)}`);
}

// 3. A 120-substep rollout of a 6-node elastic chain, checkpointed every ~sqrt(T) substeps.
{
    const N = 6;
    const pArr = [], vArr = [], imArr = [], fArr = [], cArr = [];
    for (let i = 0; i < N; i++) {
        pArr.push(i * 0.3, 1.0, 0.0);
        vArr.push(0.2, -0.3, 0.05 * i);
        imArr.push(i === 0 ? 0.0 : 1.0);
        fArr.push(0.1, 0.0, 0.0);
    }
    for (let i = 0; i < N - 1; i++) cArr.push(i, i + 1, 0.3, 0.02);
    const wP = makeT(Array.from({ length: N * 3 }, (_, k) => 0.3 + 0.1 * (k % 5)), N, 3);
    const longOpts = { steps: 60, substeps: 2, xpbdIters: 2, dt: 0.015, groundY: 0.0, contactBeta: 20.0, friction: 0.15 };
    // (One axis of each node's force, x, y and z in turn: two long rollouts an entry.)
    const some = fArr.map((_, k) => k % 3 === Math.floor(k / 3) % 3);
    checkGradFd('physicsRollout.120substep_GPU_checkpointed_chain', fArr, N, 3, some, (tape, f) => {
        const out = tape.physicsRollout(makeT(pArr, N, 3), makeT(vArr, N, 3), makeT(imArr, N, 1), f, makeT(cArr, N - 1, 4), null, longOpts);
        assert(out.checkpoints <= 15, `expected O(sqrt(120)) checkpoints, got ${out.checkpoints}`);
        return tape.sumLoss(tape.mul(out.pos, wP));
    }, 3e-2);
}

console.log('test_diff_physics OK');
