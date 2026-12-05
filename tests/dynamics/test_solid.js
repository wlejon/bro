// bro.dynamics.createSolid: boxes, the ground, joints that give and break, and a tower struck.
//
// - a box falls as far as gravity takes it and rests on the ground; boxes stacked stand; a
//   box far from the origin stepped in many short substeps falls as far;
// - ground heights laid over the plane: their height and normal, boxes resting on a step,
//   on a slope (held by friction) and on the plane off the patch;
// - a joint carries the weight hung from it; one made weaker than the weight gives, and
//   breaks once it has given its give, named by broken(); the same added at once
//   (addBoxes, addJoints);
// - a tower of sleeping 4 m sections (columns strong pushed together, every joint weaker
//   sheared or pulled apart) struck at 40 m/s by a 40 t block: the block is stopped, the
//   sections it struck are left dented in (the joints about them gave and stay given), and
//   the tower stands; the step's cost is printed.
// Exercises src/dynamics/solid*.cpp + src/bronze_host/native_dynamics_solid.cpp.

function near(a, b, eps, msg) {
    assert(Math.abs(a - b) <= eps, msg + ' (got ' + a + ', want ' + b + ')');
}

// --- fall, rest, stack ------------------------------------------------------------
{
    const s = bro.dynamics.createSolid();
    const box = s.addBox({ position: [0, 10, 0], half: [0.5, 0.5, 0.5], mass: 100 });
    for (let i = 0; i < 60; i++) s.step(1 / 60);
    near(s.pose(box)[1], 10 - 0.5 * 9.81, 0.15, 'a second of falling');
    for (let i = 0; i < 180; i++) s.step(1 / 60);
    near(s.pose(box)[1], 0.5, 0.03, 'it rests on the ground');
    const stack = [];
    for (let k = 0; k < 5; k++) stack.push(s.addBox({ position: [3, 0.5 + k * 1.0, 0], half: [0.5, 0.5, 0.5], mass: 50 }));
    for (let i = 0; i < 240; i++) s.step(1 / 60);
    for (let k = 0; k < 5; k++) near(s.pose(stack[k])[1], 0.5 + k, 0.05, 'stacked box ' + k + ' stands');
    near(s.pose(stack[4])[0], 3, 0.05, 'and the stack is straight');
    assert(!s.awake(stack[0]), 'and at rest it sleeps');
    s.destroy();
    // Far from the origin, in many short substeps (each one's move far under a float's
    // spacing there), it falls as far: no move is lost.
    const far = bro.dynamics.createSolid({ substeps: 48, ground: -1000 });
    const fb = far.addBox({ position: [900, 200, -800], half: [1, 1, 1], mass: 1000 });
    for (let i = 0; i < 120; i++) far.step(1 / 120);
    near(far.pose(fb)[1], 200 - 0.5 * 9.81, 0.05, 'a second of falling at (900, 200, -800) in 48 substeps');
    far.destroy();
    console.log('PASS fall, rest, stack');
}

// --- ground heights ------------------------------------------------------------------
{
    // A patch 20 m square, 2 m a cell: a step 3 m up past x = 0, a slope of 1 in 2 along z
    // past z = 0 for x < 0; outside it the plane at 0.
    const s = bro.dynamics.createSolid();
    const nx = 11, nz = 11, h = new Float32Array(nx * nz);
    for (let k = 0; k < nz; k++)
        for (let i = 0; i < nx; i++) {
            const x = -10 + i * 2, z = -10 + k * 2;
            h[k * nx + i] = x > 0 ? 3 : z > 0 ? z * 0.5 : 0;
        }
    s.addGround({ origin: [-10, -10], dim: [nx, nz], cell: 2, heights: h });
    const g = s.groundAt(5, 5);
    near(g[0], 3, 1e-5, 'the height on the step');
    const sl = s.groundAt(-5, 3);
    near(sl[0], 1.5, 1e-5, 'the height on the slope');
    near(sl[3], -0.5 / Math.hypot(0.5, 1), 1e-5, 'and its normal leans down the slope');
    near(s.groundAt(30, 30)[0], 0, 0, 'off the patch: the plane');
    const onStep = s.addBox({ position: [5, 6, -5], half: [0.5, 0.5, 0.5], mass: 100 });
    const off = s.addBox({ position: [15, 3, 0], half: [0.5, 0.5, 0.5], mass: 100, friction: 1 });
    // (Friction 1 on a slope of 1 in 2: it holds.)
    const onSlope = s.addBox({ position: [-5, 3, 5], half: [0.5, 0.5, 0.5], mass: 100, friction: 1,
        rotation: [Math.sin(Math.atan(0.5) / 2) * -1, 0, 0, Math.cos(Math.atan(0.5) / 2)] });
    for (let i = 0; i < 240; i++) s.step(1 / 60);
    near(s.pose(onStep)[1], 3.5, 0.03, 'a box rests on the step');
    near(s.pose(off)[1], 0.5, 0.03, 'and off the patch on the plane');
    const sp = s.pose(onSlope);
    near(sp[1], sp[2] * 0.5 + 0.5 * Math.hypot(1, 0.5), 0.05, 'a box rests on the slope');
    near(sp[2], 5, 0.3, 'held there by its friction');
    s.destroy();
    console.log('PASS ground heights');
}

