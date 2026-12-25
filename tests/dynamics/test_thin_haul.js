// Thin.haul: a rope wound in and paid out at its last point, with what hangs on it.
const D = bro.dynamics;
const line = (from, to, n) => { const p = []; for (let i = 0; i <= n; i++) for (let k = 0; k < 3; k++) p.push(from[k] + (to[k] - from[k]) * i / n); return p; };
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b}`);

// --- a crane's load goes as far as the rope does, and weighs what it weighs ---
{
    const w = D.createWorld(), n = 80;
    const load = w.addBox({ position: [0, 8.7, 0], half: [3, 1.3, 1.2], mass: 20000 });
    const rope = w.addThin({ points: line([0, 10, 0], [0, 50, 0], n), radius: 0.02, mass: 320 });
    rope.hold(0, { body: load });
    rope.hold(n);
    const go = (speed, seconds) => {
        rope.haul(speed);
        for (let i = 0; i < seconds * 60; i++) {
            w.step(1 / 60);
            // (Set going at once, it is jerked: once it goes evenly it only weighs.)
            if (i > 10) near(rope.pulls()[0] / (20000 * 9.81), 1, 0.02, 'it pulls with the load');
            const p = rope.positions();
            near(p[p.length - 2], 50, 1e-4, 'its end stays where it is held');
        }
    };
    // (It comes to its speed over one step, and is half of that behind: 1/120 s.)
    go(1, 5);
    near(w.pose(load)[1], 13.7, 0.01, 'hauled 5 m');
    near(rope.length, 35 + 1 / 120, 1e-3, 'so much is out');
    assert(rope.count < n - 5, 'with fewer points');
    go(0, 0.5);
    near(w.pose(load)[1], 13.7, 0.01, 'and stands');
    go(-2, 4);
    near(w.pose(load)[1], 5.7 + 2 / 120, 0.01, 'paid out 8 m');
    near(rope.length, 43 - 2 / 120, 1e-3, 'more is out than it was made with');
    assert(rope.count > n + 1, 'and more points');
    w.destroy();
}

// --- over a post, and all the way in ---
{
    const w = D.createWorld();
    w.addCylinder({ position: [0, 2, 0], rotation: [Math.SQRT1_2, 0, 0, Math.SQRT1_2], radius: 0.1, halfHeight: 0.3, mass: 0, friction: 0.05 });
    const points = [];
    for (let i = 0; i < 30; i++) points.push(-0.115, 0.5 + 0.05 * i, 0);
    for (let i = 0; i <= 6; i++) { const a = Math.PI * (1 - i / 6); points.push(0.115 * Math.cos(a), 2 + 0.115 * Math.sin(a), 0); }
    for (let i = 1; i <= 20; i++) points.push(0.115, 2 - 0.05 * i, 0);
    const n = points.length / 3 - 1;
    const load = w.addSphere({ position: [-0.115, 0.4, 0], radius: 0.1, mass: 5 });
    const rope = w.addThin({ points, radius: 0.005, mass: 0.2, friction: 0.05 });
    rope.hold(0, { body: load });
    rope.hold(n);
    for (let i = 0; i < 30; i++) w.step(1 / 60);
    const was = w.pose(load)[1];
    rope.haul(0.5);
    for (let i = 0; i < 90; i++) w.step(1 / 60);
    near(w.pose(load)[1] - was, 0.75, 0.05, 'round a post it comes as far');
    // Until no more can come: the load is up against the post, and nothing breaks.
    for (let i = 0; i < 600; i++) w.step(1 / 60);
    assert(rope.positions().every(Number.isFinite) && rope.count >= 3 && rope.length > 0, 'it stops when it is in');
    w.destroy();
}

// --- a world kept and put back has it as long as it was ---
{
    const w = D.createWorld();
    const load = w.addSphere({ position: [0, 0, 0], radius: 0.1, mass: 3 });
    const rope = w.addThin({ points: line([0, 0.1, 0], [0, 3, 0], 30), radius: 0.005, mass: 0.1 });
    rope.hold(0, { body: load });
    rope.hold(30);
    const run = (k) => { for (let i = 0; i < k; i++) w.step(1 / 60); return [rope.count, rope.length, ...w.pose(load), ...rope.positions()].join(); };
    const tl = bro.timeline.create();
    tl.trackDynamics('world', w, [load]);
    const made = tl.checkpoint('made');
    rope.haul(1);
    run(40);
    const kept = tl.checkpoint('winding'), then = run(30);
    tl.restore(kept);
    assert(run(30) === then, 'the same again, still winding');
    tl.restore(made);
    assert(rope.count === 31, `and as it was made: ${rope.count} points`);
    near(rope.length, 2.9, 1e-5, 'as long as it was made');
    tl.restore(kept);
    assert(run(30) === then, 'and wound again');
    w.destroy();
}

// --- what cannot be wound says so; a parted rope brings in its end alone ---
{
    const w = D.createWorld();
    const says = (what, f) => { let e = null; try { f(); } catch (x) { e = x; } assert(e instanceof RangeError, `${what} throws`); };
    const ring = w.addThin({ points: [0, 0, 0, 1, 0, 0, 0, 0, 1], closed: true });
    const sheet = w.addThin({ points: [5, 0, 0, 6, 0, 0, 5, 0, 1], triangles: [0, 1, 2] });
    const rope = w.addThin({ points: line([9, 0, 0], [9, 3, 0], 30) });
    says('a ring', () => ring.haul(1));
    says('a sheet', () => sheet.haul(1));
    says('no number', () => rope.haul(NaN));
    assert(sheet.length === 0, 'a sheet has no length');
    rope.hold(30);
    rope.cut(20);
    rope.haul(1);
    for (let i = 0; i < 300; i++) w.step(1 / 60);
    assert(rope.count >= 22 && rope.positions().every(Number.isFinite), 'what has parted stays out');
    w.destroy();
}
console.log('test_thin_haul: OK');
