// bro.geo.map, on a made-up country: what is on the map, that names keep apart, and
// that the canvas, the SVG and the PDF are all there.

const g = bro.geo;
const box = (x0, y0, x1, y1) => [[[x0, y0], [x1, y0], [x1, y1], [x0, y1], [x0, y0]]];
const feature = (type, coordinates, properties) => ({ type: 'Feature', properties, geometry: { type, coordinates } });
const layer = (...features) => g.from({ type: 'FeatureCollection', features });

const countries = layer(feature('Polygon', box(0, 40, 10, 50), { NAME: 'Westland', people: 10 }), feature('Polygon', box(10, 40, 20, 50), { NAME: 'Eastland', people: 90 }), feature('Polygon', box(12, 51, 12.001, 51.001), { NAME: 'Speck', people: 1 }));
const river = layer(feature('LineString', [[1, 42], [6, 42.5], [12, 42], [19, 42.4]], { name: 'Long River' }));
const cities = layer(feature('Point', [5, 47], { NAME: 'Alpha', people: 900 }), feature('Point', [5.01, 47.01], { NAME: 'Beside', people: 5 }), feature('Point', [15, 47], { NAME: 'Beta', people: 300 }));
const relief = g.raster({ width: 100, height: 60, bounds: [0, 40, 20, 50], values: Float32Array.from({ length: 6000 }, (_, i) => 1500 + 1500 * Math.sin((i % 100) / 6)) });

const spec = {
    title: 'Two Lands', subtitle: 'A test', source: 'Made up', width: 700, height: 520, graticule: true, inset: true, hillshade: relief,
    layers: [{ data: countries, as: 'country', title: 'Land' }, { data: river, as: 'river' }, { data: cities, as: 'city', priority: 'people' }],
};
const map = g.map(spec);
const names = map.labels.map((l) => l.text);
for (const n of ['Westland', 'Eastland', 'Long River', 'Alpha', 'Beta']) assert(names.includes(n), `${n} is among ${names.join()}`);
assert(!names.includes('Speck'), 'what is too small to see has no name');

// Names of points keep apart, and everything stays in the frame.
const boxes = map.labels.filter((l) => l.box).map((l) => l.box);
for (let i = 0; i < boxes.length; i++) {
    for (let j = 0; j < i; j++) assert(boxes[i][0] >= boxes[j][2] || boxes[j][0] >= boxes[i][2] || boxes[i][1] >= boxes[j][3] || boxes[j][1] >= boxes[i][3], `${boxes[i]} lies on ${boxes[j]}`);
}
for (const l of map.labels) assert(l.x >= map.frame[0] && l.x <= map.frame[2] && l.y >= map.frame[1] && l.y <= map.frame[3], `${l.text} at ${l.x}, ${l.y}`);
const corner = map.projection.project([20, 40]);
assert(corner[0] < map.frame[2] && corner[1] < map.frame[3], `fitted: ${corner}`);

// SVG.
const svg = map.svg();
assert(svg.startsWith('<svg ') && svg.endsWith('</svg>'), svg.slice(0, 80));
assert(!/NaN|undefined|Infinity/.test(svg.replace(/base64,[^"]*/g, '')), 'every number is one');
assert((svg.match(/<g /g) || []).length === (svg.match(/<\/g>/g) || []).length, 'groups are closed');
for (const text of ['Two Lands', 'A test', 'Made up', 'WESTLAND', 'Alpha', '>Land<', ' km<']) assert(svg.includes(text), `the SVG has ${text}`);
assert(svg.includes('data:image/png'), 'the hillshade is in it');
assert(new DOMParser().parseFromString(svg, 'image/svg+xml').documentElement.tagName === 'svg', 'it parses');

// On a canvas.
const canvas = document.createElement('canvas');
document.body.appendChild(canvas);
canvas.getContext('2d', { willReadFrequently: true });
const plain = g.map({ width: 300, height: 300, bounds: [0, 40, 20, 50], projection: 'equirectangular', scaleBar: false, north: false, legend: false, layers: [{ data: countries, as: 'country', label: false, stroke: null, fill: (p) => (p.people > 50 ? '#ff0000' : '#0000ff') }] });
plain.show(canvas);
const k = canvas.width / 300, ctx = canvas.getContext('2d');
const colorAt = (place) => {
    const [x, y] = plain.projection.project(place);
    return Array.from(ctx.getImageData(Math.round(x * k), Math.round(y * k), 1, 1).data).slice(0, 3).join();
};
assert(colorAt([15, 45]) === '255,0,0' && colorAt([5, 45]) === '0,0,255', `${colorAt([15, 45])} and ${colorAt([5, 45])}`);

// A raster lies where the features do: 1 in the east, 0 in the west.
const halves = g.raster({ width: 20, height: 10, bounds: [0, 40, 20, 50], values: Float32Array.from({ length: 200 }, (_, i) => (i % 20 < 10 ? 0 : 1)) });
const draped = g.map({ width: 300, height: 300, bounds: [0, 40, 20, 50], projection: 'mercator', scaleBar: false, north: false, legend: false, layers: [{ raster: halves, ramp: ['#0000ff', '#ff0000'] }] });
draped.show(canvas);
const drapedAt = (place) => {
    const [x, y] = draped.projection.project(place);
    return Array.from(ctx.getImageData(Math.round(x * k), Math.round(y * k), 1, 1).data).slice(0, 3).join();
};
assert(drapedAt([12, 47]) === '255,0,0' && drapedAt([8, 43]) === '0,0,255', `draped: ${drapedAt([12, 47])} and ${drapedAt([8, 43])}`);
map.show(canvas);

// To a scale: an inch, 96 pixels, is 5,000,000 inches on the ground.
const scaled = g.map({ width: 400, height: 400, scale: 5e6, bounds: [0, 40, 20, 50], layers: [countries] });
assert(Math.abs(scaled.metresPerPixel / (5e6 * 0.0254 / 96) - 1) < 0.01, `1:5,000,000 is ${scaled.metresPerPixel} m to the pixel`);
const middle = scaled.projection.project([10, 45]);
assert(Math.abs(middle[0] - 200) < 0.01 && Math.abs(middle[1] - 200) < 0.01, `the middle is at ${middle}`);

// Classes, circles and themes.
for (const theme of g.mapThemes()) {
    const m = g.map({ theme, layers: [{ data: countries, as: 'area', value: 'people', classes: [50], title: 'People' }, { data: cities, size: 'people', title: 'City', fill: '#33669988' }] }).svg();
    assert(m.includes('under 50') && m.includes('50 and more') && !/NaN|undefined/.test(m), `${theme}: the legend`);
}

// The whole world, and a town with its roads.
assert(!/NaN/.test(g.map({ bounds: [-180, -90, 180, 90], graticule: 30, layers: [countries] }).svg()), 'the world');
const roads = layer(feature('LineString', [[10, 59.9], [10.01, 59.9]], { highway: 'primary', name: 'High Street' }), feature('LineString', [[10.005, 59.897], [10.005, 59.903]], { highway: 'residential', name: 'Mill Lane' }));
const town = g.map({ layers: [{ data: roads, as: 'road' }] });
assert(town.labels.some((l) => l.text === 'High Street'), 'a street has its name');

// PDF.
const pdf = map.pdf();
assert(String.fromCharCode(...pdf.slice(0, 5)) === '%PDF-', 'a PDF');

console.log('bro.geo map OK');
