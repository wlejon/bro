// bro.geo's rasters, on small grids whose answers are worked out by hand.

const g = bro.geo;
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const grid = (w, h, f, size = 1) => {
    const v = new Float32Array(w * h);
    for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) v[y * w + x] = f(x, y);
    return g.raster({ width: w, height: h, bounds: [500000, 5000000, 500000 + w * size, 5000000 + h * size], crs: 32633, values: v });
};
const at = (r, x, y) => r.band(0)[y * r.width + x];

// Values between pixels.
const four = g.raster({ width: 2, height: 2, bounds: [0, 0, 2, 2], crs: 32633, values: [1, 2, 3, 4] });
near(four.at([1, 1]), 2.5, 1e-6, 'the middle of four');
near(four.at([0.5, 1.5]), 1, 1e-6, 'the first pixel is at the top left');
assert(four.at([5, 5]) === null, 'nothing outside');
near(four.at([2 + 1e-9, 2 + 1e-9]), 2, 1e-6, 'the rim is in it, also when it comes out of a projection a hair beyond');
assert(four.pixel([1, 1]).join() === '1,1' && four.place(0, 0).join() === '0,2', 'pixels and places');

// There and back through a file.
const slopeEast = grid(600, 400, (x) => x);
for (const type of ['float32', 'int16', 'uint16']) {
    const bytes = g.encodeRaster(slopeEast, { type });
    const info = g.rasterInfo(bytes);
    assert(info.width === 600 && info.height === 400 && info.crs === 32633, `${type}: ${JSON.stringify(info)}`);
    const back = g.readRaster(bytes);
    assert(at(back, 599, 399) === 599 && at(back, 7, 200) === 7, `${type}: ${at(back, 599, 399)}, ${at(back, 7, 200)}`);
    near(back.bounds[0], 500000, 1e-6, 'the place');
}
const cog = g.encodeRaster(slopeEast);
const part = g.readRaster(cog, { bounds: [500100, 5000100, 500150, 5000120] });
assert(part.width === 50 && part.height === 20 && at(part, 0, 0) === 100, `a window: ${part.width}x${part.height}, ${at(part, 0, 0)}`);

// By parts, as from a server.
let file, piece, small, wrong;
g.openRaster(cog).then(async (f) => {
    file = f;
    piece = await f.read({ bounds: [500250, 5000100, 500300, 5000200] });
    small = await f.read({ width: 150 });
}).catch((e) => { wrong = e; });
assert(waitUntil(() => small || wrong) && !wrong, `the parts come: ${wrong && wrong.message}`);
assert(file.crs === 32633 && file.overviews.length > 0, `overviews: ${JSON.stringify(file.overviews)}`);
assert(piece.width === 50 && piece.height === 100 && at(piece, 0, 0) === 250 && at(piece, 49, 99) === 299, `a part over two tiles: ${at(piece, 0, 0)}, ${at(piece, 49, 99)}`);
assert(small.width < 600, `a smaller copy: ${small.width}`);
near(small.at([500300, 5000200]), 299.5, 0.5, 'and right');

// Map algebra.
const c = g.calc('a * 2 + (b > 2 ? 1 : 0)', { a: four, b: [four, 0] });
assert(Array.from(c.band(0)).join() === '2,4,7,9', Array.from(c.band(0)).join());

// The shape of the land: a metre up for each metre east.
const plane = grid(9, 9, (x) => x * 10, 10);
near(at(g.slope(plane), 4, 4), 45, 0.1, 'slope');
near(at(g.aspect(plane), 4, 4), 270, 0.1, 'down is west');
near(at(g.hillshade(grid(5, 5, () => 3)), 2, 2), Math.SQRT1_2, 1e-3, 'level ground lit from 45 degrees');

const wall = grid(9, 9, (x) => (x === 5 ? 50 : 0), 10);
const seen = g.viewshed(wall, [500015, 5000045]);
assert(at(seen, 3, 4) === 1 && at(seen, 5, 4) === 1 && at(seen, 7, 4) === 0, `before, on and behind a wall: ${at(seen, 3, 4)} ${at(seen, 5, 4)} ${at(seen, 7, 4)}`);

