// bro.creature with weight: a four-legged creature given a body in a bro.dynamics world (makeBody) stands on its own feet,
// walks where its rig walks, and its skin is posed from its bodies. Exercises src/scene/creature/creature_body.cpp and
// src/bronze_host/native_creature_body.cpp.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '64');
canvas.setAttribute('height', '64');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    // A deer's frame, simplified (as in test_creature.js): spine, neck, head, tail; four legs of three segments and a hoof.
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
    // Each bone's flesh runs from it to the next bone down its line; a hoof's, a hand down to the ground.
    const parts = [{ a: bones[0][1], b: bones[1][1], ra: 0.2, rb: 0.2, flat: 0.75, bone: 0 }];
    parts.push({ a: bones[1][1], b: bones[2][1], ra: 0.12, rb: 0.08, bone: 1 }, { a: bones[2][1], b: bones[3][1], ra: 0.07, rb: 0.06, bone: 2 },
        { a: bones[3][1], b: [0, 1.4, 0.85], ra: 0.06, rb: 0.04, bone: 3 }, { a: bones[4][1], b: [0, 0.8, -0.9], ra: 0.04, rb: 0.02, bone: 4 });
    for (const g of legs) {
        g.bones.forEach((b, k) => {
            const p = bones[b][1], q = k < 3 ? bones[g.bones[k + 1]][1] : [p[0], 0.02, p[2] + 0.05];
            parts.push({ a: p, b: q, ra: 0.05 - 0.007 * k, rb: 0.045 - 0.007 * k, bone: b });
        });
    }

    const B = bones.length, inverse = new Float32Array(16 * B);
    bones.forEach(([, at], i) => { for (const d of [0, 5, 10, 15]) inverse[16 * i + d] = 1; for (const j of [0, 1, 2]) inverse[16 * i + 12 + j] = -at[j]; });
    const mesh = new Mesh({ positions: Float32Array.of(0, 0, 0, 0.01, 0, 0, 0, 0.01, 0), normals: Float32Array.of(0, 0, 1, 0, 0, 1, 0, 0, 1), indices: Uint32Array.of(0, 1, 2) });
    const skin = new SkinData({ boneWeights: Float32Array.of(1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0), boneIndices: new Uint32Array(12), inverseBindMatrices: inverse, boneCount: B });
    const c = scene.createCreature({
        name: 'deer', mesh, skin, bones, legs, at: [0, 0], yaw: 0, step: 'manual',
        // (A hind and then the fore of its other side: a foot down each side all the time.)
        gaits: [{ name: 'walk', speed: 0, duty: 0.66, phases: [0, 0.75, 0.5, 0.25], lift: 0.07, fold: 0.75, stride: [0.9, 0.15] }],
    });

    const w = bro.dynamics.createWorld({ workers: 1 });
    w.contactHertz = 120;
    w.addBox({ position: [0, -0.5, 0], half: [100, 0.5, 100], mass: 0, friction: 1 });
    assert(c.body === null, 'without makeBody it has no body');
    let threw = false;
    try { c.move(1 / 120); } catch (e) { threw = e instanceof TypeError; }
    assert(threw, 'move() without a body is refused');

    c.makeBody(w, { parts, mass: 60, ride: ['tail'] });
    const info = c.body;
    assert(info && Math.abs(info.mass - 60) < 1e-3, `makeBody: it weighs what it is told (${info && info.mass})`);
    assert(info.bodies.length === B && info.bodies[4] === -1 && info.bodies.filter((b) => b >= 0).length === B - 1,
        `makeBody: a body a bone, but the tail rides (${info.bodies})`);

    const DT = 1 / 120, chest = 1;
    const run = (secs) => { for (let k = 0; k * DT < secs; k++) { c.move(DT); w.step(DT, 8); c.follow(); } };
    const y0 = c.boneWorld(chest)[13];

    // ── stands: it settles under its weight, but hardly, and keeps its trunk where its rig has it ──
    run(3);
    const sag = y0 - c.boneWorld(chest)[13], err = Math.hypot(...c.body.trunkError);
    assert(Math.abs(sag) < 0.03, `stands: its chest sags ${(sag * 100).toFixed(1)} cm`);
    assert(err < 0.05, `stands: its trunk ${(err * 57.3).toFixed(1)} degrees from its rig's`);
    for (let l = 0; l < 4; l++) {
        const hy = c.boneWorld(legs[l].bones[3])[13];
        assert(Math.abs(hy - 0.1) < 0.03, `stands: hoof ${l} on the ground (${hy.toFixed(3)})`);
    }

    // ── walks: it goes where its rig goes, and stays up ──
    c.going = 1.0;
    c.footfalls();
    const falls = [];
    for (let k = 0; k * DT < 4; k++) { c.move(DT); w.step(DT, 8); c.follow(); falls.push(...c.footfalls()); }
    // Its footfalls are its hooves' contacts: each set down, coming down as it does, down and lifted by turns.
    for (let l = 0; l < 4; l++) {
        const mine = falls.filter((f) => f.leg === l), downs = mine.filter((f) => f.kind === 'down');
        assert(downs.length >= 2, `walks: hoof ${l} is set down (${downs.length} times)`);
        // (A sound measure, not a soft one: this deer's servos set its hooves down at up to 5 m/s walking.)
        assert(downs.every((f) => f.hit >= 0 && f.hit < 8), `walks: hoof ${l} comes down at ${downs.map((f) => f.hit.toFixed(2)).join(', ')} m/s`);
        assert(mine.every((f, i) => i === 0 || f.kind !== mine[i - 1].kind), `walks: hoof ${l} is down and lifted by turns`);
    }
    assert(falls.some((f) => f.hit > 0.01), 'walks: its footfalls carry how hard they came down');
    const m = c.boneWorld(chest);
    assert(m[14] > 2.5, `walks: it goes on (${m[14].toFixed(2)} m)`);
    assert(Math.abs(m[14] - (c.z + 0.3)) < 0.25, `walks: its body keeps with its rig (${m[14].toFixed(2)}, rig ${c.z.toFixed(2)})`);
    assert(m[13] > 0.8, `walks: it stays up (chest at ${m[13].toFixed(2)})`);
    assert(c.body.assist === 0 && c.body.assistMean === 0, `walks: no hand holds it up (${c.body.assistMean})`);

    // ── standing on its legs' springs, held upright only through its feet ──
    const d = scene.createCreature({ name: 'deer2', mesh, skin, bones, legs, at: [5, 0], yaw: 0, step: 'manual',
        gaits: [{ name: 'walk', speed: 0, duty: 0.66, phases: [0, 0.75, 0.5, 0.25], lift: 0.07, fold: 0.75, stride: [0.9, 0.15] }] });
    d.makeBody(w, { parts, mass: 60, ride: ['tail'] });
    const dy0 = d.boneWorld(chest)[13];
    for (let k = 0; k * DT < 3; k++) { d.move(DT); w.step(DT, 8); d.follow(); }
    const m2 = d.body, dsag = dy0 - d.boneWorld(chest)[13], derr = Math.hypot(...m2.trunkError);
    assert(Math.abs(dsag) < 0.03, `motor: stands, its chest sagging ${(dsag * 100).toFixed(1)} cm`);
    assert(derr < 0.05, `motor: its trunk ${(derr * 57.3).toFixed(1)} degrees from its rig's`);
    // (They push past it, its servos holding back the rest: standing, a fox's push 1.5 times its weight, this deer's 1.1,
    // a horse's 1.3.)
    const carried = m2.legForce.reduce((a, b) => a + b, 0);
    assert(m2.legForce.length === 4 && carried > 0.95 * 60 * 9.81 && carried < 1.6 * 60 * 9.81,
        `motor: its legs' springs carry its weight (${m2.legForce.map((v) => v.toFixed(0)).join('/')} N)`);
    // (A leg's spring carries its share at its own length: none stretched past it, none given more than 3 cm.)
    assert(m2.legStretch.every((s) => s < 0.002 && s > -0.03), `motor: no leg stretched, none given far under it (${m2.legStretch.map((s) => (s * 100).toFixed(1)).join('/')} cm)`);
    assert(m2.rightingMean >= 0 && m2.rightingMean < 0.05 * 60 * 9.81 * 0.8, `motor: righting it standing takes little (${m2.rightingMean.toFixed(2)} N m)`);

    // ── Recover: knocked off its feet from the side, it lies, rolls onto its belly and gets up ──
    {
        const m = d.boneWorld(chest);
        w.applyImpulse(d.body.bodies[chest], [120, 0, 0], [m[12], m[13] + 0.05, m[14]]);
        let wentDown = false;
        for (let k = 0; k * DT < 12 && !(wentDown && d.body.recovering === 0); k++) {
            d.move(DT); w.step(DT, 8); d.follow();
            wentDown ||= d.body.fallen;
        }
        const r = d.body;
        assert(wentDown && r.falls >= 1, `recover: the blow knocks it down (falls ${r.falls})`);
        assert(r.getUps >= 1 && r.recovering === 0, `recover: it gets up (${r.getUps} get-ups, phase ${r.recovering})`);
        // How long it takes to be upright again is another matter on each processor: a fall is chaotic. It stands once it has for half a second,
        // on its legs and not lying (lying it is 80 degrees over): after one fall in eight it stands somewhat askew, up to 10 degrees, and stays so.
        let up = 0, tilt = 0;
        const stands = () => !d.body.fallen && up > dy0 - 0.13 && tilt < 0.2;
        for (let k = 0, stood = 0; k * DT < 10 && stood < 0.5; k++) {
            d.move(DT); w.step(DT, 8); d.follow();
            up = d.boneWorld(chest)[13]; tilt = Math.hypot(d.body.trunkError[0], d.body.trunkError[2]);
            stood = stands() ? stood + DT : 0;
        }
        assert(stands(),`recover: and stands (chest ${up.toFixed(2)} of ${dy0.toFixed(2)}, ${(tilt * 57.3).toFixed(0)} degrees off)`);
    }

    // ── no legs (a snake, 1.2 m, 1 kg): it lies still, and asked to go, its bends run down it and its scales drive it on ──
    {
        // (Rooted at its head: each bone's body runs from it toward one child, so a root partway along it leaves the
        // stretch from it to its next bone forward without one.)
        const N = 16, SEG = 0.075, R = 0.02, ROOT = 0, at = (i) => [0, R, 20 + (ROOT - i) * SEG];
        const sb = [[`s${ROOT}`, at(ROOT), -1]];
        for (let i = ROOT - 1; i >= 0; i--) sb.push([`s${i}`, at(i), sb.length - 1]);
        for (let i = ROOT + 1; i < N; i++) sb.push([`s${i}`, at(i), i === ROOT + 1 ? 0 : sb.length - 1]);
        const of = (i) => sb.findIndex(([n]) => n === `s${i}`);
        const sparts = [];
        for (let i = 0; i < N; i++) sparts.push({ bone: of(i), a: at(i), b: at(i + 1), ra: R, rb: R });
        const SB = sb.length, sinv = new Float32Array(16 * SB);
        sb.forEach(([, p], i) => { for (const d of [0, 5, 10, 15]) sinv[16 * i + d] = 1; for (const j of [0, 1, 2]) sinv[16 * i + 12 + j] = -p[j]; });
        const sskin = new SkinData({ boneWeights: Float32Array.of(1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0), boneIndices: new Uint32Array(12), inverseBindMatrices: sinv, boneCount: SB });
        const s = scene.createCreature({ name: 'snake', mesh, skin: sskin, bones: sb, legs: [], at: [20, 0], yaw: 0, step: 'manual' });
        s.makeBody(w, { parts: sparts, mass: 1 });
        const runS = (secs) => { for (let k = 0; k * DT < secs; k++) { s.move(DT); w.step(DT, 8); s.follow(); } };
        const p0 = s.boneWorld(0);
        runS(2);
        const p1 = s.boneWorld(0);
        assert(Math.hypot(p1[12] - p0[12], p1[14] - p0[14]) < 0.01 && p1[13] < 0.03, `no legs: it lies still (moved ${(Math.hypot(p1[12] - p0[12], p1[14] - p0[14]) * 100).toFixed(1)} cm, ${p1[13].toFixed(3)} m up)`);
        s.going = 0.3;
        let high = 0;
        for (let k = 0; k * DT < 8; k++) { s.move(DT); w.step(DT, 8); s.follow(); for (let b = 0; b < SB; b++) high = Math.max(high, s.boneWorld(b)[13]); }
        const p2 = s.boneWorld(0);
        // (Its way: 1.5 m in 8 s, 0.18 m/s of 0.3 once under way, its wave slipping back over the ground.)
        assert(p2[14] - p1[14] > 1.0, `no legs: it goes on (${(p2[14] - p1[14]).toFixed(2)} m in 8 s)`);
        assert(Math.abs(p2[12] - p1[12]) < 0.3, `no legs: it keeps to its way (${(p2[12] - p1[12]).toFixed(2)} m across)`);
        assert(high < 0.05, `no legs: it stays on the ground (highest ${high.toFixed(3)} m)`);
    }
}