// --- a joint carries what hangs from it, gives and breaks -----------------------------
{
    const s = bro.dynamics.createSolid();
    const post = s.addBox({ position: [0, 20, 0], half: [0.5, 0.5, 0.5], mass: 0 });
    const held = s.addBox({ position: [0, 19, 0], half: [0.5, 0.5, 0.5], mass: 100 });
    const j = s.addJoint({ a: post, b: held, at: [0, 19.5, 0], strength: 3000, torque: 3000 });
    const weak = s.addBox({ position: [5, 19, 0], half: [0.5, 0.5, 0.5], mass: 100 });
    const post2 = s.addBox({ position: [5, 20, 0], half: [0.5, 0.5, 0.5], mass: 0 });
    const k = s.addJoint({ a: post2, b: weak, at: [5, 19.5, 0], strength: 500, torque: 3000, give: 0.3 });
    let brokeAt = -1, carried = 0;
    for (let i = 0; i < 120; i++) {
        s.step(1 / 60);
        if (i === 10) carried = s.joint(j).force;   // (while awake: asleep, it holds as fixed)
        if (brokeAt < 0 && [...s.broken()].includes(k)) brokeAt = i;
    }
    near(s.pose(held)[1], 19, 0.01, 'a strong joint holds');
    near(carried, 981, 60, 'and carries the weight');
    assert(!s.joint(j).broken && s.joint(j).slip < 0.01, 'without giving');
    assert(brokeAt > 0, 'a weak one gives, then breaks (step ' + brokeAt + ')');
    assert(s.pose(weak)[1] < 15, 'and what it held falls');
    s.destroy();
    // The same added at once: a post, a box held from it, a box held weaker; the joints of
    // the pairs (post, held) and (post, weak), by their indices from the first.
    const t = bro.dynamics.createSolid();
    const first = t.addBoxes(new Float32Array([
        0, 20, 0, 0, 0, 0, 1, 0.5, 0.5, 0.5, 0,
        0, 19, 0, 0, 0, 0, 1, 0.5, 0.5, 0.5, 100,
        0, 19, 2, 0, 0, 0, 1, 0.5, 0.5, 0.5, 100]));
    const jf = t.addJoints(new Int32Array([0, 1, 9, 0, 2, 9]), new Float32Array([
        0, 19.5, 0, 3000, 3000, 3000, 3000, 0.5, 0.5,
        0, 19.5, 2, 500, 500, 500, 3000, 0.3, 0.5]), { stride: 3, base: first });
    for (let i = 0; i < 120; i++) t.step(1 / 60);
    near(t.pose(first + 1)[1], 19, 0.01, 'added at once, the strong joint holds');
    assert(t.joint(jf + 1).broken && t.pose(first + 2)[1] < 15, 'and the weak one breaks, and what it held falls');
    t.destroy();
    console.log('PASS hold, give, break');
}

