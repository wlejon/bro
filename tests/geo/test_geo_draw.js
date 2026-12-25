// bro.geo's drawing: projections there and back, cuts at the antimeridian and the
// horizon, labels, scale bars, tilesets and the map view.

const g = bro.geo;
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);

for (const name of ['mercator', 'transverseMercator', 'utm', 'equirectangular', 'albers', 'lambertConformal', 'equalEarth', 'naturalEarth', 'robinson', 'orthographic', 'azimuthalEqualArea', 'azimuthalEquidistant', 'stereographic', 'gnomonic']) {
    const p = g.projection(name, { center: [10, 45], scale: 500, translate: [400, 300] });
    const middle = p.project([10, 45]);
    near(middle[0], 400, 1e-6, `${name}: the centre`);
    near(middle[1], 300, 1e-6, `${name}: the centre`);
    for (const at of [[10, 45], [14, 41], [3, 52]]) {
        const back = p.invert(p.project(at));
        near(back[0], at[0], 1e-6, `${name}: longitude`);
        near(back[1], at[1], 1e-6, `${name}: latitude`);
    }
    // East is right and north is up.
    assert(p.project([11, 45])[0] > 400 && p.project([10, 46])[1] < 300, `${name}: the right way up`);
}

// The far side of the globe is not there.
const globe = g.projection('orthographic', { center: [0, 0], scale: 100, translate: [100, 100] });
assert(globe.project([180, 0]) === null && globe.invert([300, 300]) === null, 'beyond the horizon');

// The whole globe fitted to a box.
const world = g.projection('equalEarth', { box: [0, 0, 800, 400] });
const edge = g.graticule({ step: 30 });
const box = world.bounds(edge);
assert(box[0] >= -0.5 && box[1] >= -0.5 && box[2] <= 800.5 && box[3] <= 400.5, `within the box: ${box}`);

// A shape over the antimeridian is cut in two, with none of it across the map.
const across = g.from('POLYGON((170 -10, 190 -10, 190 10, 170 10, 170 -10))');
const flat = g.projection('equirectangular', { scale: 100 });
const runs = flat.runs(across);
assert(runs.kinds.length === 2, `cut into ${runs.kinds.length}`);
for (let i = 0; i < runs.xy.length; i += 2) assert(Math.abs(runs.xy[i]) > 290, `a vertex at ${runs.xy[i]}`);

// A great circle bends.
const line = g.from('LINESTRING(-60 50, 60 50)');
const top = g.projection('equirectangular', { scale: 100 }).bounds(line);
near(-top[1] / 100 * 180 / Math.PI, Math.atan(Math.tan(50 * Math.PI / 180) / Math.cos(Math.PI / 3)) * 180 / Math.PI, 0.5, 'the highest point of a great circle');

assert(/^M[-\d.,LMZ]+$/.test(flat.svg(across)), flat.svg(across).slice(0, 60));

// Labels keep apart, the important ones first.
const placed = g.placeLabels([{ x: 50, y: 50, width: 40, height: 10 }, { x: 55, y: 52, width: 40, height: 10, priority: 2 }, { x: 200, y: 50, width: 40, height: 10 }]);
assert(placed.map((l) => l.index).join() === '1,2', placed.map((l) => l.index).join());

// By an edge a label goes to the side where all of it is seen, and over the edge only where there is none.
const dot = (x, width) => ({ x, y: 50, width, height: 10, radius: 3 }), spots = (o) => g.placeLabels([dot(190, 60), dot(100, 400)], { bounds: [0, 0, 200, 100], ...o }).map((l) => l.spot).join();
assert(spots({}) === 'left', spots({}));
assert(spots({ cut: true }) === 'left,left',spots({ cut: true }));

const mercator = g.projection('mercator', { center: [0, 0], scale: 6371.0088, translate: [0, 0] });
const bar = g.scaleBar(mercator, { at: [0, 0], maxWidth: 120 });
assert(bar.label === '100 km', bar.label);
near(bar.width, 100, 0.5, 'a kilometre to the pixel');

