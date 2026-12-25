// bro.geo's geometry against answers worked out by hand: measures, coordinate
// systems, overlays, searches, joins, triangles, bins and contours.

const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const g = bro.geo;
const R = 6371008.8;
const square = (x, y, s, properties) => ({ type: 'Feature', properties: properties || {}, geometry: { type: 'Polygon', coordinates: [[[x, y], [x + s, y], [x + s, y + s], [x, y + s], [x, y]]] } });
const layer = (...features) => g.from({ type: 'FeatureCollection', features });
const plane = (...features) => g.withCrs(layer(...features), 0);
const total = (l) => l.area().reduce((a, b) => a + b, 0);

// Measures.
near(g.distance([0, 0], [90, 0]), R * Math.PI / 2, 2000, 'a quarter of the equator');
near(g.distance([0, 0], [1, 0], { ellipsoid: true }), 111319.491, 0.01, 'a degree along the ellipsoid');
near(g.bearing([0, 0], [10, 0]), 90, 1e-9, 'due east');
near(g.between([0, 0], [90, 0], 0.5)[0], 45, 1e-9, 'half way');
const there = g.destination([5, 50], 30, 100000);
near(g.distance([5, 50], there), 100000, 0.01, 'there and back');
near(layer(square(0, 0, 1)).area(0), 1.2364e10, 2e7, 'a square degree at the equator');

// Coordinate systems: known places, and back again.
const web = g.transform([180, 0], 3857);
near(web[0], 20037508.342789, 1e-3, 'the edge of Web Mercator');
const utm = g.transform([3, 0], 32631);
near(utm[0], 500000, 1e-3, 'UTM false easting');
near(utm[1], 0, 1e-3, 'UTM at the equator');
for (const [code, at] of [[27700, [-1.5, 52.5]], [2154, [2.35, 48.86]], [3035, [10, 50]], [5070, [-96, 40]], [3031, [30, -75]], [3413, [-20, 80]], [32719, [-70, -30]], [8857, [100, 60]]]) {
    const back = g.transform(g.transform(at, code), 4326, code);
    near(back[0], at[0], 1e-6, `longitude through EPSG:${code}`);
    near(back[1], at[1], 1e-6, `latitude through EPSG:${code}`);
}
// The Ordnance Survey's worked example is E 651409.903, N 313177.270 on OSGB36.
const caister = g.transform([1 + 43 / 60 + 4.5177 / 3600, 52 + 39 / 60 + 27.2531 / 3600], 27700, 4277);
near(caister[0], 651409.903, 0.01, 'the Ordnance Survey example, east');
near(caister[1], 313177.270, 0.01, 'the Ordnance Survey example, north');

// Overlays on the plane, where areas are plain.
const a = plane(square(0, 0, 10, { a: 1 })), b = plane(square(5, 5, 10, { b: 2 }));
near(total(g.clip(a, b)), 25, 1e-6, 'intersection');
near(total(g.subtract(a, b)), 75, 1e-6, 'difference');
near(total(g.union([a, b])), 175, 1e-6, 'union');
near(total(g.clip(a, [2, 2, 4, 4])), 4, 1e-6, 'a box');
const both = g.intersect(a, b, { prefix: 'b_' });
assert(both.length === 1 && both.get(0, 'a') === 1 && both.get(0, 'b_b') === 2, `properties of both: ${JSON.stringify(both.properties(0))}`);
const side = g.union(plane(square(0, 0, 1), square(1, 0, 1)));
near(total(side), 2, 1e-9, 'neighbours joined');
assert(side.length === 1 && side.type(0) === 'Polygon', `neighbours make one polygon, not ${side.type(0)}`);
near(total(g.subtract(plane(square(0, 0, 10)), plane(square(4, 4, 2)))), 96, 1e-6, 'a hole');
const grouped = g.union(plane(square(0, 0, 1, { k: 'x' }), square(1, 0, 1, { k: 'x' }), square(9, 0, 1, { k: 'y' })), 'k');
assert(grouped.length === 2 && grouped.filter({ k: 'x' }).get(0, 'count') === 2, 'union by a property');
const bow = g.withCrs(g.from('POLYGON((0 0, 2 2, 2 0, 0 2, 0 0))'), 0);
near(total(g.repair(bow)), 2, 1e-6, 'a bow tie repaired');

// Random triangles: what is in both and what is in one only make up the whole.
let seed = 7;
const random = () => (seed = (seed * 48271) % 2147483647) / 2147483647;
for (let round = 0; round < 40; round++) {
    const some = () => plane(...Array.from({ length: 6 }, () => {
        const p = Array.from({ length: 3 }, () => [random() * 10, random() * 10]);
        return { type: 'Feature', properties: {}, geometry: { type: 'Polygon', coordinates: [[...p, p[0]]] } };
    }));
    const p = g.union(some()), q = g.union(some());
    near(total(g.clip(p, q)) + total(g.subtract(p, q)), total(p), 1e-4, `round ${round}: in and out`);
    near(total(g.union([p, q])), total(p) + total(q) - total(g.clip(p, q)), 1e-4, `round ${round}: union`);
}

// Buffers.
near(g.buffer([[10, 60]], 1000).area(0), Math.PI * 1e6, 2e4, 'a kilometre around a place');
near(total(g.buffer(plane(square(0, 0, 10)), -1)), 64, 1e-3, 'shrunk by one');

