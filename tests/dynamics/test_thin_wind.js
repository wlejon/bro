// Cloth in wind: a taut square takes what a plate does (lift too), and a flag flaps, the faster the harder it blows.
const D = bro.dynamics;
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

// --- a square metre in a frame, turned to the wind: its force as a share of half rho U^2 A -------------
const plate = (degrees) => {
    const w = D.createWorld({ gravity: [0, 0, 0] }), n = 12, U = 6, mass = 60, a = degrees * Math.PI / 180;
    const cloth = w.addThin({ ...weave(n, n, (u, v) => [Math.cos(a) * (u - 0.5), v - 0.5, Math.sin(a) * (u - 0.5)]), radius: 0.0005, mass: 0.2, bend: 1e-3, touchSelf: false, layers: 2, mask: 0 });
    const frame = w.addBox({ position: [0, 0, 0], half: [0.4, 0.4, 0.4], mass, layers: 4, mask: 0 });
    for (let j = 0; j <= n; j++) for (let i = 0; i <= n; i++) if (!i || !j || i === n || j === n) cloth.hold(j * (n + 1) + i, { body: frame });
    cloth.setWind([U, 0, 0]);
    for (let i = 0; i < 30; i++) w.step(1 / 60);
    const from = [...w.velocity(frame)];
    for (let i = 0; i < 60; i++) w.step(1 / 60);
    const [drag, , lift] = [...w.velocity(frame)].slice(0, 3).map((v, k) => (v - from[k]) * mass / (0.5 * 1.2 * U * U));
    w.destroy();
    return { drag, lift: Math.abs(lift) };
};
{
    const flat = plate(0), low = plate(20), square = plate(90);
    assert(flat.drag < 0.1 && flat.lift < 0.01, 'along the wind it takes hardly any: ' + JSON.stringify(flat));
    assert(low.lift > 0.4 && low.lift < 0.8 && low.drag < low.lift, 'at 20 degrees it lifts as a square plate does: ' + JSON.stringify(low));
    assert(square.drag > 0.9 && square.drag < 1.4 && square.lift < 0.05, 'square on it drags as one does: ' + JSON.stringify(square));
}

// --- a flag -----------------------------------------------------------------------------------------
const flag = (U) => {
    const w = D.createWorld(), nx = 24, ny = 16, W = 1.2, H = 0.8;
    const cloth = w.addThin({ ...weave(nx, ny, (u, v) => [u * W, -v * H, 0.01 * Math.sin(5 * u)]), radius: 0.0005, mass: 0.115, bend: 1e-5, damping: 0.5 });
    for (let j = 0; j <= ny; j++) cloth.hold(j * (nx + 1));
    cloth.setWind([U, 0, 0]);
    let turns = 0, was = 0, least = 9, most = -9, out = 0;
    for (let i = 1; i <= 300; i++) {
        w.step(1 / 60);
        if (i <= 120) continue;
        const x = cloth.positions(), e = 3 * ((ny >> 1) * (nx + 1) + nx), z = x[e + 2];
        if (z * was < 0) turns++;
        was = z;
        least = Math.min(least, z);
        most = Math.max(most, z);
        out += x[e] / W / 180;
    }
    w.destroy();
    return { out, swing: most - least, hz: turns / 2 / 3 };
};
{
    const light = flag(5), strong = flag(12);
    assert(light.out > 0.8 && light.swing > 0.2, 'at 5 m/s it flies: ' + JSON.stringify(light));
    assert(strong.swing > 0.15 && strong.hz > 1.5 * light.hz && strong.hz > 3, 'at 12 m/s it flaps faster: ' + JSON.stringify(strong));
}
