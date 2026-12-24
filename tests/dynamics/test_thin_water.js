// Thin things in water: they sink or float by what they are made of, land on it, and go with its current.
const D = bro.dynamics;
const step = (w, n) => { for (let i = 0; i < n; i++) w.step(1 / 60); };
const mean = (c, k) => { const x = c.positions(); let s = 0; for (let i = k; i < x.length; i += 3) s += x[i]; return 3 * s / x.length; };
const weave = (nx, ny, at) => {
    const points = [], triangles = [];
    for (let j = 0; j <= ny; j++) for (let i = 0; i <= nx; i++) {
        points.push(...at(i / nx, j / ny));
        if (!i || !j) continue;
        const p = j * (nx + 1) + i, up = p - nx - 1;
        if ((i + j) % 2) triangles.push(up - 1, p, up, up - 1, p - 1, p);
        else triangles.push(up - 1, p - 1, up, up, p - 1, p);
    }
    return { points, triangles };
};

// --- a rope sinks as fast as its weight in water balances its drag; a lighter one floats ----------------
{
    const w = D.createWorld(), r = 0.005, rope = (density, z) => {
        const points = [];
        for (let i = 0; i <= 40; i++) points.push(0.02 * i, 0.1, z);
        return w.addThin({ points, radius: r, mass: 0.8 * Math.PI * r * r * density, bend: 1e-4, density });
    };
    w.setWater({ height: 0 });
    const hemp = rope(1450, 0), plastic = rope(910, 1);
    step(w, 120);
    const from = mean(hemp, 1);
    step(w, 60);
    const speed = from - mean(hemp, 1), wanted = Math.sqrt(450 * Math.PI * r * 9.81 / (1000 * 1.1));
    assert(Math.abs(speed - wanted) < 0.1 * wanted, `it sinks at ${speed.toFixed(3)} m/s, by its weight ${wanted.toFixed(3)}`);
    assert(Math.abs(mean(plastic, 1)) < 0.02, 'the lighter one floats: ' + mean(plastic, 1));
    w.setWater(null);
    step(w, 60);
    assert(mean(plastic, 1) < -3, 'without water it falls: ' + mean(plastic, 1));
    w.destroy();
}

// --- cloth let fall lands on the water, and then sinks through it slowly ---------------------------------
{
    const w = D.createWorld();
    w.setWater({ height: 0 });
    const cloth = w.addThin({ ...weave(12, 12, (u, v) => [0.5 * u, 0.5 + 0.01 * Math.sin(5 * u), 0.5 * v]), radius: 0.001, mass: 0.05, bend: 1e-5, density: 1500 });
    step(w, 60);
    const there = mean(cloth, 1);
    assert(there < 0.01 && there > -0.05, 'it lands on it: ' + there);
    step(w, 120);
    assert(mean(cloth, 1) < there - 0.01 && mean(cloth, 1) > there - 0.3, 'and sinks slowly: ' + mean(cloth, 1));
    w.destroy();
}

// --- weed stands in still water, and leans with a current, the more the faster ---------------------------
{
    const lean = (flow) => {
        const w = D.createWorld();
        w.setWater({ height: 0, flow: [flow, 0, 0] });
        const weed = w.addThin({ ...weave(2, 24, (u, v) => [0.04 * u, -2 + 1.5 * v, 0.01 * v]), radius: 0.0008, mass: 0.05, bend: 3e-4, density: 940 });
        for (let i = 0; i < 3; i++) weed.hold(i);
        step(w, 240);
        const x = weed.positions(), at = x.length - 3;
        w.destroy();
        return { out: x[at], up: x[at + 1] + 2 };
    };
    const still = lean(0), slow = lean(0.2), fast = lean(1);
    assert(still.up > 1.45, 'it stands: ' + JSON.stringify(still));
    assert(slow.out > 0.3 && slow.up < still.up, 'it leans: ' + JSON.stringify(slow));
    assert(fast.out > 1.2 && fast.up < 0.6, 'it lies along a fast one: ' + JSON.stringify(fast));
}
let threw = 0;
{
    const w = D.createWorld();
    for (const o of [{ density: 0 }, { height: NaN }, 3]) try { w.setWater(o); } catch { threw++; }
    w.destroy();
}
assert(threw === 3, 'what is no water is refused');