// A valley: everything runs to its middle and out at the bottom.
const water = g.drainage(grid(5, 5, (x, y) => Math.abs(x - 2) * 10 + 4 - y));
assert(at(water.flow, 2, 4) === 25, `all of it: ${at(water.flow, 2, 4)}`);
assert(water.watersheds([[500002.5, 5000000.5]], { snap: 0 }).range().count === 25, 'one watershed');
const streams = water.streams(4);
assert(streams.length === 1 && streams.get(0, 'order') === 1 && streams.vertices === 5, `streams: ${JSON.stringify(streams.properties(0))}, ${streams.vertices} vertices`);

// By area: the left two of four columns of 0 to 15.
const numbers = grid(4, 4, (x, y) => y * 4 + x);
const half = g.from('POLYGON((500000 5000000, 500002 5000000, 500002 5000004, 500000 5000004, 500000 5000000))', { crs: 'keep', from: 32633 });
const z = g.zonal(numbers, half, { prefix: 'v_' });
assert(z.get(0, 'v_count') === 8 && z.get(0, 'v_sum') === 52 && z.get(0, 'v_mean') === 6.5, JSON.stringify(z.properties(0)));

const burnt = g.rasterize(half, { like: numbers, value: 7, background: 0 });
assert(at(burnt, 1, 3) === 7 && at(burnt, 2, 0) === 0, 'burnt');
const patches = g.vectorize(burnt);
assert(patches.length === 2, `patches: ${patches.length}`);
near(patches.filter({ value: 7 }).area(0), 8, 1e-6, 'the area comes back');

// Three patches that meet on a straight side share their borders: a over b and c.
const three = g.vectorize(g.raster({ width: 4, height: 2, bounds: [0, 0, 4, 2], crs: 32633, values: [1, 1, 1, 1, 2, 2, 3, 3] }));
near(g.borders(three, 'inner').lineLength().reduce((a, b) => a + b, 0), 5, 1e-9, 'the borders between them');

// Mosaic and warp.
const east = g.raster({ width: 2, height: 2, bounds: [1, 0, 3, 2], crs: 32633, values: [9, 9, 9, 9] });
const both = g.mosaic([four, east]);
assert(both.width === 3 && at(both, 0, 0) === 1 && at(both, 1, 0) === 2 && at(both, 2, 0) === 9, `the first wins: ${Array.from(both.band(0)).join()}`);
assert(at(g.mosaic([four, east], { rule: 'max' }), 1, 0) === 9, 'the greatest wins');
const level = g.warp(g.raster({ width: 20, height: 20, bounds: [10, 45, 11, 46], values: new Float32Array(400).fill(5) }), { crs: 3857 });
assert(level.crs === 3857, 'another system');
near(at(level, level.width >> 1, level.height >> 1), 5, 1e-5, 'the same value');
near(level.bounds[0], 10 * 111319.4908, 2, 'the same place');

// Contours go through the pixels' middles.
const line = g.contours(plane, { levels: [35] });
near(line.bounds[0], 500040, 1e-3, 'a contour of 35 between 30 at x = 35 and 40 at x = 45');

// Pictures.
const image = g.rasterImage(grid(3, 1, (x) => (x === 2 ? NaN : x)), { ramp: 'gray' });
assert(Array.from(image.data).join() === '0,0,0,255,255,255,255,255,0,0,0,0', Array.from(image.data).join());

// Meshes.
const mesh = g.terrainMesh(plane, { error: 0.01 });
assert(mesh.indices.length % 3 === 0 && mesh.positions.length === mesh.normals.length && mesh.uvs.length / 2 === mesh.positions.length / 3, 'whole');
let low = Infinity, high = -Infinity, up = 0;
for (let i = 1; i < mesh.positions.length; i += 3) low = Math.min(low, mesh.positions[i]), high = Math.max(high, mesh.positions[i]), up += mesh.normals[i] > 0 ? 1 : 0;
near(high - low, 80, 1e-3, 'its heights');
assert(up === mesh.positions.length / 3, 'every normal is up');
const [a, b, d] = [0, 1, 2].map((k) => Array.from(mesh.positions.slice(mesh.indices[k] * 3, mesh.indices[k] * 3 + 3)));
assert((b[2] - a[2]) * (d[0] - a[0]) - (b[0] - a[0]) * (d[2] - a[2]) > 0, 'triangles are counterclockwise from above');

console.log('bro.geo raster OK');