// --- a tower struck ------------------------------------------------------------------
{
    const s = bro.dynamics.createSolid({ substeps: 12 });
    const NX = 5, NZ = 5, NY = 20, S = 4, m = 19000, g = 9.81;
    const id = (x, y, z) => ids[(y * NZ + z) * NX + x];
    const ids = [];
    const at0 = [];
    for (let y = 0; y < NY; y++)
        for (let z = 0; z < NZ; z++)
            for (let x = 0; x < NX; x++) {
                const p = [(x - (NX - 1) / 2) * S, S / 2 + y * S, (z - (NZ - 1) / 2) * S];
                ids.push(s.addBox({ position: p, half: [S / 2, S / 2, S / 2], mass: m, asleep: true }));
                at0.push(p);
            }
    // Pushed together, each joint holds three times what stands on it and no less than twenty
    // sections' weight; sheared or pulled apart, five sections' weight.
    let joints = 0;
    const join = (a, b, at, carries) => {
        const compression = Math.max(20 * m * g, 3 * carries), shear = 5 * m * g;
        s.addJoint({ a, b, at, compression, tension: shear, shear, torque: shear * S / 2, give: 0.6, bend: 0.25 });
        joints++;
    };
    for (let y = 0; y < NY; y++)
        for (let z = 0; z < NZ; z++)
            for (let x = 0; x < NX; x++) {
                const p = at0[(y * NZ + z) * NX + x], above = (NY - y) * m * g;
                if (y === 0) join(s.ground, id(x, y, z), [p[0], 0, p[2]], above);
                else join(id(x, y - 1, z), id(x, y, z), [p[0], p[1] - S / 2, p[2]], above);
                if (x > 0) join(id(x - 1, y, z), id(x, y, z), [p[0] - S / 2, p[1], p[2]], 0);
                if (z > 0) join(id(x, y, z - 1), id(x, y, z), [p[0], p[1], p[2] - S / 2], 0);
            }
    const blockY = S / 2 + 8 * S;
    const block = s.addBox({ position: [0.7, blockY, NZ * S / 2 + 6], half: [1.7, 2.6, 1.5], mass: 40000, velocity: [0, 0, -40] });
    const steps = [];
    let maxAwake = 0, slowest = 40;
    for (let i = 0; i < 180; i++) {
        s.step(1 / 60);
        const c = s.counts;
        steps.push(c.stepMs);
        maxAwake = Math.max(maxAwake, c.awake);
        if (i < 20) slowest = Math.min(slowest, Math.abs(s.velocity(block)[2]));
    }
    // How far the struck face went in: the face sections of storeys 7 to 9 in the block's columns.
    let dent = 0;
    for (const x of [2, 3])
        for (const y of [7, 8, 9]) {
            const k = (y * NZ + (NZ - 1)) * NX + x;
            dent = Math.max(dent, at0[k][2] - s.pose(ids[k])[2]);
        }
    const c = s.counts;
    let moved = 0, gave = 0, maxSlip = 0, maxTurn = 0;
    const P = s.poses();
    for (let i = 0; i < ids.length; i++) {
        const o = ids[i] * 7;
        if (Math.hypot(P[o] - at0[i][0], P[o + 1] - at0[i][1], P[o + 2] - at0[i][2]) > 0.25) moved++;
    }
    for (let j = 0; j < joints; j++) {
        const st = s.joint(j);
        if (st.slip > 0.01 || st.turn > 0.01) gave++;
        maxSlip = Math.max(maxSlip, st.slip);
        maxTurn = Math.max(maxTurn, st.turn);
    }
    const bp = s.pose(block), bv = s.velocity(block);
    const top = P[id(2, NY - 1, 2) * 7 + 1] - at0[(NY - 1) * NX * NZ + 2 * NX + 2][1];
    steps.sort((a, b) => a - b);
    const mean = steps.reduce((a, b) => a + b, 0) / steps.length;
    console.log(`TOWER ${ids.length} sections, ${joints} joints: ${c.broken} broken, ${gave} gave (slip up to ${maxSlip.toFixed(2)} m, turn ${maxTurn.toFixed(2)} rad), ${moved} moved over 25 cm, ${maxAwake} awake at most, ${c.awake} awake now`);
    console.log(`TOWER the face dented ${dent.toFixed(2)} m in; the block slowed to ${slowest.toFixed(1)} m/s, now at z ${bp[2].toFixed(1)} (the face at z ${(NZ * S / 2).toFixed(1)}), ${Math.hypot(bv[0], bv[1], bv[2]).toFixed(1)} m/s; the top ${top.toFixed(2)} m from where it stood`);
    console.log(`TOWER step: mean ${mean.toFixed(2)} ms, median ${steps[steps.length >> 1].toFixed(2)}, worst ${steps[steps.length - 1].toFixed(2)}; last collide ${c.collideMs.toFixed(2)} solve ${c.solveMs.toFixed(2)}, ${c.contacts} contacts`);
    assert(gave > 0, 'the joints about the strike gave');
    assert(slowest < 5, 'the block was stopped');
    assert(dent > 0.25, 'the face it struck is dented in');
    assert(Math.abs(top) < 0.5, 'the tower stands');
    s.destroy();
    console.log('PASS a tower struck');
}
