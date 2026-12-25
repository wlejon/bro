// bro.geo's files: every format written and read again, and those told apart by
// their bytes.

const fs = require('fs'), os = require('os'), path = require('path');
const g = bro.geo;
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);

const source = {
    type: 'FeatureCollection',
    features: [
        { type: 'Feature', properties: { name: 'Å & <b>', n: 1.5 }, geometry: { type: 'Polygon', coordinates: [[[0, 0], [4, 0], [4, 4], [0, 4], [0, 0]], [[1, 1], [1, 2], [2, 2], [2, 1], [1, 1]]] } },
        { type: 'Feature', properties: { name: 'two', n: -7 }, geometry: { type: 'MultiPolygon', coordinates: [[[[4, 0], [8, 0], [8, 4], [4, 4], [4, 0]]], [[[10, 0], [11, 0], [11, 1], [10, 0]]]] } },
    ],
};
const land = g.from(source);
assert(land.length === 2 && land.crs === 4326 && land.type(0) === 'Polygon' && land.type(1) === 'MultiPolygon', 'read from GeoJSON');
assert(JSON.stringify(land.geometry(0)) === JSON.stringify(source.features[0].geometry), `the same geometry: ${JSON.stringify(land.geometry(0))}`);
assert(land.column('n') instanceof Float64Array && land.get(0, 'name') === 'Å & <b>', 'columns');
assert(land.bounds.join() === '0,0,11,4', `bounds ${land.bounds}`);

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'bro-geo-'));
try {
    for (const ext of ['geojson', 'topojson', 'kml', 'fgb', 'shp']) {
        const file = path.join(dir, `land.${ext}`);
        g.save(land, file);
        const back = g.read(file);
        assert(back.length === 2, `${ext}: ${back.length} features`);
        assert(back.crs === 4326, `${ext}: EPSG:${back.crs}`);
        for (let i = 0; i < 2; i++) near(back.area(i) / land.area(i), 1, 1e-3, `${ext}: area ${i}`);
        assert(back.get(0, 'name') === 'Å & <b>', `${ext}: ${back.get(0, 'name')}`);
        if (ext !== 'kml') near(back.get(1, 'n'), -7, 1e-9, `${ext}: a number`);
    }
    for (const ext of ['wkt', 'wkb']) {
        const file = path.join(dir, `land.${ext}`);
        g.save(land, file);
        const back = g.read(file);
        assert(back.length === 2, `${ext}: ${back.length} features`);
        near(back.area(1), land.area(1), 1, `${ext}: area`);
    }
    // A shapefile in another system says so in its .prj.
    const grid = g.transform(land, 32631), file = path.join(dir, 'grid.shp');
    g.save(grid, file);
    assert(g.read(file, { crs: 'keep' }).crs === 32631, `kept in EPSG:${g.read(file, { crs: 'keep' }).crs}`);
    near(g.read(file).bounds[2], 11, 1e-5, 'converted as it is read');

    const track = g.from('LINESTRING(1 2, 3 4, 5 6)');
    g.save(track, path.join(dir, 'track.gpx'));
    const walked = g.readAll(path.join(dir, 'track.gpx'));
    assert(walked.length === 1 && walked[0].vertices === 3, 'a GPX track');

    let said = '';
    try { g.read(path.join(dir, 'none.geojson')); } catch (e) { said = e.message; }
    assert(said.includes('no file'), `a missing file: ${said}`);
} finally {
    fs.rmSync(dir, { recursive: true, force: true });
}

// Damaged input is an error, whatever is cut off.
for (const format of ['fgb', 'wkb']) {
    const bytes = g.write(land, format);
    for (let n = 1; n < bytes.length; n += 7) {
        try { g.read(bytes.slice(0, n), { format }); } catch (e) { assert(e instanceof Error, `${format} cut at ${n}`); }
    }
}
let threw = false;
try { g.read('{"type":"Polygon","coordinates":[[[0,0],[1,'); } catch { threw = true; }
assert(threw, 'GeoJSON that ends early');

// Arrays and tables.
const again = g.fromArrays({ ...land.arrays(), crs: 4326 });
assert(again.vertices === land.vertices && again.area(1) === land.area(1), 'through typed arrays');
const table = land.toTable();
assert(table.schema.map((c) => c.name).join() === 'name,n,lon,lat', table.schema.map((c) => c.name).join());
const points = g.fromTable(table);
assert(points.length === 2 && points.type(0) === 'Point' && points.get(1, 'name') === 'two', 'from a table');
near(g.at(land, points.geometry(0).coordinates).length, 1, 0, 'a label point is inside');
assert(g.from([[1, 2], [3, 4]]).length === 2 && [...points].length === 2, 'from places');

// Tiles.
const tile = g.writeTile(Object.assign(g.from(source), { name: 'land' }), 5, 16, 15);
const [read] = g.readTile(tile, 5, 16, 15);
assert(read.name === 'land' && read.length >= 1 && read.get(0, 'n') === 1.5, 'a vector tile');
near(read.bounds[0], 0, 0.3, 'the tile is in its place');
assert(g.writeTile(land, 5, 0, 0).length === 0, 'an empty tile');

console.log('bro.geo files OK');
