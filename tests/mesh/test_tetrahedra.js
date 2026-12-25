// bro.mesh.tetrahedra: whether what it makes is a sound filling of the body, on
// bodies whose volume is known, and what it refuses.

const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);

// Checks that hold for any result.
function check(m, what) {
    const { positions: p, tetrahedra: t, triangles: s } = m;
    const at = (v) => [p[3 * v], p[3 * v + 1], p[3 * v + 2]];
    const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
    const det = (a, b, c) => a[0] * (b[1] * c[2] - b[2] * c[1]) + a[1] * (b[2] * c[0] - b[0] * c[2]) + a[2] * (b[0] * c[1] - b[1] * c[0]);
    const faces = new Map();
    let volume = 0;
    for (let k = 0; k < t.length; k += 4) {
        const [a, b, c, d] = [t[k], t[k + 1], t[k + 2], t[k + 3]];
        const v = det(sub(at(b), at(a)), sub(at(c), at(a)), sub(at(d), at(a))) / 6;
        assert(v > 0, `${what}: tetrahedron ${k / 4} has volume ${v}`);
        volume += v;
        for (const f of [[b, c, d], [a, c, d], [a, b, d], [a, b, c]]) {
            const key = f.sort((x, y) => x - y).join();
            faces.set(key, (faces.get(key) || 0) + 1);
        }
    }
    let skin = 0;
    for (const n of faces.values()) {
        assert(n <= 2, `${what}: a face with ${n} tetrahedra`);
        if (n === 1) ++skin;
    }
    assert(skin === s.length / 3, `${what}: ${skin} outer faces, ${s.length / 3} triangles`);
    assert(m.source.length === skin, `${what}: a source for each triangle`);
    let enclosed = 0;
    const sides = new Set();
    for (let k = 0; k < s.length; k += 3) {
        const f = [s[k], s[k + 1], s[k + 2]];
        assert(faces.get([...f].sort((x, y) => x - y).join()) === 1, `${what}: triangle ${k / 3} is no outer face`);
        enclosed += det(at(f[0]), at(f[1]), at(f[2])) / 6;
        for (let i = 0; i < 3; ++i) sides.add(`${f[i]} ${f[(i + 1) % 3]}`);
    }
    assert(sides.size === s.length, `${what}: a side used twice`);
    for (const e of sides) assert(sides.has(e.split(' ').reverse().join(' ')), `${what}: the surface is open at ${e}`);
    near(m.volume, volume, 1e-9 * volume, `${what}: volume`);
    near(enclosed, volume, 1e-9 * volume, `${what}: volume within the triangles`);
    return volume;
}

const box = (lo, hi, inward = false) => {
    const positions = [];
    for (let i = 0; i < 8; ++i) positions.push(i & 1 ? hi[0] : lo[0], i & 2 ? hi[1] : lo[1], i & 4 ? hi[2] : lo[2]);
    const indices = [0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5];
    if (inward) for (let k = 0; k < indices.length; k += 3) [indices[k], indices[k + 1]] = [indices[k + 1], indices[k]];
    // (An Array would be read as float32, and 0.2 is no such number.)
    return { positions: Float64Array.from(positions), indices };
};
const both = (a, b) => ({ positions: Float64Array.from([...a.positions, ...b.positions]), indices: [...a.indices, ...b.indices.map((v) => v + a.positions.length / 3)] });

// A box stays a box, whichever way it faces.
{
    const m = bro.mesh.tetrahedra(box([0, 0, 0], [2, 1, 1]), { size: 0.4 });
    near(check(m, 'box'), 2, 1e-9, 'box volume');
    assert(m.error < 1e-9, `box: surface off by ${m.error}`);
    for (const [i, side] of [[0, 2], [1, 1], [2, 1]])
        for (let v = i; v < m.positions.length; v += 3) assert(m.positions[v] >= -1e-9 && m.positions[v] <= side + 1e-9, 'box: a point outside');
    console.log(`box: ${m.tetrahedra.length / 4} tetrahedra, angles ${m.smallestDihedral.toFixed(1)} to ${m.largestDihedral.toFixed(1)}, poor ${m.poor}`);
    near(check(bro.mesh.tetrahedra(box([0, 0, 0], [2, 1, 1], true), { size: 0.5 }), 'inward box'), 2, 1e-9, 'inward box volume');
    // Given triangles 4 and 5 are the side y = 0.
    let area = 0;
    m.source.forEach((s, k) => {
        if (s !== 4 && s !== 5) return;
        const [a, b, c] = [0, 1, 2].map((i) => m.triangles[3 * k + i] * 3);
        for (const v of [a, b, c]) near(m.positions[v + 1], 0, 1e-9, 'the side y = 0');
        area += Math.abs((m.positions[b] - m.positions[a]) * (m.positions[c + 2] - m.positions[a + 2]) - (m.positions[b + 2] - m.positions[a + 2]) * (m.positions[c] - m.positions[a])) / 2;
    });
    near(area, 2, 1e-9, 'area by source');
}

