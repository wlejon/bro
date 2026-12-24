// Bodies in water: what floats, how deep, which way up, how fast it goes and what waves do to it, by its shape.
const D = bro.dynamics;
const step = (w, n) => { for (let i = 0; i < n; i++) w.step(1 / 60); };
const world = (water) => { const w = D.createWorld({ gravity: [0, -9.81, 0] }); w.setWater({ height: 0, ...water }); return w; };
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a.toFixed(4)}, not ${b}`);
const heel = (p) => 2 * (p[4] * p[5] + p[6] * p[3]);   // (its sine)

// --- as deep as its weight asks, and then at rest ----------------------------------------------------------
{
    const w = world();
    const raft = w.addBox({ half: [1, 0.25, 1], mass: 600, position: [0, 0.4, 0] });        // 0.15 m of it
    const ball = w.addSphere({ radius: 0.1, mass: 500 * 4 / 3 * Math.PI * 0.001, position: [5, 0.1, 0] });
    const log = w.addCapsule({ radius: 0.2, halfHeight: 1, mass: 500 * Math.PI * 0.04 * (2 + 0.8 / 3), position: [10, 0.2, 0], rotation: [0, 0, 0.1, 1] });
    const stone = w.addBox({ half: [0.2, 0.2, 0.2], mass: 160, position: [15, 0, 0] });
    step(w, 1800);
    near(w.pose(raft)[1], 0.1, 0.002, 'the raft');
    near(w.pose(ball)[1], 0, 0.002, 'the ball half under');
    near(w.pose(log)[1], 0, 0.004, 'the log half under');
    const q = w.pose(log);
    assert(Math.abs(1 - 2 * (q[3] * q[3] + q[5] * q[5])) < 0.02, 'a log lies down');
    assert(w.pose(stone)[1] < -50, 'a stone sinks');
    w.removeBody(stone);
    step(w, 1800);
    assert(w.velocity(raft).every((v) => Math.abs(v) < 0.001), 'the raft lies still');
    w.setWater(null);
    step(w, 60);
    assert(w.pose(raft)[1] < -3, 'without water it falls');
    assert(w.waterHeight(0, 0) === -Infinity, 'and there is none');
    w.destroy();
}

// --- a stone sinks at the speed its shape and weight have it ------------------------------------------------
{
    const w = world(), stone = w.addBox({ half: [0.2, 0.2, 0.2], mass: 160, position: [0, -1, 0] });
    step(w, 300);
    const from = w.pose(stone)[1];
    step(w, 60);
    near(from - w.pose(stone)[1], Math.sqrt(2 * (160 - 64) * 9.81 / (1000 * 0.16 * 1.2)), 0.15, 'm/s');
    w.destroy();
}

// --- a current takes it along; waves lift it and are where the world says they are ----------------------------
{
    const w = world({ flow: [1, 0, 0] }), raft = w.addBox({ half: [0.5, 0.25, 0.5], mass: 250, position: [0, 0, 0] });
    step(w, 1200);
    assert(w.velocity(raft)[0] > 0.8 && w.velocity(raft)[0] < 1.01, 'goes with the current: ' + w.velocity(raft)[0]);
    w.setWater({ height: 1, waves: [{ length: 20, height: 1, toward: [0, 1] }] });
    let off = 0, lo = 9, hi = -9;
    for (let i = 0; i < 1200; i++) {
        step(w, 1);
        if (i < 600) continue;
        const p = w.pose(raft), h = w.waterHeight(p[0], p[2]);
        off = Math.max(off, Math.abs(p[1] - h));
        lo = Math.min(lo, h);
        hi = Math.max(hi, h);
    }
    assert(off < 0.12, 'it rides the waves: ' + off);
    assert(hi > 1.45 && hi < 1.51 && lo < 0.55 && lo > 0.49, `half a metre up and down: ${lo} ${hi}`);
    const some = w.waterHeights([0, 0, 3, 4]);
    assert(some.length === 2 && Math.abs(some[1] - w.waterHeight(3, 4)) < 1e-5, 'many places at once');
    w.destroy();
}

// --- a boat: a skin open to the sky, not the shapes it collides with; ballast rights it ---------------------------
const tub = { positions: [-1, -0.3, -0.5, 1, -0.3, -0.5, 1, -0.3, 0.5, -1, -0.3, 0.5, -1, 0.3, -0.5, 1, 0.3, -0.5, 1, 0.3, 0.5, -1, 0.3, 0.5],
    indices: [0, 1, 2, 0, 2, 3, 0, 4, 5, 0, 5, 1, 1, 5, 6, 1, 6, 2, 2, 6, 7, 2, 7, 3, 3, 7, 4, 3, 4, 0] };
{
    const w = world();
    const boat = w.addCompound({ position: [0, 0, 0], rotation: [0.25, 0, 0, 1], parts: [{ half: [0.8, 0.02, 0.4], mass: 100 }, { center: [0, -0.28, 0], half: [0.4, 0.02, 0.1], mass: 300 }] });
    w.setSkin(boat, tub);
    assert(Math.abs(heel(w.pose(boat))) > 0.4, 'begins heeled');
    step(w, 1200);
    near(w.pose(boat)[1], 0.1, 0.003, 'the boat floats by its skin');
    near(heel(w.pose(boat)), 0, 0.01, 'and upright');
    let threw = 0;
    for (const bad of [{ positions: tub.positions, indices: [0, 1, 99] }, { positions: [0, 0, 0, 1, 0, 0, 0, 0, 1], indices: [0, 1, 2] }]) try { w.setSkin(boat, bad); } catch { threw++; }
    assert(threw === 2, 'what holds no room is no skin');
    w.setSkin(boat, null);
    step(w, 600);
    assert(w.pose(boat)[1] < -1, 'by its shapes alone it sinks');
    w.destroy();
}

// --- a keel goes forward easily and sideways hardly ----------------------------------------------------------------
{
    const w = world(), go = (push) => {
        const b = w.addCompound({ parts: [{ half: [1, 0.2, 0.12], mass: 50 }, { center: [0, -0.6, 0], half: [0.5, 0.4, 0.02], mass: 50 }], position: [0, 0, push[0] ? 0 : 20] });
        for (let i = 0; i < 240; i++) { w.applyForce(b, push); step(w, 1); }
        const v = w.velocity(b);
        w.removeBody(b);
        return (v[0] * push[0] + v[2] * push[2]) / 50;   // (left to it, it would turn and go forward)
    };
    const along = go([50, 0, 0]), across = go([0, 0, 50]);
    assert(along > 2 * across, `along ${along}, across ${across}`);
    w.destroy();
}

// --- a light bar on a hinge, pulled by a sail off its middle, does not shake itself to pieces --------------------------
{
    const w = D.createWorld({ gravity: [0, -9.81, 0] }), mast = w.addBox({ position: [0, 1.5, 0], half: [0.03, 1.5, 0.03], mass: 0, layers: 2, mask: 0 });
    const boom = w.addBox({ position: [1, 0.46, 0], half: [1, 0.025, 0.025], mass: 4, layers: 2, mask: 0 });
    w.addJoint({ kind: 'hinge', a: mast, b: boom, anchor: [0, 0.46, 0], axis: [0, 1, 0], lower: -0.7, upper: 0.7 });
    const points = [], triangles = [];
    for (let j = 0; j <= 12; j++) for (let i = 0; i <= 8; i++) {
        points.push(1.9 * (i / 8) * (1 - 0.9 * j / 12), 0.5 + 2.4 * j / 12, 0.02 * Math.sin(3 * i / 8) * (j > 0));
        const p = j * 9 + i;
        if (i && j) triangles.push(p - 10, p, p - 9, p - 10, p - 1, p);
    }
    const sail = w.addThin({ points, triangles, radius: 0.0006, mass: 0.8, bend: 2e-3, touchSelf: false, layers: 2, mask: 0 });
    for (let j = 0; j <= 12; j++) sail.hold(9 * j, { body: mast });
    for (let i = 1; i <= 8; i++) sail.hold(i, { body: boom });
    sail.setWind([2, 0, 6]);
    let most = 0;
    for (let i = 0; i < 900; i++) { step(w, 1); if (i > 300) most = Math.max(most, Math.hypot(...w.velocity(boom).slice(3))); }
    assert(most < 1, 'the boom is steady: ' + most + ' rad/s');
    w.destroy();
}

// --- the surface to draw: whole, where the world says it is, and with no sea inside an open hull ----------------
{
    const w = world({ waves: [{ length: 9, height: 0.3, toward: [1, 0.4] }] });
    const L = 2, W = 0.7, H = 0.5, P = [-L, -H, -W, L, -H, -W, L, -H, W, -L, -H, W, -L, H, -W, L, H, -W, L, H, W, -L, H, W];
    const T = [0, 1, 2, 0, 2, 3, 0, 4, 5, 0, 5, 1, 1, 5, 6, 1, 6, 2, 2, 6, 7, 2, 7, 3, 3, 7, 4, 3, 4, 0];
    const boat = w.addBox({ half: [1.8, 0.1, 0.6], mass: 2000, position: [3, 0.1, 1], rotation: [0, 0.38, 0, 0.92], friction: 0 });
    // All the edges of a mesh that one face alone has, and its area seen from above.
    const look = (m) => {
        const edges = new Map(), p = m.positions, t = m.indices, rim = [];
        let area = 0;
        for (let i = 0; i < t.length; i += 3) {
            const [a, b, c] = [t[i], t[i + 1], t[i + 2]], x = (k) => p[3 * k], z = (k) => p[3 * k + 2];
            const two = (z(b) - z(a)) * (x(c) - x(a)) - (x(b) - x(a)) * (z(c) - z(a));
            assert(two >= -1e-6, 'every face looks up');
            area += two / 2;
            for (const [i, j] of [[a, b], [b, c], [c, a]]) edges.set(i * 1e7 + j, [i, j]);
        }
        for (const [i, j] of edges.values()) if (!edges.has(j * 1e7 + i)) rim.push(i);
        return { area, rim };
    };
    const whole = look(w.waterMesh({ at: [3, 1], size: 40 }));
    w.setSkin(boat, { positions: P, indices: T });
    step(w, 60);
    const m = w.waterMesh({ at: [3, 1], size: 40 }), cut = look(m), pose = w.pose(boat);
    near(whole.area - cut.area, 4 * L * W, 0.08, 'the hole is as large as the boat');
    let holes = 0, far = 0;
    for (const i of cut.rim) {
        const d = [0, 1, 2].map((k) => m.positions[3 * i + k] - pose[k]);
        if (Math.hypot(d[0], d[2]) > 5) { far++; continue; }
        const q = [-pose[3], -pose[4], -pose[5], pose[6]], c = [q[1] * d[2] - q[2] * d[1], q[2] * d[0] - q[0] * d[2], q[0] * d[1] - q[1] * d[0]].map((v) => 2 * v);
        const x = d[0] + q[3] * c[0] + q[1] * c[2] - q[2] * c[1], z = d[2] + q[3] * c[2] + q[0] * c[1] - q[1] * c[0];
        assert(Math.min(Math.abs(Math.abs(x) - L), Math.abs(Math.abs(z) - W)) < 0.02, `its rim is the boat's side: ${x} ${z}`);
        holes++;
    }
    assert(holes > 50 && far > 10, 'one hole, one rim outside, no cracks');
    let near3 = 0;
    for (let i = 0; i < m.positions.length; i += 3) {
        const [x, y, z] = m.positions.slice(i, i + 3);
        if (Math.hypot(x - 3, z - 1) > 7) continue;
        assert(Math.abs(y - w.waterHeight(x, z)) < 1e-4, 'it stands where the water does');
        near3++;
    }
    assert(near3 > 500, 'fine near by');
    const large = w.waterMesh({ at: [3, 1], size: 4000 });
    assert(large.positions.length / 3 < 60000, 'and coarse far off: ' + large.positions.length / 3);
    w.setWater(null);
    assert(w.waterMesh().indices.length === 0, 'none without water');
    let threw = false;
    try { w.waterMesh({ size: -1 }); } catch (e) { threw = /size/.test(e.message); }
    assert(threw, 'a size below 0 is refused');
    w.destroy();
}

