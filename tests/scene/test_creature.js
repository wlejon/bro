// bro.creature: a four-legged creature walked by the engine's rig over a
// sloping Ground. Its body comes from bro.creature.flesh; it goes at the speed
// it is told, every foot that stands stays where it was set, each hoof is set
// on the ground, the knees bend the way they bend at rest, poses turn the
// bones they name, and a definition that does not hold together is refused.
// Exercises src/scene/creature/ and src/bronze_host/native_creature*.cpp.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '64');
canvas.setAttribute('height', '64');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    // A deer's frame, simplified: spine, neck, head, tail; four legs of three segments and a hoof.
    const bones = [
        ['pelvis', [0, 0.95, -0.45], -1], ['chest', [0, 0.95, 0.3], 0], ['neck', [0, 1.05, 0.45], 1],
        ['head', [0, 1.45, 0.7], 2], ['tail', [0, 1.0, -0.7], 0],
    ];
    const FORE = [[0.1, 0.9, 0.34], [0.11, 0.66, 0.26], [0.1, 0.38, 0.31], [0.1, 0.1, 0.3]];
    const HIND = [[0.1, 0.93, -0.55], [0.12, 0.69, -0.42], [0.1, 0.46, -0.7], [0.1, 0.1, -0.65]];
    const legs = [];
    for (const [line, side, fore] of [[HIND, 1, false], [FORE, 1, true], [HIND, -1, false], [FORE, -1, true]]) {
        const first = bones.length;
        line.forEach(([x, y, z], k) => bones.push([`leg${legs.length}.${k}`, [x * side, y, z], k ? first + k - 1 : (fore ? 1 : 0)]));
        legs.push({ bones: [0, 1, 2, 3].map((k) => first + k), lean: fore ? 1 : 0.8, fold: fore ? 1 : -0.35, slide: fore ? 0.08 : 0.05, fore });
    }
    const parts = [];
    for (let i = 1; i < bones.length; i++) {
        const p = bones[i][2];
        if (p >= 0) parts.push({ a: bones[p][1], b: bones[i][1], ra: 0.05, rb: 0.04, bone: i });
    }
    parts.push({ a: bones[0][1], b: bones[1][1], ra: 0.2, rb: 0.2, flat: 0.75, bone: 0 });

    // ── flesh ────────────────────────────────────────────────────────────
    const body = bro.creature.flesh(parts, { cell: 0.02, melt: 0.015, share: 0.03 });
    const nv = body.positions.length / 3;
    assert(nv > 500, `flesh: a surface (${nv} vertices)`);
    assert(body.normals.length === 3 * nv && body.weights.length === 4 * nv && body.bones.length === 4 * nv, 'flesh: a normal and four weights a vertex');
    assert(body.indices.length > 0 && body.indices.length % 3 === 0, 'flesh: triangles');
    let worstSum = 0;
    for (let v = 0; v < nv; v++) worstSum = Math.max(worstSum, Math.abs(body.weights[4 * v] + body.weights[4 * v + 1] + body.weights[4 * v + 2] + body.weights[4 * v + 3] - 1));
    assert(worstSum < 1e-4, `flesh: each vertex's weights sum to 1 (off by ${worstSum})`);
    let threw = false;
    try { bro.creature.flesh(parts, { cell: 0.0005 }); } catch (e) { threw = e instanceof RangeError; }
    assert(threw, 'flesh: a grid too fine for the parts is refused');
    {
        // A hold that reaches across the gap between the hind legs takes skin from one to the other; given the bones' parents, none
        // does below the hips (the pelvis's own skin goes with both hips, as it should).
        const sideOf = (b) => (/^leg0\.[123]$/.test(bones[b][0]) ? 1 : /^leg2\.[123]$/.test(bones[b][0]) ? -1 : 0);
        const crossed = (m) => { let k = 0; for (let v = 0; v < m.positions.length / 3; v++) { const s = new Set(); for (let j = 0; j < 4; j++) if (m.weights[4 * v + j] > 0.01) s.add(sideOf(m.bones[4 * v + j])); if (s.has(1) && s.has(-1)) k++; } return k; };
        const wide = { cell: 0.02, melt: 0.015, share: 0.15 }, loose = crossed(bro.creature.flesh(parts, wide)), kept = crossed(bro.creature.flesh(parts, { ...wide, parents: bones.map(([, , p]) => p) }));
        assert(loose > 0 && kept === 0, `flesh: given parents, no skin is held by both hind legs (${loose} without them, ${kept} with)`);
    }

    {
        // Two parts end to end, 0.2 m high all along, 0.2 wide at one end and 0.6 at the other: how wide the body is at z.
        const at = (z, flats) => {
            const [p, q, r] = flats, m = bro.creature.flesh([{ bone: 0, a: [0, 0, 0], b: [0, 0, 0.5], ra: 0.1, rb: 0.1, flat: p, flatb: q }, { bone: 0, a: [0, 0, 0.5], b: [0, 0, 1], ra: 0.1, rb: 0.1, flat: q, flatb: r }], { cell: 0.02, melt: 0.002, share: 0.03 });
            let most = 0; for (let i = 0; i < m.positions.length; i += 3) if (Math.abs(m.positions[i + 2] - z) < 0.02) most = Math.max(most, m.positions[i]);
            return most;
        };
        for (const [z, wide] of [[0.1, 0.12], [0.25, 0.15], [0.5, 0.2], [0.75, 0.25], [0.9, 0.28]]) assert(Math.abs(at(z, [1, 2, 3]) - wide) < 0.012, `flesh: flatb widens it evenly (${at(z, [1, 2, 3]).toFixed(3)} for ${wide} at ${z})`);
        // Ten parts end to end, all 0.1 m round: how much thicker the body is at its thickest than at its thinnest, along its middle.
        const uneven = (run) => {
            const m = bro.creature.flesh(Array.from({ length: 10 }, (_, i) => ({ bone: 0, run, a: [0, 0, 0.1 * i], b: [0, 0, 0.1 * (i + 1)], ra: 0.1, rb: 0.1 })), { cell: 0.01, melt: 0.02, share: 0.03 });
            let lo = 9, hi = 0; for (let i = 0; i < m.positions.length; i += 3) if (Math.abs(m.positions[i + 2] - 0.5) < 0.2) { const r = Math.hypot(m.positions[i], m.positions[i + 1]); lo = Math.min(lo, r); hi = Math.max(hi, r); }
            return hi - lo;
        };
        assert(uneven(1) < 0.0015 && uneven(1) < 0.5 * uneven(0), `flesh: a run does not swell where its parts meet (${uneven(1).toFixed(4)}, apart ${uneven(0).toFixed(4)})`);
        // A horn curved a quarter round in ten parts, thinning: how far its skin's facing turns from that of a smooth one's, at most, along its outer side.
        const crease = (run) => {
            const R = 0.6, at = (k) => [0, R * Math.sin(k * Math.PI / 20), R * Math.cos(k * Math.PI / 20)], thick = (k) => 0.2 - 0.016 * k;
            const m = bro.creature.flesh(Array.from({ length: 10 }, (_, i) => ({ bone: 0, run, a: at(i), b: at(i + 1), ra: thick(i), rb: thick(i + 1) })), { cell: 0.01, melt: 0.01, share: 0.03 });
            const lean = []; for (let i = 0; i < m.positions.length; i += 3) { const [x, y, z] = m.positions.subarray(i, i + 3), a = Math.atan2(y, z), r = Math.hypot(y, z); if (Math.abs(x) < 0.02 && r > R && a > 0.3 && a < 1.25) lean.push((Math.atan2(m.normals[i + 1], m.normals[i + 2]) - a) * 180 / Math.PI); }
            return Math.max(...lean) - Math.min(...lean);
        };
        assert(crease(1) < 0.6 * crease(0), `flesh: a run that curves and thins has no crease at its joins (its facing varies ${crease(1).toFixed(1)} degrees, apart ${crease(0).toFixed(1)})`);
        assert(Math.abs(at(0.25, [2, undefined, 2]) - 0.2) < 0.012, 'flesh: without flatb it is as wide all along');
    }

    const inverse = new Float32Array(16 * bones.length);
    bones.forEach(([, at], i) => { for (const d of [0, 5, 10, 15]) inverse[16 * i + d] = 1; for (const j of [0, 1, 2]) inverse[16 * i + 12 + j] = -at[j]; });
    const mesh = new Mesh({ positions: body.positions, normals: body.normals, indices: body.indices });
    const skin = new SkinData({ boneWeights: body.weights, boneIndices: body.bones, inverseBindMatrices: inverse, boneCount: bones.length });

    // ── ground: a slope rising toward +Z and to the left ─────────────────
    const landAt = (x, z) => 0.12 * z + 0.05 * x + 0.03 * Math.sin(x * 1.3) * Math.cos(z * 0.9);
    const ground = new bro.creature.Ground();
    const n = 161, cell = 0.25, x0 = -20, z0 = -10, h = new Float32Array(n * n);
    for (let j = 0; j < n; j++) for (let i = 0; i < n; i++) h[j * n + i] = landAt(x0 + i * cell, z0 + j * cell);
    ground.set('slope', x0, z0, cell, n, n, h);
    assert(ground.patches === 1, 'ground: one grid');
    assert(Math.abs(ground.heightAt(1.3, 2.1) - landAt(1.3, 2.1)) < 0.01, 'ground: reads the land back');

    const def = {
        name: 'beast', mesh, skin, bones, legs, ground, at: [0, 0], yaw: 0, step: 'manual',
        gaits: [
            { name: 'walk', speed: 0, duty: 0.66, phases: [0, 0.25, 0.5, 0.75], lift: 0.07, fold: 0.75, stride: [0.9, 0.15] },
            { name: 'trot', from: 1.6, speed: 2.4, duty: 0.45, phases: [0, 0.5, 0.5, 0], lift: 0.16, fold: 1.25, stride: [1.2, 0.32] },
        ],
        poses: [
            { name: 'down', ease: 0, bones: [{ bone: 'neck', rot: [0.9, 0, 0] }, { bone: 'head', rot: [0.4, 0, 0] }] },
            { name: 'trotting', follow: { gait: 'trot' }, ease: 0, bones: [{ bone: 'head', rot: [-0.2, 0, 0] }] },
        ],
        look: { bones: ['neck', 'head'], share: [0.5, 0.5] },
        springs: [{ bone: 'tail', tip: [0, 0.8, -0.75] }],
        twitches: [{ bone: 'tail', amp: [0, 0.5, 0] }],
    };
    const c = scene.createCreature(def);
    assert(c instanceof bro.creature.Creature, 'createCreature gives a Creature');
    assert(c.node && c.node.boneCount === bones.length, 'it has a skinned node with its bones');

    const at = (m) => [m[12], m[13], m[14]];
    const footBone = (l) => legs[l].bones[3];
    // Standing: each hoof's bone on the ground at its rest height.
    for (let l = 0; l < 4; l++) {
        const p = at(c.boneWorld(footBone(l)));
        assert(Math.abs(p[1] - (landAt(p[0], p[2]) + 0.1)) < 0.03, `standing: hoof ${l} at ${p[1].toFixed(3)} over ground ${landAt(p[0], p[2]).toFixed(3)}`);
    }

    // ── a spring's stop: toward the rump no further than `most`, behind as it likes ──
    {
        const swung = (more) => {
            const b = scene.createCreature({ ...def, name: 'swing', twitches: [], springs: [{ ...def.springs[0], stiffness: 40, damping: 3, ...more }] });
            const tail = bones.findIndex((k) => k[0] === 'tail'), up = bones[tail][2];
            const arm = [0, 1, 2].map((k) => def.springs[0].tip[k] - bones[tail][1][k]), len = Math.hypot(...arm), turn = (m, v) => [0, 1, 2].map((r) => m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2]);
            let ahead = 0, behind = 0; const path = [];
            for (let s = 0; s < 240; s++) {
                b.going = s < 120 ? 3 : 0; b.step(1 / 60);
                const T = b.boneWorld(tail), P = b.boneWorld(up), is = turn(T, arm), was = turn(P, arm), fwd = turn(P, [0, 0, 1]), dot = (p, q) => p[0] * q[0] + p[1] * q[1] + p[2] * q[2];
                const off = dot(fwd, was) / (len * len), n = fwd.map((v, k) => v - was[k] * off), c = dot(is, n) / (len * Math.hypot(...n)); path.push(c);
                ahead = Math.max(ahead, Math.asin(Math.min(1, c))); behind = Math.max(behind, -Math.asin(Math.max(-1, c)));
            }
            b.node.destroy(); return { ahead, behind, path };
        };
        const free = swung({}), none = swung({ most: 0, toward: [0, 0, 1] }), stop = swung({ most: 0.1, toward: [0, 0, 1] }), both = swung({ most: 0.1 });
        assert(free.ahead > 0.15 && free.behind > 0.15, `spring: without a stop it swings far (${free.ahead.toFixed(3)} ahead, ${free.behind.toFixed(3)} behind)`);
        assert(free.path.every((c, k) => c === none.path[k]), 'spring: most 0 is no stop');
        assert(stop.ahead < 0.102 && stop.behind > 0.15, `spring: it stops ahead and swings behind (${stop.ahead.toFixed(3)}, ${stop.behind.toFixed(3)})`);
        assert(both.ahead < 0.102 && both.behind < 0.102, `spring: it stops every way (${both.ahead.toFixed(3)}, ${both.behind.toFixed(3)})`);
    }

    // ── a short bone at a full gallop: further in a frame than it is long, it trails as in finer steps ──
    {
        const tail = bones.findIndex((k) => k[0] === 'tail'), root = bones[tail][1], arm = [0, 1, 2].map((k) => 0.1 * (def.springs[0].tip[k] - root[k])), len = Math.hypot(...arm);
        const trails = (dt) => {
            const b = scene.createCreature({ ...def, name: 'short', twitches: [], springs: [{ bone: 'tail', tip: root.map((v, k) => v + arm[k]), stiffness: 300, damping: 12, drag: 1 }] });
            let ways = [0, 0, 0], n = 0, t = 0;
            for (let s = 0; s * dt < 4; s++) { b.going = 15; b.step(dt); t += dt; if (t > 2) { const m = b.boneWorld(tail); for (let r = 0; r < 3; r++) ways[r] += (m[r] * arm[0] + m[4 + r] * arm[1] + m[8 + r] * arm[2]) / len; n++; } }
            const speed = b.speed; b.node.destroy(); return { speed, way: ways.map((v) => v / n) };
        };
        const fine = trails(1 / 480), coarse = trails(1 / 30), apart = Math.hypot(...fine.way.map((v, k) => v - coarse.way[k]));
        assert(coarse.speed / 30 > len, `short spring: it goes further in a frame (${(coarse.speed / 30).toFixed(3)} m) than it is long (${len.toFixed(3)} m)`);
        assert(apart < 0.15, `short spring: in frames of 1/30 s it hangs as in fine steps (${coarse.way.map((v) => v.toFixed(2))} against ${fine.way.map((v) => v.toFixed(2))})`);
    }

    // ── walk: it goes as told, and a standing foot stays put ─────────────
    const dt = 1 / 60;
    c.going = 1.0;
    let slip = 0, lifts = 0, downs = 0, worstHoof = 0;
    let was = c.feet.map((f) => ({ at: [...f.at], lifted: f.lifted }));
    for (let s = 0; s < 240; s++) {
        c.step(dt);
        const now = c.feet;
        for (let l = 0; l < 4; l++) {
            if (!was[l].lifted && !now[l].lifted) slip = Math.max(slip, Math.hypot(now[l].at[0] - was[l].at[0], now[l].at[2] - was[l].at[2]));
            if (!now[l].lifted) {
                const p = at(c.boneWorld(footBone(l)));
                const off = Math.abs(p[1] - (landAt(p[0], p[2]) + 0.1));
                worstHoof = Math.max(worstHoof, off);
            }
        }
        for (const f of c.footfalls()) { if (f.kind === 'lift') lifts++; else downs++; }
        was = now.map((f) => ({ at: [...f.at], lifted: f.lifted }));
    }
    assert(Math.abs(c.speed - 1) < 0.01, `walk: comes to its speed (${c.speed})`);
    assert(c.z > 3 && Math.abs(c.x) < 0.01, `walk: goes its way, +Z (${c.x.toFixed(2)}, ${c.z.toFixed(2)})`);
    assert(slip < 1e-4, `walk: a standing foot stays where it was set (slipped ${slip})`);
    assert(lifts >= 8 && Math.abs(lifts - downs) <= 4, `walk: it steps (${lifts} lifts, ${downs} set down)`);
    assert(worstHoof < 0.03, `walk: a standing hoof is on the ground (off by ${worstHoof.toFixed(3)} m)`);
    assert(c.pitch < -0.05, `walk: up the slope it leans back (pitch ${c.pitch.toFixed(3)})`);
    assert(Math.abs(c.y - landAt(c.x, c.z)) < 0.1, `walk: it stands on the land (${c.y.toFixed(3)} at ${landAt(c.x, c.z).toFixed(3)})`);

    // Knees: a fore one bends back, a hind one on (the ways they bend at rest).
    const knee = (l) => {
        const [hip, kn, hock] = legs[l].bones.slice(0, 3).map((b) => at(c.boneWorld(b)));
        const way = [Math.sin(c.yaw), 0, Math.cos(c.yaw)], t = 0.5;
        const mid = [hip[0] + (hock[0] - hip[0]) * t, hip[1] + (hock[1] - hip[1]) * t, hip[2] + (hock[2] - hip[2]) * t];
        return (kn[0] - mid[0]) * way[0] + (kn[2] - mid[2]) * way[2];
    };
    for (let l = 0; l < 4; l++) {
        const k = knee(l);
        assert(legs[l].fore ? k < 0 : k > 0, `knee ${l} (${legs[l].fore ? 'fore' : 'hind'}) bends ${legs[l].fore ? 'back' : 'on'}: ${k.toFixed(3)}`);
    }

    // ── trot, and the pose that follows it ───────────────────────────────
    c.going = 3;
    for (let s = 0; s < 180; s++) c.step(dt);
    assert(c.gait > 0.95, `trot: in its second gait (${c.gait.toFixed(2)})`);
    assert(c.poseWeight('trotting') > 0.95, `trot: the pose that follows the trot is taken (${c.poseWeight('trotting').toFixed(2)})`);

    // ── bro.eye.gait: walking, then trotting and turning on the slope, its
    // feet keep where they are set, on the ground, and nothing jitters ──
    const gait = bro.eye.gait(c, { steps: 480, dt, step: (k, h) => { c.going = k < 240 ? 1 : 3; c.turn = k < 360 ? 0 : 0.5; c.step(h); } });
    const legStr = gait.legs.map((l) => `${l.leg}: ${l.stances} slip ${l.slipMax.toFixed(4)} sink ${l.sinkMax.toFixed(3)} float ${l.floatMax.toFixed(3)}`).join('; ');
    assert(gait.legs.length === 4 && gait.legs.every((l) => l.stances >= 3), `gait: every leg steps (${legStr})`);
    assert(gait.ok, `gait: its feet keep (${legStr}; ${JSON.stringify(gait.issues)})`);
    // Round a tight bend at a walk, a standing foot keeps pointing where it was set down: turned with its body, its toe slides round.
    const bend = bro.eye.gait(c, { steps: 240, dt, step: (k, h) => { c.going = 1; c.turn = 0.8; c.step(h); } });
    assert(bend.legs.every((l) => l.stances >= 2 && l.slipMax < 0.01), `gait: no foot spins where it stands (${bend.legs.map((l) => `${l.stances} ${l.slipMax.toFixed(4)}`).join('; ')})`);
    // (And it sees a foot that does not: one held up off the ground as it stands.)
    c.going = 0; c.turn = 0;
    for (let s = 0; s < 60; s++) c.step(dt);
    const lifted = bro.eye.gait(c, { steps: 30, dt, step: (k, h) => { c.footRaise(0, 0.05); c.step(h); } });
    c.footRaise(0, 0);
    assert(lifted.legs[0].floatMax === 0 && lifted.ok, `gait: a foot the app holds up is not counted as standing (${lifted.legs[0].floatMax})`);
    // Stopped, wherever in its stride and out of whichever gait, it sets its feet under it and then leaves them there: it does not tread on the spot.
    for (const [pace, on] of [[1, 97], [1, 118], [3, 90], [3, 107]]) {
        c.going = pace; for (let s = 0; s < on; s++) c.step(dt);
        c.going = 0; for (let s = 0; s < 240; s++) c.step(dt);
        let up = 0; for (let s = 0; s < 120; s++) { c.step(dt); up += c.feet.filter((f) => f.lifted).length; }
        assert(up === 0, `stopped from ${pace} m/s after ${on} steps, it stands still (feet up in ${up} of 480)`);
    }
    const jumpy = bro.eye.gait(c, { steps: 30, dt, step: (k, h) => { c.shift(k === 15 ? 0.3 : 0, 0); c.step(h); } });
    assert(!jumpy.ok && jumpy.popCount > 0, `gait: a jump is seen (${jumpy.popCount} pops, worst ${jumpy.worstBone})`);
    // Sliding while still standing at the end of the watch must also be caught.
    const sliding = bro.eye.gait(c, { steps: 20, dt, step: (k, h) => { c.place(c.x + 0.002, c.z, c.yaw); c.step(h); } });
    assert(!sliding.ok && sliding.legs.some((l) => l.slipMax > 0.01) && sliding.issues.some((i) => i.kind === 'slip'),
        `gait: active-stance slip is reported without needing a liftoff (${JSON.stringify(sliding.issues)})`);

    // ── turn: it goes round ──────────────────────────────────────────────
    c.going = 1; c.turn = 0.8;
    const yaw0 = c.yaw;
    for (let s = 0; s < 60; s++) c.step(dt);
    assert(Math.abs(c.yaw - yaw0 - 0.8) < 0.02, `turn: turns at its rate (${(c.yaw - yaw0).toFixed(3)})`);

    // ── stepBias: a foot in its swing is set down that much past its aim ─
    const across = (bias) => {
        c.turn = 0; c.going = 0; c.stepBias = [0, 0];
        c.place(20, 20, 0);
        c.step(dt); c.footfalls();
        c.going = 1; c.stepBias = bias;
        // (Each leg's last footfall, across: legs each side land on their own lines.)
        const last = [null, null, null, null];
        for (let s = 0; s < 180; s++) { c.step(dt); for (const f of c.footfalls()) if (f.kind === 'down' && s > 30) last[f.leg] = f.at[0] - 20; }
        return last;
    };
    const plain = across([0, 0]), biased = across([0.05, 0]);
    assert(plain.every((v) => v !== null) && biased.every((v) => v !== null), `stepBias: every leg steps (${plain}, ${biased})`);
    const aside = biased.map((v, l) => v - plain[l]);
    assert(aside.every((d) => Math.abs(d - 0.05) < 0.005), `stepBias: each foot comes down 5 cm aside (${aside.map((d) => (100 * d).toFixed(1)).join(', ')} cm)`);
    c.stepBias = [0, 0];
    assert(c.stepBias[0] === 0 && c.stepBias[1] === 0, 'stepBias: reads back');

    // ── pose and look ────────────────────────────────────────────────────
    c.going = 0; c.turn = 0;
    for (let s = 0; s < 120; s++) c.step(dt);
    const headUp = at(c.boneWorld('head'));
    c.pose('down', 1);
    c.step(dt);
    const headDown = at(c.boneWorld('head'));
    assert(headDown[1] < headUp[1] - 0.2, `pose: the head goes down (${headUp[1].toFixed(2)} to ${headDown[1].toFixed(2)})`);
    c.pose('down', 0);
    c.lookYaw = 1;
    for (let s = 0; s < 180; s++) c.step(dt);
    // (Its head's forward axis, against its own way.)
    const hm = c.boneWorld('head'), facing = Math.atan2(hm[8], hm[10]) - c.yaw;
    assert(Math.abs(facing - 1) < 0.1, `look: its head turns to its left by its gaze (${facing.toFixed(2)} rad)`);
    threw = false;
    try { c.pose('nothing', 1); } catch (e) { threw = e instanceof RangeError; }
    assert(threw, 'pose: one it has not is refused');

    // ── place, free drive, and down again ────────────────────────────────
    c.place(5, 5, 1.0);
    assert(Math.abs(c.x - 5) < 1e-5 && Math.abs(c.yaw - 1) < 1e-5 && c.speed === 0, 'place: stands it there');
    c.footfalls();
    c.setFree(5, 3, 5, 1.0);
    c.step(dt);
    assert(c.drive === 'free' && Math.abs(c.y - 3) < 1e-5, 'free: it is where it is put');
    c.drive = 'walk';
    c.step(dt);
    const landed = c.footfalls().filter((f) => f.kind === 'down').length;
    assert(landed === 4, `down again: every foot is set down (${landed})`);

    // ── the scene's tick steps one that is not manual ────────────────────
    const auto = scene.createCreature({ ...def, name: 'auto', step: 'scene', at: [-5, 0] });
    auto.going = 1;
    advanceTime(1000);
    assert(auto.z > 0.3, `scene step: the tick walks it (${auto.z.toFixed(2)})`);

    // ── stepped with a glide, its body goes to the new pose over that time ──
    // Turned a quarter round it is as long in x as it was in z, by its posed body's own points, once the time is over.
    const glider = scene.createCreature({ ...def, name: 'glider', step: 'manual', at: [-9, 0] });
    const long = () => { const { boundsMin: a, boundsMax: b } = bro.eye.form(scene, { focus: 'glider', render: false }).mass; return (b[0] - a[0]) / (b[2] - a[2]); };
    glider.step(1 / 60);
    const before = long();
    assert(before < 0.6, `glide: it stands along z at first (${before.toFixed(2)})`);
    glider.place(-9, 0, Math.PI / 2);
    glider.step(0.2, 0.2);
    assert(Math.abs(long() - before) < 0.01, `glide: the pose shown is the old one still (${long().toFixed(2)})`);
    advanceTime(400);
    assert(waitUntil(() => long() > 1 / 0.6), `glide: its body has come round (${long().toFixed(2)})`);
    glider.node.destroy();

    // ── one body, shared, at levels of detail ────────────────────────────
    // Two creatures drawing the same skinned geometry: each draws the level
    // its distance picks, posed by its own rig.
    const coarse = bro.creature.flesh(parts, { cell: 0.05, melt: 0.03, share: 0.03 });
    assert(coarse.positions.length < body.positions.length / 3, `levels: the coarse body is smaller (${coarse.positions.length / 3} vertices)`);
    const near = scene.createGeometry(mesh, { skin });
    const far = scene.createGeometry(new Mesh({ positions: coarse.positions, normals: coarse.normals, indices: coarse.indices }),
        { skin: new SkinData({ boneWeights: coarse.weights, boneIndices: coarse.bones, inverseBindMatrices: inverse, boneCount: bones.length }) });
    const lods = [{ geometry: near, maxDist: 12 }, { geometry: far }];
    const close = scene.createCreature({ ...def, mesh: undefined, skin: undefined, lods, name: 'close', at: [10, 0] });
    const away = scene.createCreature({ ...def, mesh: undefined, skin: undefined, lods, name: 'away', at: [10, 30] });
    scene.setCamera({ fov: 60, near: 0.1, far: 200, position: [14, 3, -2], target: [10, 1, 0] });
    close.going = away.going = 1;
    for (let i = 0; i < 30; i++) { close.step(1 / 30); away.step(1 / 30); }
    flush();
    assert(close.node.lodLevel === 0 && away.node.lodLevel === 1, `levels: near draws level 0, far level 1 (${close.node.lodLevel}, ${away.node.lodLevel})`);
    assert(close.node.skinReady && away.node.skinReady, 'levels: both draw skinned');
    assert(close.z > 0.5 && away.z > 30.5, `levels: each walks on its own rig (${close.z.toFixed(2)}, ${away.z.toFixed(2)})`);
    // A coat: shells drawn near, none far; none in the shadow or the ray world.
    const furred = scene.createCreature({ ...def, mesh: undefined, skin: undefined, lods, name: 'furred', at: [12, 0], coat: { length: 0.02, shells: 8, density: 200, maxDist: 10 } });
    furred.step(1 / 30);
    perf.drawCounts();
    flush();
    advanceTime(16);
    const shellsOf = () => perf.drawCounts().filter((e) => e.name === 'furred').reduce((m, e) => Math.max(m, e.instances), 0);
    assert(shellsOf() === 8, `coat: near, its 8 shells are drawn (${shellsOf()})`);
    furred.place(12, 60);
    furred.step(1 / 30);
    advanceTime(16);
    assert(shellsOf() <= 1, `coat: far, none (${shellsOf()})`);
    furred.node.destroy();
    let refusedSkin = false;
    try { scene.createGeometry(mesh, { skin: new SkinData({ boneWeights: coarse.weights, boneIndices: coarse.bones, boneCount: bones.length }) }); } catch (e) { refusedSkin = e instanceof TypeError; }
    assert(refusedSkin, 'levels: a skin that does not fit the mesh is refused');
    close.node.destroy();
    away.node.destroy();

    // ── refusals ─────────────────────────────────────────────────────────
    const refuse = (patch, what) => {
        let msg = '';
        try { scene.createCreature({ ...def, ...patch }); } catch (e) { msg = e instanceof TypeError ? e.message : ''; }
        assert(msg.length > 0, `refused: ${what} (${msg})`);
    };
    refuse({ legs: [{ bones: ['leg0.0', 'leg1.1', 'leg0.2', 'leg0.3'] }, ...legs.slice(1)] }, 'a leg whose bones do not hang one from the next');
    refuse({ gaits: [{ name: 'walk', duty: 0.6, phases: [0, 0.5] }] }, 'a gait without a phase for every leg');
    refuse({ poses: [{ name: 'p', bones: [{ bone: 'wing', rot: [1, 0, 0] }] }] }, 'a pose naming a bone it has not');
    refuse({ bones: [...bones, ['extra', [0, 0, 0], -1]] }, 'more bones than the skin has');
}
