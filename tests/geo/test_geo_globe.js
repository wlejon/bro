// What needs the whole globe: buffers at a pole and over the antimeridian, polygons
// larger than a hemisphere, datums with a date, and tilesets written and read.

const g = bro.geo;
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const R = 6371008.8;
const cap = (metres) => 2 * Math.PI * R * R * (1 - Math.cos(metres / R));

// A circle has the same area wherever it is, and those within it are within.
for (const place of [[0, 0], [30, 60], [179.9, 10], [0, 90], [45, 88], [0, -90]]) {
    for (const metres of [1000, 500000]) {
        const b = g.buffer([place], metres);
        assert(b.length === 1, 'one circle');
        near(b.area(0) / cap(metres), 1, 0.01, `the area of ${metres} m around ${place}`);
        assert(b.bounds[0] >= -180 && b.bounds[2] <= 180, `cut at the antimeridian: ${b.bounds}`);
        for (let bearing = 5; bearing < 360; bearing += 50) {
            assert(g.at(b, g.destination(place, bearing, metres * 0.95)).length === 1, `${metres} m around ${place}: inside at ${bearing}`);
            assert(g.at(b, g.destination(place, bearing, metres * 1.05)).length === 0, `${metres} m around ${place}: outside at ${bearing}`);
        }
    }
}
// More than a hemisphere.
near(g.buffer([[20, 30]], 12000000).area(0) / cap(12000000), 1, 0.01, 'most of the globe');

// An outline around the north pole at 60 degrees, and the same the other way round,
// which is all the rest.
const ring = Array.from({ length: 36 }, (_, i) => [i * 10 - 180, 60]);
const outline = (points) => g.fromArrays({ xy: new Float64Array(points.flat()), parts: new Uint32Array([0, 36]), kinds: new Uint8Array([2]), features: new Uint32Array([0, 1]), crs: 4326 });
const north = g.fold(outline(ring)), rest = g.fold(outline([...ring].reverse()));
assert(g.at(north, [33, 89]).length === 1 && g.at(north, [33, 0]).length === 0, 'the north');
assert(g.at(rest, [33, 89]).length === 0 && g.at(rest, [33, 0]).length === 1 && g.at(rest, [-120, -80]).length === 1, 'the rest');
near((north.area(0) + rest.area(0)) / (4 * Math.PI * R * R), 1, 0.01, 'both are the globe');

// Europe has drifted some 2.5 cm a year from WGS84 since 1989.
const moved = (from, place, date) => g.distance(place, g.transform(place, 4326, from, { date }));
near(moved(4258, [10, 50], 2026), 0.93, 0.15, 'ETRS89 in 2026');
near(moved(4258, [10, 50], 1989), 0, 0.2, 'ETRS89 in 1989');
const america = moved(4269, [-100, 40], 2026);
assert(america > 0.7 && america < 2.5, `NAD83: ${america}`);
const there = g.transform([10, 50], 4326, 4258, { date: 2026 }), back = g.transform(there, 4258, 4326, { date: 2026 });
near(g.distance(back, [10, 50]), 0, 0.001, 'there and back');
near(g.distance(g.transform([10, 50], 4326, 4258), [10, 50]), 0, 1e-6, 'without a date they are one');

// A tileset there and back.
const land = Object.assign(g.from({ type: 'Feature', properties: { name: 'Land' }, geometry: { type: 'Polygon', coordinates: [[[-20, -20], [20, -20], [20, 20], [-20, 20], [-20, -20]]] } }), { name: 'land' });
const spots = Object.assign(g.from([{ lon: 5, lat: 5, kind: 'a' }, { lon: -100, lat: 40, kind: 'b' }]), { name: 'spots' });
const bytes = g.writeTileset([land, spots], { maxZoom: 5, name: 'Test', metadata: { attribution: 'me' } });
let tiles, top, deep, none, wrong;
g.openTiles(bytes).then(async (t) => {
    tiles = t;
    top = await t.layers(0, 0, 0);
    deep = await t.layers(5, 16, 15);  // 0 to 11.25 degrees east and north
    none = await t.tile(5, 31, 31);
}).catch((e) => { wrong = e; });
assert(waitUntil(() => none !== undefined || wrong) && !wrong, `the tiles come: ${wrong && wrong.message}`);
assert(tiles.name === 'Test' && tiles.type === 'vector' && tiles.maxZoom === 5 && tiles.metadata.attribution === 'me', JSON.stringify(tiles.metadata));
assert(top.map((l) => l.name).sort().join() === 'land,spots', top.map((l) => l.name).join());
near(top.find((l) => l.name === 'land').bounds[2], 20, 0.1, 'the land is where it was');
const spot = deep.find((l) => l.name === 'spots');
assert(spot && spot.length === 1 && spot.get(0, 'kind') === 'a', 'a point in its tile');
near(spot.centroid(0)[0], 5, 0.01, 'and in its place');
assert(none === null, 'no tile where there is nothing');

console.log('bro.geo globe OK');