// --- an open hull: what is in it lies level, weighs, runs out, and comes in over the rim -------------------------
{
    const L = 1, W = 0.5, H = 0.3, P = [-L, -H, -W, L, -H, -W, L, -H, W, -L, -H, W, -L, H, -W, L, H, -W, L, H, W, -L, H, W];
    const T = [0, 1, 2, 0, 2, 3, 0, 4, 5, 0, 5, 1, 1, 5, 6, 1, 6, 2, 2, 6, 7, 2, 7, 3, 3, 7, 4, 3, 4, 0];
    const tub = (w, y, mass = 300, rotation = [0, 0, 0, 1]) => {
        const b = w.addCompound({ parts: [{ half: [0.9, 0.05, 0.45], center: [0, -0.25, 0], mass }], position: [0, y, 0], rotation });
        w.setSkin(b, { positions: P, indices: T });
        return b;
    };
    {
        const w = world(), b = tub(w, 0);
        step(w, 1200);
        near(w.pose(b)[1], 0.15, 0.003, 'empty, 0.15 of it under');
        assert(w.waterIn(b) === 0, 'and dry');
        w.setWaterIn(b, 0.2);
        step(w, 1200);
        near(w.waterIn(b), 0.2, 1e-9, 'it keeps what it has');
        const inside = w.waterMesh({ size: 20 }).positions;
        let level = 0, many = 0;
        for (let i = 0; i < inside.length; i += 3) if (Math.abs(inside[i]) < 0.9 && Math.abs(inside[i + 2]) < 0.4) level += inside[i + 1], many++;
        assert(many > 5, 'and what it has is drawn');
        near(w.pose(b)[1], 0.05, 0.02, 'so much deeper by its weight');
        near(level / many, w.pose(b)[1] - H + 0.1, 0.02, '0.1 m deep');
        w.setWaterIn(b, 9);
        step(w, 1);
        assert(w.waterIn(b) < 1.2001 && w.waterIn(b) > 1, 'no more than it can hold: ' + w.waterIn(b));
        step(w, 600);
        assert(w.pose(b)[1] < -5, 'full, it sinks: ' + w.pose(b)[1]);
        w.destroy();
    }
    {
        // Pushed under a little it takes some, and with enough in it goes down by itself.
        const w = world(), b = tub(w, 0.15);
        for (let i = 0; i < 240; i++) { w.applyForce(b, [0, -3400, 0]); step(w, 1); }
        assert(w.waterIn(b) > 0.05, 'over the rim: ' + w.waterIn(b));
        w.destroy();
    }
    {
        const v = world({ height: -50 }), t = tub(v, 0, 300, [1, 0, 0, 0]);
        v.setWaterIn(t, 0.5);
        step(v, 2);
        assert(v.waterIn(t) === 0, 'turned over, it is empty: ' + v.waterIn(t));
        v.destroy();
    }
    {
        // Put in upside down it keeps its air, and floats on that.
        const w = world(), b = tub(w, 0.2, 300, [1, 0, 0, 0]);
        step(w, 120);
        assert(w.waterIn(b) < 0.5, 'its air stays: ' + w.waterIn(b));
        w.destroy();
    }
    {
        const w = world(), b = w.addBox({ half: [1, 0.25, 1], mass: 600 });
        let threw = false;
        try { w.setWaterIn(b, 1); } catch (e) { threw = /open/.test(e.message); }
        assert(threw, 'a closed body holds none');
        w.destroy();
    }
}