// A border two features share is simplified once.
const wiggle = Array.from({ length: 41 }, (_, i) => [5 + (i % 2) * 0.01, i / 4]);
const ring = (far) => [...wiggle, [far, 10], [far, 0], wiggle[0]];
const pair = plane({ type: 'Feature', properties: {}, geometry: { type: 'Polygon', coordinates: [ring(0)] } }, { type: 'Feature', properties: {}, geometry: { type: 'Polygon', coordinates: [ring(10)] } });
const simple = g.simplify(pair, { tolerance: 0.5 });
assert(simple.vertices < pair.vertices / 3, `simplified to ${simple.vertices} of ${pair.vertices}`);
near(total(simple), 100, 1e-6, 'no gap between neighbours');
assert(g.borders(simple, 'inner').length === 1, 'one border between two');

// Finding.
const grid = plane(...Array.from({ length: 100 }, (_, i) => square((i % 10) * 10, Math.floor(i / 10) * 10, 10, { i })));
assert(Array.from(g.at(grid, [25, 37])).join() === '32', `in cell 32, not ${Array.from(g.at(grid, [25, 37]))}`);
// A shape of many vertices is looked at in bands, from its lowest to its highest place.
const wheel = plane({ type: 'Feature', properties: {}, geometry: { type: 'Polygon', coordinates: [Array.from({ length: 129 }, (_, i) => [Math.cos(i % 128 / 64 * Math.PI) * 10, Math.sin(i % 128 / 64 * Math.PI) * 10])] } });
for (const y of [-9.99, -9.4, -5, 0, 5, 9.4, 9.99]) assert(g.at(wheel, [0.01, y]).length === 1, `in the wheel at ${y}`);
for (const p of [[0, 10.01], [0, -10.01], [7.2, 7.2], [-9, 9.5]]) assert(g.at(wheel, p).length === 0, `not in the wheel at ${p}`);
assert(g.search(grid, [1, 1, 12, 12]).length === 4, 'four cells meet the box');
const places = g.from([{ name: 'Paris', lon: 2.35, lat: 48.86 }, { name: 'Fiji', lon: 178, lat: -18 }]);
const close = g.nearest(places, [-179, -18]);
assert(places.get(close[0].index, 'name') === 'Fiji' && close[0].distance < 330000, 'nearest across the antimeridian');
const things = g.withCrs(g.from([{ lon: 5, lat: 5, v: 1 }, { lon: 6, lat: 5, v: 3 }, { lon: 15, lat: 5, v: 10 }]), 0);
assert(g.join(things, grid, { prefix: 'c_' }).get(2, 'c_i') === 1, 'joined by place');
const tally = g.tally(grid, things, { value: 'v' });
assert(tally.get(0, 'count') === 2 && tally.get(0, 'sum') === 4 && tally.get(0, 'max') === 3 && tally.get(5, 'count') === 0, JSON.stringify(tally.properties(0)));

// Triangles are empty of other points, and Voronoi's cells fill the box.
const cloud = Array.from({ length: 200 }, () => [random() * 100, random() * 100]);
const { triangles, halfedges } = g.delaunay(cloud);
assert(triangles.length === halfedges.length && triangles.length % 3 === 0, 'whole triangles');
let covered = 0;
for (let t = 0; t < triangles.length; t += 3) {
    const [p, q, r] = [cloud[triangles[t]], cloud[triangles[t + 1]], cloud[triangles[t + 2]]];
    const d = 2 * (p[0] * (q[1] - r[1]) + q[0] * (r[1] - p[1]) + r[0] * (p[1] - q[1]));
    covered += Math.abs(d) / 4;
    const s = (v) => v[0] * v[0] + v[1] * v[1];
    const x = (s(p) * (q[1] - r[1]) + s(q) * (r[1] - p[1]) + s(r) * (p[1] - q[1])) / d, y = (s(p) * (r[0] - q[0]) + s(q) * (p[0] - r[0]) + s(r) * (q[0] - p[0])) / d;
    const reach = Math.hypot(p[0] - x, p[1] - y);
    for (const c of cloud) assert(Math.hypot(c[0] - x, c[1] - y) > reach - 1e-6, `triangle ${t / 3} has a point within its circle`);
}
assert(covered > 8000 && covered < 10000, `the triangles cover ${covered}`);
const cells = g.voronoi(g.withCrs(g.from(cloud), 0), [0, 0, 100, 100]);
assert(cells.length === 200, `${cells.length} cells`);
near(total(cells), 10000, 1e-3, 'cells fill the box');

const bins = g.bins(g.withCrs(g.from(cloud), 0), { size: 20 });
assert(bins.column('count').reduce((x, y) => x + y, 0) === 200, 'every point is in a bin');

// A cone's contours are circles.
const size = 101, values = new Float64Array(size * size);
for (let y = 0; y < size; y++) for (let x = 0; x < size; x++) values[y * size + x] = Math.hypot(x - 50, y - 50);
const cone = g.contours({ values, width: size, height: size }, { levels: [10, 20, 30] });
assert(cone.length === 3, `${cone.length} levels`);
near(cone.lineLength(1), 2 * Math.PI * 20, 0.5, 'a contour is a circle');
const bands = g.contours({ values, width: size, height: size }, { levels: [10, 20, 30], bands: true });
near(bands.area(0), Math.PI * 300, 5, 'the band from 10 to 20');

console.log('bro.geo shapes OK');
