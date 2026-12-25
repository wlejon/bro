// bro.geo's networks and rounds, on some roads at the equator, where a hundredth of
// a degree is 1111.95 m.

const g = bro.geo;
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const bytes = (s) => new TextEncoder().encode(s);
const D = 1111.95;

// A square of streets at 36 km/h, 10 m/s, its south side open to the east only.
const streets = g.from({
    type: 'FeatureCollection',
    features: [
        ['South', [[0, 0], [0.01, 0]], 'yes'], ['East', [[0.01, 0], [0.01, 0.01]], null],
        ['North', [[0.01, 0.01], [0, 0.01]], null], ['West', [[0, 0.01], [0, 0]], null],
    ].map(([name, coordinates, oneway]) => ({ type: 'Feature', properties: { name, oneway }, geometry: { type: 'LineString', coordinates } })),
});
const net = g.network(streets, { speed: 36, oneway: 'oneway' });
assert(net.roads === 4, `roads: ${net.roads}`);

const way = net.route([[0.002, 0], [0.01, 0.005]]);
near(way.metres, 1.3 * D, 1, 'along two streets');
near(way.seconds, 0.13 * D, 1, 'in this time');
assert(way.steps.map((s) => `${s.direction} ${s.name}`).join() === 'start South,left East', JSON.stringify(way.steps));
near(way.layer.lineLength(0), way.metres, 0.5, 'the line is as long');

// Back against the one-way street is around the other three.
near(net.route([[0.01, 0.005], [0.002, 0]]).metres, 2.7 * D, 1, 'around');

const places = [[0.002, 0], [0.01, 0.005], [0.004, 0.01]];
const m = net.matrix(places);
for (let i = 0; i < 3; i++) {
    for (let j = 0; j < 3; j++) near(m.seconds[i * 3 + j], i === j ? 0 : net.route([places[i], places[j]]).seconds, 0.05, `matrix ${i}, ${j}`);
}

const again = g.openNetwork(net.bytes());
near(again.route(places).metres, net.route(places).metres, 1e-6, 'kept');

const s = net.snap([0.005, 0.001]);
near(s.distance, 0.1 * D, 0.5, 'to the road');
near(s.point[1], 0, 1e-9, 'the place on it');
assert(net.route([[1, 1], [0, 0]]) === null, 'too far from a road');

// A minute from a corner is 600 m of road each way.
const reached = net.reached([0.01, 0.01], 1);
near(reached.lineLength().reduce((a, b) => a + b, 0), 1200, 15, 'reached');
const areas = net.isochrones([0.01, 0.01], [1, 2]);
assert(areas.length === 2, `isochrones: ${areas.length}`);
const inside = (minutes, p) => g.at(areas.filter({ minutes }), p).length === 1;
assert(inside(1, [0.01, 0.006]) && !inside(1, [0.01, 0.002]) && inside(2, [0.01, 0.002]), 'near is within a minute, far is not');

// A lattice of streets of many speeds: the hierarchy finds what a plain search does.
let seed = 11;
const random = () => (seed = (seed * 48271) % 2147483647) / 2147483647;
const N = 12, lattice = [], cost = new Map();
for (let y = 0; y < N; y++) {
    for (let x = 0; x < N; x++) {
        for (const [dx, dy] of [[1, 0], [0, 1]]) {
            if (x + dx >= N || y + dy >= N || random() < 0.1) continue;
            const kmh = 20 + Math.floor(random() * 80), a = [x / 100, y / 100], b = [(x + dx) / 100, (y + dy) / 100];
            lattice.push({ type: 'Feature', properties: { kmh }, geometry: { type: 'LineString', coordinates: [a, b] } });
            const seconds = g.distance(a, b) * 3.6 / kmh, i = y * N + x, j = (y + dy) * N + x + dx;
            for (const [from, to] of [[i, j], [j, i]]) cost.set(from, [...(cost.get(from) || []), [to, seconds]]);
        }
    }
}
const plainSearch = (from) => {
    const best = new Array(N * N).fill(Infinity);
    best[from] = 0;
    for (let changed = true; changed;) {
        changed = false;
        for (const [i, list] of cost) for (const [j, c] of list) if (best[i] + c < best[j] - 1e-9) best[j] = best[i] + c, changed = true;
    }
    return best;
};
const city = g.network(g.from({ type: 'FeatureCollection', features: lattice }), { speed: 'kmh' });
const corners = [0, N - 1, 5 * N + 6, N * N - 1].filter((i) => cost.has(i));
const table = city.matrix(corners.map((i) => [(i % N) / 100, Math.floor(i / N) / 100]));
corners.forEach((from, a) => {
    const best = plainSearch(from);
    corners.forEach((to, b) => near(table.seconds[a * corners.length + b], best[to], 0.5, `from junction ${from} to ${to}`));
});