// --- the waves a body makes: as long as its speed has them, behind it, and felt by others ---------------------------
{
    const v = 2, w = world({ wakes: { size: 64, cell: 0.25 } });
    const ship = w.addBox({ half: [1.2, 0.2, 0.3], kinematic: true, position: [-14, 0, 0] });
    const buoy = w.addSphere({ radius: 0.15, mass: 7, position: [2, 0, 1.5] });
    let tossed = 0;
    for (let i = 0; i < 840; i++) {
        w.setVelocity(ship, [v, 0, 0]);
        step(w, 1);
        if (i > 300) tossed = Math.max(tossed, Math.abs(w.velocity(buoy)[1]));
    }
    const x = w.pose(ship)[0], up = [];
    for (let d = 3, was = w.waterHeight(x - 3, 0); d < 14; d += 0.05) {
        const is = w.waterHeight(x - d, 0);
        if (was < 0 && is >= 0) up.push(d);
        was = is;
    }
    assert(up.length > 2, 'waves behind it: ' + up.length);
    near((up[up.length - 1] - up[0]) / (up.length - 1), 2 * Math.PI * v * v / 9.81, 0.35, 'and how long they are');
    assert(Math.abs(w.waterHeight(x + 7, 0)) < 0.004, 'none run ahead of it: ' + w.waterHeight(x + 7, 0));
    assert(tossed > 0.03, 'another is lifted by them: ' + tossed);
    w.destroy();
}
{
    // At rest it makes none, and lies as deep as without.
    const w = world({ wakes: { size: 16, cell: 0.25 } }), raft = w.addBox({ half: [1, 0.25, 1], mass: 600, position: [0, 0.1, 0] });
    step(w, 1200);
    near(w.pose(raft)[1], 0.1, 0.002, 'the raft');
    near(w.waterHeight(2, 0), 0, 0.002, 'and smooth water about it');
    w.destroy();
}