// The map view, over a layer and over tiles made here.
const square = (x0, y0, x1, y1) => Object.assign(g.from({ type: 'Feature', properties: { name: 'Land' }, geometry: { type: 'Polygon', coordinates: [[[x0, y0], [x1, y0], [x1, y1], [x0, y1], [x0, y0]]] } }), { name: 'land' });
const land = square(-20, -20, 20, 20);
const canvas = document.createElement('canvas');
canvas.width = canvas.height = 256;
document.body.appendChild(canvas);
const ctx = canvas.getContext('2d', { willReadFrequently: true });
const colorAt = (x, y) => Array.from(ctx.getImageData(Math.round(x), Math.round(y), 1, 1).data).slice(0, 3).join();

const map = g.view(canvas, { center: [0, 0], zoom: 1, background: '#0000ff', layers: [{ layer: land, fill: '#ff0000' }] });
map.draw();
assert(colorAt(128, 128) === '255,0,0', `land is ${colorAt(128, 128)}`);
assert(colorAt(5, 5) === '0,0,255', `sea is ${colorAt(5, 5)}`);
const pixel = map.project([15, 10]), back = map.unproject(pixel);
near(back[0], 15, 1e-9, 'the view there and back');
near(back[1], 10, 1e-9, 'the view there and back');
assert(map.pick([128, 128])[0].properties.name === 'Land' && map.pick([5, 5]).length === 0, 'picked');
map.fitBounds([-20, -20, 20, 20], { padding: 10 });
map.draw();
near(map.project([0, 20])[1], 10, 0.01, 'fitted from top');
near(map.project([0, -20])[1], 246, 0.01, 'to bottom');
assert(map.project([-20, 0])[0] >= 10, 'and within the sides');

// Away from longitude 0 a layer is where the view says it is.
map.layers = [{ layer: square(110, 20, 130, 40), fill: '#ff0000' }];
map.setView({ center: [120, 30], zoom: 3 });
map.draw();
near(map.project([120, 30])[0], 128, 1e-6, 'the centre of the view');
for (const [place, color] of [[[120, 30], '255,0,0'], [[111, 21], '255,0,0'], [[129, 39], '255,0,0'], [[108, 30], '0,0,255'], [[132, 30], '0,0,255'], [[120, 17], '0,0,255']]) {
    const [x, y] = map.project(place);
    assert(colorAt(x, y) === color, `${place} is ${colorAt(x, y)}, not ${color}`);
}

// A raster, in a system of its own, lies where layers do: red in the north, green
// in the south.
const half = g.raster({ width: 40, height: 40, bounds: [110, 20, 130, 40], values: Float32Array.from({ length: 1600 }, (_, i) => (i < 800 ? 0 : 1)) });
for (const raster of [half, g.warp(half, { crs: 32650, resampling: 'nearest' })]) {
    map.layers = [{ raster, ramp: ['#ff0000', '#00ff00'], range: [0, 1], resampling: 'nearest' }];
    map.setView({ center: [120, 30], zoom: 3 });
    map.draw();
    for (const [place, color] of [[[120, 34], '255,0,0'], [[120, 26], '0,255,0'], [[107, 30], '0,0,255'], [[120, 44], '0,0,255']]) {
        const [x, y] = map.project(place);
        assert(colorAt(x, y) === color, `the raster in ${raster.crs}: ${place} is ${colorAt(x, y)}, not ${color}`);
    }
}
// Hillshade alone leaves level ground as it is.
map.layers = [{ raster: g.raster({ like: half, fill: 5 }), hillshade: true }];
map.draw();
assert(colorAt(128, 128) === '0,0,255', `level ground is ${colorAt(128, 128)}`);

const tiles = new g.Tileset({ type: 'vector', minZoom: 0, maxZoom: 4 }, async (z, x, y) => g.writeTile(land, z, x, y));
map.layers = [{ tiles, rules: [{ source: 'land', fill: '#00ff00' }] }];
map.setView({ center: [0, 0], zoom: 2 });
map.draw();
assert(waitUntil(() => map.settled), 'the tiles come');
map.draw();
assert(colorAt(128, 128) === '0,255,0', `land from tiles is ${colorAt(128, 128)}`);
assert(colorAt(2, 2) === '0,0,255', `sea beside the tiles is ${colorAt(2, 2)}`);
map.close();

console.log('bro.geo draw OK');