// A box within a box: a hollow.
near(check(bro.mesh.tetrahedra(both(box([0, 0, 0], [3, 3, 3]), box([1, 1, 1], [2, 2, 2], true)), { size: 0.6 }), 'hollow'), 26, 1e-8, 'hollow volume');

// A thin plate, thinner than the size asked for.
near(check(bro.mesh.tetrahedra(box([0, 0, 0], [4, 4, 0.2]), { size: 1 }), 'plate'), 3.2, 1e-8, 'plate volume');

// Curved: the volume of the given surface to within error times area, and a smaller error is a smaller error.
{
    const ball = bro.mesh.sphere(1, 48, 32), coarse = bro.mesh.tetrahedra(ball, { size: 0.5, error: 0.02 }), fine = ball.tetrahedra({ size: 0.5, error: 0.006 });
    for (const [m, error] of [[coarse, 0.02], [fine, 0.006]]) {
        near(check(m, `ball ${error}`), 4 * Math.PI / 3, 4 * Math.PI * (error + 0.006), `ball ${error}: volume`);
        assert(m.error <= 2 * error, `ball ${error}: off by ${m.error}`);
        console.log(`ball: ${m.tetrahedra.length / 4} tetrahedra, angles from ${m.smallestDihedral.toFixed(1)}, poor ${m.poor}`);
    }
    assert(fine.triangles.length > coarse.triangles.length, 'ball: a smaller error takes more triangles');
}
{
    const m = bro.mesh.tetrahedra(bro.mesh.cylinder(0.5, 1, 48), { size: 0.3, error: 0.01 });
    near(check(m, 'cylinder'), Math.PI / 2, 0.08, 'cylinder volume');
    let top = 0;
    for (let k = 1; k < m.positions.length; k += 3) if (m.positions[k] === 1) ++top;
    assert(top >= 12, `cylinder: ${top} points on the rim and the lid`);
}
near(check(bro.mesh.tetrahedra(bro.mesh.torus(1, 0.35, 48, 24), { size: 0.4, error: 0.02 }), 'ring'), 2 * Math.PI * Math.PI * 0.35 * 0.35, 0.4, 'ring volume');

// What it refuses, and that it says why.
const refuses = (f, words) => {
    let said = '';
    try { f(); } catch (e) { said = String(e.message); }
    assert(said.includes(words), `expected "${words}", got "${said}"`);
};
{
    const open = box([0, 0, 0], [1, 1, 1]);
    refuses(() => bro.mesh.tetrahedra({ ...open, indices: open.indices.slice(3) }), 'not closed');
    const turned = box([0, 0, 0], [1, 1, 1]);
    [turned.indices[0], turned.indices[1]] = [turned.indices[1], turned.indices[0]];
    refuses(() => bro.mesh.tetrahedra(turned), 'opposite ways');
    refuses(() => bro.mesh.tetrahedra(both(box([0, 0, 0], [1, 1, 1]), box([0.5, 0.5, 0.5], [2, 2, 2]))), 'crosses or touches itself');
    refuses(() => bro.mesh.tetrahedra(both(box([0, 0, 0], [3, 3, 3]), box([1, 1, 1], [2, 2, 2]))), 'inside another');
    refuses(() => bro.mesh.tetrahedra(box([0, 0, 0], [1, 1, 1]), { size: 0.02, most: 200 }), 'more than 200 points');
    refuses(() => bro.mesh.tetrahedra(box([0, 0, 0], [1, 1, 1]), { size: -1 }), 'size');
    refuses(() => bro.mesh.tetrahedra(7), 'required');
}
console.log('tetrahedra ok');
