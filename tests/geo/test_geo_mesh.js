// bro.geo.triangulate: areas, edges and angles of what it makes, and the cases
// that rounding would spoil.

const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const g = bro.geo;

// Checks that hold for any mesh; the area is returned.
function check(m, what) {
    const { points: p, triangles: t, twins } = m;
    let area = 0, least = 180;
    for (let k = 0; k < t.length; k += 3) {
        const [a, b, c] = [t[k], t[k + 1], t[k + 2]].map((v) => [p[v * 2], p[v * 2 + 1]]);
        const s = ((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) / 2;
        assert(s > 0, `${what}: triangle ${k / 3} has area ${s}`);
        area += s;
        for (const [u, v, w] of [[a, b, c], [b, c, a], [c, a, b]]) {
            const x = Math.atan2(v[1] - u[1], v[0] - u[0]), y = Math.atan2(w[1] - u[1], w[0] - u[0]);
            least = Math.min(least, ((y - x + 4 * Math.PI) % (2 * Math.PI)) * 180 / Math.PI);
        }
    }
    near(m.smallestAngle, least, 1e-6, `${what}: smallest angle`);
    const next = (e) => (e % 3 === 2 ? e - 2 : e + 1);
    twins.forEach((n, e) => {
        if (n < 0) return;
        assert(twins[n] === e && t[n] === t[next(e)] && t[next(n)] === t[e], `${what}: side ${e} and its twin ${n} do not fit`);
    });
    return area;
}
const sides = (m) => {
    const out = new Set();
    m.triangles.forEach((v, e) => {
        const w = m.triangles[e % 3 === 2 ? e - 2 : e + 1];
        out.add(`${Math.min(v, w)} ${Math.max(v, w)}`);
    });
    return out;
};

// A square, bare: two triangles.
const square = [[0, 0], [1, 0], [1, 1], [0, 1]];
const bare = g.triangulate({ rings: [square] });
near(check(bare, 'square'), 1, 1e-15, 'square area');
assert(bare.triangles.length === 6, `a square has ${bare.triangles.length / 3} triangles`);
assert(bare.regions.every((r) => r === 1) && bare.edges.length === 8, 'square: region and edges');

// An edge across many points stays, though Delaunay would not have it.
let seed = 7;
const random = () => (seed = (seed * 48271) % 2147483647) / 2147483647;
const cloud = [[-0.1, 0.5], [1.1, 0.5], ...Array.from({ length: 600 }, () => [random(), random()])];
const crossed = g.triangulate({ points: cloud, edges: [[0, 1]] }, { hull: true });
check(crossed, 'cloud');
assert(sides(crossed).has('0 1'), 'the edge across the cloud is not there');
const free = g.triangulate(cloud);
near(check(free, 'free'), check(crossed, 'cloud'), 1e-12, 'the same hull');

// A lattice: every four points on one circle, whole rows on one line.
const lattice = [];
for (let y = 0; y <= 20; y++) for (let x = 0; x <= 20; x++) lattice.push([x * 0.1, y * 0.1]);
const grid = g.triangulate({ points: lattice, edges: [[0, 440], [20, 420]] }, { hull: true });
near(check(grid, 'lattice'), 4, 1e-12, 'lattice area');
assert(grid.triangles.length / 3 >= 800, `a lattice of 400 squares has ${grid.triangles.length / 3} triangles`);

// A concave outline, a hole in it, and an angle.
const ring = (x, y, r, n) => Array.from({ length: n }, (_, i) => [x + r * Math.cos(2 * Math.PI * i / n), y + r * Math.sin(2 * Math.PI * i / n)]);
const n = 40, hole = 20 * Math.sin(2 * Math.PI / n) * 0.25;
const ell = [[0, 0], [6, 0], [6, 2], [2, 2], [2, 6], [0, 6]];
const shape = g.triangulate({ rings: [ell, ring(1, 1, 0.5, n)] }, { angle: 28 });
near(check(shape, 'ell'), 20 - hole, 1e-9, 'area of an L with a hole');
assert(shape.complete && shape.thin === 0 && shape.smallestAngle >= 28 - 1e-9, `ell: ${shape.smallestAngle} degrees, ${shape.thin} thin`);
for (let i = 0; i < ell.length; i++) assert(shape.points[2 * i] === ell[i][0] && shape.points[2 * i + 1] === ell[i][1], 'given points keep their numbers');

// Sizes: everywhere, by place, and a region of its own.
const fine = g.triangulate({ rings: [square] }, { angle: 25, area: 0.001 });
near(check(fine, 'fine'), 1, 1e-12, 'fine area');
assert(fine.triangles.length / 3 >= 1000 && fine.triangles.length / 3 < 4000, `area 0.001: ${fine.triangles.length / 3} triangles`);
const graded = g.triangulate({ rings: [square] }, { angle: 25, size: (x) => 0.02 + 0.2 * x });
check(graded, 'graded');
let left = 0;
for (let k = 0; k < graded.triangles.length; k += 3) left += graded.points[graded.triangles[k] * 2] < 0.5;
assert(left > graded.triangles.length / 3 * 0.7, 'graded: most triangles are where the size is small');
const two = g.triangulate({
    points: [[0, 0], [2, 0], [2, 1], [0, 1], [1, 0], [1, 1]],
    edges: [[0, 4], [4, 1], [1, 2], [2, 5], [5, 3], [3, 0], [4, 5, 9]],
    regions: [{ at: [0.5, 0.5], marker: 1 }, { at: [1.5, 0.5], marker: 2, area: 0.01 }],
}, { angle: 25 });
near(check(two, 'two'), 2, 1e-12, 'two regions');
const ones = two.regions.filter((r) => r === 1).length, twos = two.regions.filter((r) => r === 2).length;
assert(ones + twos === two.regions.length && twos >= 100 && ones < twos, `regions: ${ones} and ${twos}`);
let length = 0;
two.markers.forEach((k, e) => {
    if (k === 9) length += Math.abs(two.points[two.edges[2 * e] * 2 + 1] - two.points[two.edges[2 * e + 1] * 2 + 1]);
});
near(length, 1, 1e-12, 'the edge between them, in its pieces');

// A corner sharper than the angle asked for must not go on for ever.
const sharp = g.triangulate({ rings: [[[0, 0], [10, 0], [10, 0.5]]] }, { angle: 30 });
near(check(sharp, 'sharp'), 2.5, 1e-12, 'a sharp corner');
assert(sharp.complete, `a sharp corner took ${sharp.points.length / 2} points`);

// A layer: two countries with a border between them.
const box = (x, w) => ({ type: 'Feature', properties: {}, geometry: { type: 'Polygon', coordinates: [[[x, 0], [x + w, 0], [x + w, 1], [x, 1], [x, 0]]] } });
const land = g.triangulate(g.withCrs(g.from({ type: 'FeatureCollection', features: [box(0, 1), box(1, 2)] }), 0), { angle: 20 });
near(check(land, 'layer'), 3, 1e-12, 'layer');
near(land.layer().area().reduce((a, b) => a + b, 0), 3, 1e-9, 'the mesh as a layer');
assert(new Set(land.regions).size === 2, 'a marker for each feature');

// What is wrong is said.
const says = (f, what) => {
    let message = '';
    try { f(); } catch (e) { message = String((e && e.message) || e); }
    assert(message.includes(what), `expected an error with '${what}', got '${message}'`);
};
says(() => g.triangulate({ points: square, edges: [[0, 2], [1, 3]] }, { hull: true }), 'crosses');
says(() => g.triangulate({ points: square, edges: [[0, 1]] }), 'enclose nothing');
says(() => g.triangulate([[0, 0], [1, 1], [2, 2]]), 'one line');
says(() => g.triangulate({ rings: [square] }, { size: () => { throw new Error('mine'); } }), 'mine');
