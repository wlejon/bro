// Sheets that tear: a `strength` in N a metre of width, whatever the mesh, and a tear that runs on.
const D = bro.dynamics;
const sheet = (w, W, H, n, m, y, more) => {
    const points = [], triangles = [], N = n + 1;
    for (let j = 0; j <= m; j++) for (let i = 0; i <= n; i++) {
        points.push((i / n - 0.5) * W, y - j / m * H, 0);
        if (i && j) {
            const p = j * N + i;
            if ((i + j) % 2) triangles.push(p - N - 1, p, p - N, p - N - 1, p - 1, p);
            else triangles.push(p - N - 1, p - 1, p - N, p - N, p - 1, p);
        }
    }
    const c = w.addThin({ points, triangles, radius: 0.002, mass: 0.2 * W * H, ...more });
    return { c, points, triangles, N, m, last: m * N };
};

// A strip drawn out: how much longer it gets a newton a metre, and what it tears at, are the cloth's and not the mesh's.
const tearsAt = [];
for (const n of [8, 24]) {
    const w = D.createWorld({ gravity: [0, 0, 0] });
    const s = sheet(w, 0.2, 0.3, n, n * 1.5, 0, { stretch: 2e-4, damping: 20, strength: 400 });
    for (let i = 0; i < s.N; i++) s.c.hold(i);
    let k = 0;
    for (; k < 200 && !s.c.torn; k++) {
        for (let i = 0; i < s.N; i++) s.c.hold(s.last + i, [(i / n - 0.5) * 0.2, -0.3 - 0.0002 * k, 0]);
        w.step(1 / 60, 4);
    }
    tearsAt.push(k * 0.0002 / 0.3 / 2e-4);   // N a metre
}
assert(tearsAt.every((f) => f > 180 && f < 420), `it tears near what it holds: ${tearsAt.map((f) => f.toFixed(0))} N/m`);
assert(Math.abs(tearsAt[0] - tearsAt[1]) < 0.2 * tearsAt[0], `however fine: ${tearsAt.map((f) => f.toFixed(0))}`);

// A cloth hung up with a weight on its hem: 2 kg hangs, 30 kg tears its way out.
const hang = (kg, workers) => {
    const w = D.createWorld({ gravity: [0, -9.81, 0], workers });
    const s = sheet(w, 0.6, 0.6, 24, 24, 2, { bend: 2e-5, strength: 1000 });
    for (let i = 0; i < s.N; i += 4) s.c.hold(i);
    const load = w.addBox({ position: [0, 1.34, 0], half: [0.06, 0.06, 0.06], mass: kg });
    for (const i of [10, 11, 12, 13, 14]) s.c.hold(s.last + i, { body: load });
    return { w, load, ...s };
};
const light = hang(2, 1);
for (let k = 0; k < 60; k++) light.w.step(1 / 60, 4);
assert(light.c.torn === 0 && light.w.pose(light.load)[1] > 1.2, 'a light load hangs, and nothing is torn');
let longest = 0;
const x = light.c.positions();
for (let p = light.N; p < x.length / 3; p++) longest = Math.max(longest, Math.hypot(...[0, 1, 2].map((e) => x[3 * p + e] - x[3 * (p - light.N) + e])) / 0.025);
assert(longest < 1.05, `and the cloth is no longer for it: ${longest.toFixed(3)}`);

const a = hang(30, 1), b = hang(30, 4);
const tl = bro.timeline.create();
tl.trackDynamics('world', a.w, [a.load]);
let early = null, then = null;
for (let k = 0; k < 40; k++) {
    a.w.step(1 / 60, 4);
    b.w.step(1 / 60, 4);
    if (!early && a.c.torn) { early = tl.checkpoint('early'); then = { step: k, count: a.c.count, at: a.c.positions(), triangles: a.c.triangles() }; }
}
assert(a.c.torn > 0 && a.w.pose(a.load)[1] < 0.7, `a heavy one tears free: at ${a.w.pose(a.load)[1].toFixed(2)}`);
const same = (p, q) => p.length === q.length && p.every((v, i) => v === q[i]);
assert(same(a.c.positions(), b.c.positions()) && same(a.c.triangles(), b.c.triangles()), 'the same on one thread and four');

// Its triangles are those it was made with, each corner a point torn from the one that was there.
const now = a.c.triangles(), from = a.c.sources();
assert(from.length === a.c.count && a.c.count > a.points.length / 3, 'the new points come after');
assert(now.length === a.triangles.length && now.every((p, i) => from[p] === a.triangles[i]), 'sources says which each was');
assert(a.c.positions().every(Number.isFinite), 'nothing flew off');

// Back to when it was less torn, and on again to the same.
const end = a.c.positions(), torn = a.c.torn;
tl.restore(early);
assert(a.c.count === then.count && same(a.c.positions(), then.at) && same(a.c.triangles(), then.triangles), 'a snapshot has it as torn as it was');
assert(a.c.torn > torn, 'and torn tells that its triangles are others');
for (let k = then.step + 1; k < 40; k++) a.w.step(1 / 60, 4);
assert(same(a.c.positions(), end), 'and goes on from there to the same');

// --- a weight tears down the cloth it hangs from, and lands on the scrap: there it lies ---
{
    const w = D.createWorld(), n = 50, m = 60, points = [], triangles = [];
    w.addBox({ position: [0, -0.05, 0], half: [5, 0.05, 5], mass: 0 });
    for (let j = 0; j <= m; j++) for (let i = 0; i <= n; i++) {
        points.push(i / n - 0.5, 2 - j / m * 1.2, 0.02 * Math.sin((i / n - 0.5) * 40) * (j / m));
        if (!i || !j) continue;
        const p = j * (n + 1) + i, up = p - n - 1;
        if ((i + j) % 2) triangles.push(up - 1, p, up, up - 1, p - 1, p);
        else triangles.push(up - 1, p - 1, up, up, p - 1, p);
    }
    const cloth = w.addThin({ points, triangles, radius: 0.002, mass: 0.24, friction: 0.3, bend: 2e-5, strength: 600 });
    for (let i = 0; i <= n; i += 5) cloth.hold(i);
    const load = w.addBox({ position: [0, 0.62, 0], half: [0.06, 0.06, 0.06], mass: 25 });
    for (let i = 23; i <= 27; i++) cloth.hold(m * (n + 1) + i, { body: load });
    let fastest = 0, lowest = 9;
    for (let i = 1; i <= 50; i++) {
        w.step(1 / 60, 4);
        lowest = Math.min(lowest, w.pose(load)[1]);
        if (i > 22) fastest = Math.max(fastest, Math.hypot(...[...w.velocity(load)].slice(0, 3)));
    }
    assert(cloth.torn > 0, 'the cloth gave way');
    assert(fastest < 1 && lowest > 0.05, `the weight lies where it fell: fastest ${fastest.toFixed(2)} m/s, lowest ${lowest.toFixed(3)} m`);
    w.destroy();
}
