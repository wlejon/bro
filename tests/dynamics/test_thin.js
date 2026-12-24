// Ropes, bands and cloth (addThin): they hold loads, grip, knot, fold on themselves, and are
// kept in a snapshot. The wanted numbers are mechanics', not what the solver gave.

const D = bro.dynamics;
const G = 9.81;
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, wanted ${b} within ${by}`);
const fastest = (t) => t.velocities().reduce((m, v) => Math.max(m, Math.abs(v)), 0);
const dist = (x, a, b) => Math.hypot(x[3 * a] - x[3 * b], x[3 * a + 1] - x[3 * b + 1], x[3 * a + 2] - x[3 * b + 2]);

// --- a heavy load on a light rope ------------------------------------------------------
{
    const w = D.createWorld(), n = 41, points = [];
    for (let i = 0; i < n; i++) points.push(0, -2 * i / (n - 1), 0);
    const rope = w.addThin({ points, radius: 0.005, mass: 0.2 });
    assert(rope.count === n, 'a point for each given: ' + rope.count);
    const load = w.addBox({ position: [0, -2.25, 0], half: [0.25, 0.25, 0.25], mass: 100 });
    rope.hold(0);
    rope.hold(n - 1, { body: load });
    for (let i = 0; i < 120; i++) w.step(1 / 60);
    near(w.pose(load)[1], -2.25, 0.001, '100 kg hangs where 200 g of rope lets it');
    const pull = rope.pulls();
    near(pull[0], 100.2 * G, 3, 'the top carries load and rope');
    near(pull[n - 2], 100 * G, 3, 'the bottom the load');
    assert(rope.cut(20), 'cut in the middle');
    for (let i = 0; i < 30; i++) w.step(1 / 60);
    assert(w.pose(load)[1] < -3, 'and the load falls: ' + w.pose(load)[1]);
    w.destroy();
}

// --- over a post: friction holds up to e^(mu pi) = 4.81 times, and slides past it ---------
const overPost = (m2, steps) => {
    const w = D.createWorld(), n = 161, R = 0.105, side = 0.8, L = 2 * side + Math.PI * R, points = [];
    w.addCapsule({ position: [0, 0, 0], rotation: [Math.SQRT1_2, 0, 0, Math.SQRT1_2], radius: 0.1, halfHeight: 0.2, mass: 0, friction: 0.5 });
    for (let i = 0; i < n; i++) {
        const s = L * i / (n - 1), a = (s - side) / R;
        if (s < side) points.push(-R, s - side, 0);
        else if (a < Math.PI) points.push(-R * Math.cos(a), R * Math.sin(a), 0);
        else points.push(R, side + Math.PI * R - s, 0);
    }
    const rope = w.addThin({ points, radius: 0.005, mass: 0.02, friction: 0.5 });
    const loads = [[0, -R, 1], [n - 1, R, m2]].map(([i, x, mass]) => {
        const b = w.addSphere({ position: [x, -side - 0.05, 0], radius: 0.03, mass });
        rope.hold(i, { body: b, at: [x, -side, 0] });
        return b;
    });
    for (let i = 0; i < steps; i++) w.step(1 / 60);
    const pull = rope.pulls(), out = { speed: -w.velocity(loads[1])[1], light: pull[2], heavy: pull[n - 4] };
    w.destroy();
    return out;
};
{
    const held = overPost(4.3, 60);
    assert(Math.abs(held.speed) < 0.005, '4.3 to 1 stays: ' + JSON.stringify(held));
    near(held.heavy, 4.3 * G, 0.5, 'and hangs with all its weight');
    const goes = overPost(8, 30), hold = Math.exp(0.5 * Math.PI);
    near(goes.speed, G * (8 - hold) / (8 + hold) * 0.5, 0.12, '8 to 1 slides');
    near(goes.heavy / goes.light, hold, 0.35, 'its two pulls the friction apart');
}

// --- an overhand knot, pulled tight -----------------------------------------------------
{
    const w = D.createWorld({ gravity: [0, 0, 0] }), n = 241, R = 0.004, N = 2000, raw = [], len = [0], points = [];
    for (let i = 0; i <= N; i++) {
        const t = -2.35 + 4.7 * i / N;
        raw.push([0.02 * (t ** 3 - 3 * t), 0.012 * (t ** 4 - 4 * t * t), 0.006 * (t ** 5 - 10 * t)]);
        if (i) len.push(len[i - 1] + Math.hypot(...raw[i].map((v, c) => v - raw[i - 1][c])));
    }
    const all = len[N];
    for (let i = 0, j = 0; i < n; i++) {
        const s = all * i / (n - 1);
        while (j < N - 1 && len[j + 1] < s) j++;
        const u = (s - len[j]) / (len[j + 1] - len[j]);
        for (let c = 0; c < 3; c++) points.push(raw[j][c] * (1 - u) + raw[j + 1][c] * u);
    }
    const rope = w.addThin({ points, radius: R, mass: 0.05, friction: 0.35, bend: 2e-5 });
    const a = points.slice(0, 3), b = points.slice(-3), d = Math.hypot(...a.map((v, c) => b[c] - v)), along = a.map((v, c) => (b[c] - v) / d);
    const ends = [a, b].map((position, i) => {
        const e = w.addSphere({ position, radius: 0.003, mass: 0.5, linearDamping: 3 });
        rope.hold(i ? n - 1 : 0, { body: e });
        return e;
    });
    for (let i = 0; i < 180; i++) {
        const F = Math.min(40, 0.4 * i);
        [-1, 1].forEach((s, e) => w.applyForce(ends[e], along.map((v) => s * v * F)));
        w.step(1 / 60);
    }
    const x = rope.positions();
    let apart = 1;
    for (let i = 0; i < n; i++) for (let j = i + 12; j < n; j++) apart = Math.min(apart, dist(x, i, j));
    assert(apart > 2 * R * 0.95, 'the rope has not gone into itself: ' + apart);
    // (A tight overhand knot takes about ten times the rope's thickness out of its length.)
    near(all - dist(x, 0, n - 1), 10.1 * 2 * R, 0.02, 'pulled with 40 N the knot is tight, and still there');
    w.destroy();
}

// --- a band about two posts, one of them pulled and turning ----------------------------------
{
    const w = D.createWorld({ gravity: [0, 0, 0] }), n = 96, points = [];
    for (let i = 0; i < n; i++) points.push(0.2 * Math.cos(2 * Math.PI * i / n), 0, 0.2 * Math.sin(2 * Math.PI * i / n));
    w.addCapsule({ position: [-0.12, 0, 0], radius: 0.05, halfHeight: 0.2, mass: 0 });
    const post = w.addCapsule({ position: [0.12, 0, 0], radius: 0.05, halfHeight: 0.2, mass: 1, linearDamping: 6, angularDamping: 6 });
    w.setVelocity(post, [0, 0, 0], [0, 30, 0]);
    const band = w.addThin({ points, closed: true, radius: 0.004, mass: 0.03 });
    assert(band.pulls().length === n, 'a closed one has an edge from its last point to its first');
    for (let i = 0; i < 240; i++) { w.applyForce(post, [30, 0, 0]); w.step(1 / 60); }
    const round = 2 * n * 0.2 * Math.sin(Math.PI / n), p = w.pose(post);
    near(Math.hypot(p[0] + 0.12, p[2]), (round - 2 * Math.PI * 0.054) / 2, 0.006, 'as far as the band goes round');
    near(band.pulls()[n - 1], 15, 6, 'half the force in each side, the closing edge too');
    w.destroy();
}

// --- cloth: over a ball, and folded on itself --------------------------------------------
const cloth = (N, S, at) => {
    const points = [], triangles = [];
    for (let j = 0; j < N; j++) {
        for (let i = 0; i < N; i++) {
            points.push(...at(i / (N - 1) * S - S / 2, j / (N - 1) * S, i, j));
            const a = j * N + i;
            if (i && j) triangles.push(a - N - 1, a - 1, a, a - N - 1, a, a - N);
        }
    }
    return { points, triangles };
};
{
    const w = D.createWorld(), N = 17;
    w.addSphere({ position: [0, 0, 0], radius: 0.3, mass: 0, friction: 1 });
    const t = w.addThin({ ...cloth(N, 1, (x, y) => [x, 0.31, y - 0.5]), radius: 0.006, mass: 0.2, friction: 1 });
    for (let i = 0; i < 45; i++) w.step(1 / 60);
    const x = t.positions();
    let least = 1, most = 0;
    for (let i = 0; i < N * N; i++) {
        least = Math.min(least, Math.hypot(x[3 * i], x[3 * i + 1], x[3 * i + 2]));
        if (i % N) most = Math.max(most, dist(x, i, i - 1) * (N - 1));
    }
    assert(least > 0.3, 'no point is in the ball: ' + least);
    assert(most < 1.02, 'and it is no longer than it was: ' + most);
    w.destroy();
}
{
    const w = D.createWorld(), N = 17, R = 0.005;
    w.addBox({ position: [0, -0.5, 0], half: [2, 0.5, 2], mass: 0 });
    const t = w.addThin({ ...cloth(N, 0.4, (x, y, i, j) => [x, 0.02 + y, 0.004 * Math.sin(j * 0.9) + 0.002 * Math.sin(i * 0.7)]), radius: R, mass: 0.05, friction: 0.4, bend: 1e-5 });
    for (let i = 0; i < 120; i++) w.step(1 / 60);
    const x = t.positions();
    let apart = 1, high = 0, low = 1;
    for (let a = 0; a < N * N; a++) {
        high = Math.max(high, x[3 * a + 1]);
        low = Math.min(low, x[3 * a + 1]);
        for (let b = a + 1; b < N * N; b++) if (Math.abs(a % N - b % N) > 1 || Math.abs((a / N | 0) - (b / N | 0)) > 1) apart = Math.min(apart, dist(x, a, b));
    }
    assert(low > R * 0.9, 'it lies on the floor: ' + low);
    assert(high < 0.12, 'folded down, no longer standing: ' + high);
    assert(apart > 2 * R * 0.9, 'its folds on each other, not in each other: ' + apart);
    assert(fastest(t) < 0.02, 'and still: ' + fastest(t));
    w.destroy();
}

// --- cloth over a table's edge: what lies there holds what hangs, or does not -------------
// Rippled and askew, so that at the edge now one and now another of the lines from a point is
// what touches: each has to keep the friction it has come to, or all of it creeps off.
for (const [friction, stays] of [[0.45, true], [0.1, false]]) {
    const w = D.createWorld({ gravity: [0, -9.81, 0] }), nx = 14, nz = 26, points = [], triangles = [];
    w.addBox({ position: [0, -0.05, -0.1], half: [0.45, 0.05, 0.25], mass: 0, friction });
    for (let j = 0; j < nz; j++) for (let i = 0; i < nx; i++) {
        points.push(-0.12 + 0.24 * i / (nx - 1) + 0.05 * j / nz, 0.004 + 0.0008 * Math.sin(i * 1.3 + j * 0.7),
                    -0.2 + 0.5 * j / (nz - 1) + 0.006 * Math.sin(i * 0.5));
        const a = j * nx + i;
        if (i && j) triangles.push(a - nx - 1, a - 1, a, a - nx - 1, a, a - nx);
    }
    const t = w.addThin({ points, triangles, radius: 0.0015, mass: 0.035, friction, bend: 2e-5, damping: 6 });
    const back = (e) => { const p = t.positions(); let v = 0; for (let i = 0; i < nx; i++) v += p[3 * i + e] / nx; return v; };
    for (let i = 0; i < 60; i++) w.step(1 / 60);
    const was = back(2);
    for (let i = 0; i < 60; i++) w.step(1 / 60);
    if (stays) assert(back(1) > 0 && Math.abs(back(2) - was) < 0.001, `at ${friction} it stays: in a second it slid ${back(2) - was}, at height ${back(1)}`);
    else assert(back(1) < -0.05, `at ${friction} it falls: ${back(1)}`);
    w.destroy();
}

// --- a sheet on more threads -----------------------------------------------------------------
{
    // Folding on itself and on a ball that moves, it is the same on one thread and on several.
    const go = (workers) => {
        const w = D.createWorld({ workers }), N = 21;
        w.addBox({ position: [0, -0.5, 0], half: [2, 0.5, 2], mass: 0 });
        w.addSphere({ position: [0, 0.06, 0], radius: 0.05, mass: 0.1 });
        const t = w.addThin({ ...cloth(N, 0.4, (x, y, i, j) => [x, 0.12 + 0.002 * Math.sin(i * 0.7), y + 0.004 * Math.sin(j * 0.9)]), radius: 0.004, mass: 0.05, friction: 0.4 });
        for (let i = 0; i < 40; i++) w.step(1 / 60);
        const out = [...t.positions(), ...t.velocities(), ...t.pulls()].join();
        w.destroy();
        return out;
    };
    const one = go(1);
    for (const n of [2, 5, 12]) assert(go(n) === one, 'the same on ' + n + ' threads, bit for bit');
}

// --- the same again from a snapshot -------------------------------------------------------
{
    const w = D.createWorld(), points = [];
    const post = w.addSphere({ position: [0, 0, 0], radius: 0.1, mass: 0 });
    const ball = w.addSphere({ position: [0.4, 0.4, 0], radius: 0.03, mass: 0.5 });
    for (let i = 0; i <= 60; i++) points.push(i / 60 * 0.8 - 0.4, 0.4, 0.01 * Math.sin(i));
    const rope = w.addThin({ points, radius: 0.005, mass: 0.03 });
    rope.hold(60, { body: ball });
    const tl = bro.timeline.create();
    tl.trackDynamics('w', w, [post, ball]);
    for (let i = 0; i < 25; i++) w.step(1 / 60);
    const then = tl.checkpoint('then');
    const go = () => { for (let i = 0; i < 40; i++) w.step(1 / 60); return [...rope.positions(), ...rope.pulls(), ...w.pose(ball)].join(); };
    const once = go();
    tl.restore(then);
    assert(go() === once, 'stepped again from a snapshot it goes the same way, bit for bit');
    w.destroy();
}

// --- what is asked wrongly is said ------------------------------------------------------
{
    const w = D.createWorld();
    const throws = (f, what) => { let t = false; try { f(); } catch (e) { t = true; } assert(t, what); };
    throws(() => w.addThin({ points: [0, 0, 0] }), 'one point is no cord');
    throws(() => w.addThin({ points: [0, 0, 0, 0, 0, 0] }), 'nor two in one place');
    throws(() => w.addThin({ points: [0, 0, 0, 1, 0, 0, 0, 1, 0], triangles: [0, 1, 3] }), 'a triangle of points there are');
    const t = w.addThin({ points: [0, 0, 0, 1, 0, 0] });
    throws(() => t.hold(2), 'no such point');
    throws(() => t.hold(0, { body: 99 }), 'no such body');
    t.destroy();
    assert(t.count === 0, 'gone');
    w.step(1 / 60);
    w.destroy();
}

// --- a rope of strands about a core, a load on it: it hangs, and is not thrown ------------
{
    const w = D.createWorld(), r = 0.004, L = 0.9, n = 90, strands = [];
    for (let q = 0; q < 7; q++) {
        const points = [], out = q === 6 ? 0 : 2.2 * r;
        for (let i = 0; i <= n; i++) {
            const y = -L * i / n, a = q * Math.PI / 3 - 2 * Math.PI * y / 0.2;
            points.push(out * Math.cos(a), y, out * Math.sin(a));
        }
        strands.push(w.addThin({ points, radius: r, mass: 0.012, friction: 0.5, bend: 2e-5 }));
        strands[q].hold(0);
    }
    const load = w.addBox({ position: [0, -L - 0.05, 0], half: [0.05, 0.05, 0.05], mass: 2 });
    for (const c of strands) c.hold(n, { body: load });
    let most = 0;
    for (let i = 0; i < 60; i++) { w.step(1 / 60); most = Math.max(most, Math.abs(w.pose(load)[1] + L + 0.05)); }
    assert(most < 0.01, `the load hangs where it was: it went ${(1000 * most).toFixed(1)} mm`);
    w.destroy();
}

// --- a load that has hung still for a while, then pulled: the cord pulls with all of it at once ---
{
    const w = D.createWorld(), points = [];
    for (let i = 0; i <= 30; i++) points.push(0, 2 - 0.03 * i, 0);
    const cord = w.addThin({ points, radius: 0.004, mass: 0.012 });
    cord.hold(0);
    const load = w.addBox({ position: [0, 1.05, 0], half: [0.05, 0.05, 0.05], mass: 2 });
    cord.hold(30, { body: load });
    let worst = 0;
    for (let i = 1; i <= 80; i++) {
        const more = 3 * Math.max(0, i - 20);
        if (more) w.applyForce(load, [0, -more, 0]);
        w.step(1 / 60);
        worst = Math.max(worst, Math.abs(cord.pulls()[15] - 2 * 9.81 - more));
    }
    assert(worst < 0.5, `it pulls with what hangs on it: off by ${worst.toFixed(1)} N`);
    // And let go of, the load can sleep.
    cord.letGo(30);
    w.addBox({ position: [0, 0, 0], half: [1, 0.05, 1], mass: 0 });
    for (let i = 0; i < 240; i++) w.step(1 / 60);
    assert(w.counts.awake === 0, 'let go of, it comes to rest and sleeps');
    w.destroy();
}
