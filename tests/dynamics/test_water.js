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