// A track some metres off the streets.
const track = [];
for (let i = 0; i <= 8; i++) track.push([0.001 + i * 0.001, i % 2 ? 0.00005 : -0.00005]);
for (let i = 1; i <= 8; i++) track.push([0.01 + (i % 2 ? 0.00005 : -0.00005), i * 0.001]);
const matched = net.match(track);
assert(matched.layer.length === 1, `one piece: ${matched.layer.length}`);
near(matched.layer.get(0, 'metres'), 1.7 * D, 15, 'the way it went');
near(matched.points[1], 0, 1e-9, 'on the street');

// OpenStreetMap: no left turn from the first way into the second, so by way of 4.
const osm = (rule) => bytes(`<?xml version="1.0"?><osm version="0.6">
<node id="1" lat="0" lon="0"/><node id="2" lat="0" lon="0.01"/><node id="3" lat="0.01" lon="0.01"/><node id="4" lat="0" lon="0.02"><tag k="amenity" v="cafe"/><tag k="name" v="Four"/></node>
<way id="11"><nd ref="1"/><nd ref="2"/><tag k="highway" v="residential"/></way>
<way id="12"><nd ref="2"/><nd ref="3"/><tag k="highway" v="residential"/></way>
<way id="13"><nd ref="2"/><nd ref="4"/><tag k="highway" v="residential"/></way>
<way id="14"><nd ref="4"/><nd ref="3"/><tag k="highway" v="residential"/></way>
<way id="15"><nd ref="1"/><nd ref="2"/><nd ref="3"/><nd ref="1"/><tag k="building" v="yes"/></way>
${rule ? '<relation id="21"><member type="way" ref="11" role="from"/><member type="node" ref="2" role="via"/><member type="way" ref="12" role="to"/><tag k="type" v="restriction"/><tag k="restriction" v="no_left_turn"/></relation>' : ''}
</osm>`);
const ends = [[0, 0], [0.01, 0.01]];
near(g.network(osm(false)).route(ends).metres, 2 * D, 2, 'left');
near(g.network(osm(true)).route(ends).metres, (2 + Math.SQRT2) * D, 5, 'no left turn');

const things = g.readOsm(osm(false), { where: { amenity: true, building: 'yes' }, tags: ['name'] });
assert(things.length === 2, `things: ${things.length}`);
const cafe = things.filter({ id: 'n4' });
assert(cafe.get(0, 'name') === 'Four' && cafe.type(0) === 'Point', JSON.stringify(cafe.toGeoJSON()));
assert(things.filter({ id: 'w15' }).type(0) === 'Polygon', 'a building is an area');

// Rounds. The corners of a square, given crosswise.
const round = g.tour([[0, 0], [0.01, 0.01], [0.01, 0], [0, 0.01]], { speed: 36 });
assert(round.order[0] === 0 && round.order[2] === 1, round.order.join());
near(round.seconds, 0.4 * D, 1, 'its time');
const across = g.tour([[0, 0], [0.03, 0], [0.01, 0], [0.02, 0]], { speed: 36, end: 'last' });
assert(across.order[3] === 3 && across.order.length === 4, across.order.join());

// Two vans of two, two jobs either side, and one too heavy for them.
const day = g.plan([{ at: [0.05, 0], load: 1 }, { at: [-0.05, 0], load: 1 }, { at: [0.051, 0], load: 1 }, { at: [-0.051, 0], load: 1 }, { at: [0.01, 0], load: 5 }], {
    depot: [0, 0], vehicles: [{ capacity: 2 }, { capacity: 2 }], speed: 36,
});
assert(day.rounds.length === 2 && day.left.join() === '4', JSON.stringify(day));
for (const r of day.rounds) assert(r.load === 2 && r.visits[0].job % 2 === r.visits[1].job % 2, JSON.stringify(r));
near(day.minutes, 4 * 0.51 * D / 60, 0.1, 'the time of both');
const late = g.plan([{ at: [0.01, 0], window: [60, 90], service: 5 }], { depot: [0, 0], speed: 36 });
near(late.rounds[0].visits[0].leaves, 65, 1e-6, 'waits for the window');

// A receiver; the second sentence has a wrong checksum.
const fixes = g.readNmea('$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n$GPGGA,123520,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*00\r\n');
assert(fixes.length === 1, `fixes: ${fixes.length}`);
const [lon, lat] = fixes.centroid(0);
near(lat, 48.1173, 1e-6, 'latitude');
near(lon, 11 + 31 / 60, 1e-6, 'longitude');
assert(fixes.get(0, 'altitude') === 545.4 && fixes.get(0, 'satellites') === 8, JSON.stringify(fixes.properties(0)));

console.log('bro.geo networks OK');
