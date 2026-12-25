// bro.geo (docs/geo-api.js) over the natives on `__bro_geo` (native_geo*.cpp):
// options read, files and tables in and out, tilesets, labels and scale bars.
// The map view is geo_view.js.

(function () {
    const N = globalThis.__bro_geo;
    const Layer = N.Layer;
    const isLayer = (v) => v instanceof Layer;
    const isBytes = (v) => v instanceof ArrayBuffer || ArrayBuffer.isView(v);
    const num = (v, or) => (typeof v === 'number' && !Number.isNaN(v) ? v : or);
    const extOf = (path) => (/\.([a-z0-9]+)$/i.exec(path.replace(/[?#].*$/, '')) || ['', ''])[1].toLowerCase();
    const LONLAT = new Set([4326, 4269, 4258, 4277]);

    // ---- in and out ------------------------------------------------------------

    function placed(layer, o) {
        if (o.from) layer = N.withCrs(layer, o.from);
        const want = o.crs === undefined ? 4326 : o.crs;
        if (want === 'keep' || !layer.crs || layer.crs === want) return layer;
        return N.transform(layer, want);
    }

    function readAll(src, options) {
        const o = options || {};
        let layers;
        if (typeof src === 'string') layers = /^\s*[{[<]/.test(src) ? N.readBytes(src, o.format) : N.readFile(src);
        else if (isBytes(src)) layers = N.readBytes(src, o.format);
        else return [from(src, o)];
        return layers.map((l) => placed(l, o));
    }

    function read(src, options) {
        const layers = readAll(src, options);
        const want = options && options.layer;
        if (want !== undefined) {
            const l = typeof want === 'number' ? layers[want] : layers.find((x) => x.name === want);
            if (!l) throw new RangeError(`bro.geo.read: there is no layer '${want}'; there are ${layers.map((x) => `'${x.name}'`).join(', ')}`);
            return l;
        }
        if (layers.length !== 1) {
            throw new Error(`bro.geo.read: the file has ${layers.length} layers (${layers.map((x) => `'${x.name}'`).join(', ')}): name one with { layer }, or use bro.geo.readAll`);
        }
        return layers[0];
    }

    // A layer, GeoJSON, WKT, a list of places, or rows with lon and lat.
    function from(v, options) {
        const o = options || {};
        if (isLayer(v)) return v;
        if (typeof v === 'string') return placed(N.readBytes(v, 'wkt')[0], o);
        if (!v || typeof v !== 'object') throw new TypeError('bro.geo.from: GeoJSON, WKT, places or rows are needed');
        if (typeof v.type === 'string') return placed(N.readBytes(JSON.stringify(v), 'geojson')[0], o);
        const rows = Array.isArray(v) || ArrayBuffer.isView(v) ? v : null;
        if (rows && typeof rows[0] === 'number') return N.points(rows, o.crs);
        if (rows) {
            if (rows.length && rows[0] && typeof rows[0].type === 'string' && (rows[0].coordinates || rows[0].geometry)) {
                return placed(N.readBytes(JSON.stringify({ type: 'FeatureCollection', features: rows.map((f) => (f.type === 'Feature' ? f : { type: 'Feature', geometry: f, properties: {} })) }), 'geojson')[0], o);
            }
            if (!rows.length || Array.isArray(rows[0])) return N.points(new Float64Array(rows.flatMap((p) => [p[0], p[1]])), o.crs);
        }
        // Columns, or rows made into them.
        const names = rows ? [...new Set(rows.flatMap((r) => Object.keys(r)))] : Object.keys(v);
        const cols = {};
        for (const n of names) cols[n] = rows ? rows.map((r) => r[n]) : v[n];
        return fromColumns(cols, o);
    }

    const LON = ['lon', 'lng', 'long', 'longitude', 'x'], LAT = ['lat', 'latitude', 'y'];
    function fromColumns(cols, o) {
        const names = Object.keys(cols);
        const named = (given, usual) => given || usual.map((u) => names.find((n) => n.toLowerCase() === u)).find((n) => n);
        const wkt = o.wkt;
        let layer, used;
        if (wkt) {
            const texts = Array.from(cols[wkt]);
            layer = N.readBytes(texts.map((t) => t || 'GEOMETRYCOLLECTION EMPTY').join('\n'), 'wkt')[0];
            if (o.crs) layer = N.withCrs(layer, o.crs);
            used = [wkt];
        } else {
            const x = named(o.lon, LON), y = named(o.lat, LAT);
            if (!cols[x] || !cols[y]) throw new TypeError(`bro.geo.from: no columns of longitude and latitude among ${names.join(', ')}; name them with { lon, lat }, or { wkt }`);
            const xs = cols[x], ys = cols[y], xy = new Float64Array(xs.length * 2);
            for (let i = 0; i < xs.length; i++) {
                xy[i * 2] = xs[i] === null || xs[i] === '' ? NaN : Number(xs[i]);
                xy[i * 2 + 1] = ys[i] === null || ys[i] === '' ? NaN : Number(ys[i]);
            }
            layer = N.points(xy, o.crs);
            used = [x, y];
        }
        for (const n of names) if (!used.includes(n)) layer.setColumn(n, cols[n]);
        return layer;
    }

    function fromTable(table, options) {
        const cols = {};
        for (const c of table.schema) cols[c.name] = table.columnArray(c.name);
        return fromColumns(cols, options || {});
    }

    const FORMATS = { json: 'geojson', geojson: 'geojson', geojsonl: 'geojson', topojson: 'topojson', kml: 'kml', kmz: 'kmz', gpx: 'gpx', fgb: 'fgb', shp: 'shp', wkt: 'wkt', wkb: 'wkb' };
    const needsLonLat = new Set(['geojson', 'topojson', 'kml', 'kmz', 'gpx']);

    function write(layers, format, options) {
        const o = options || {};
        let list = (Array.isArray(layers) ? layers : [layers]).map((l) => from(l));
        if (needsLonLat.has(format)) list = list.map((l) => (l.crs && l.crs !== 4326 ? N.transform(l, 4326) : l));
        if (format === 'kmz') return globalThis.bro.zip.pack({ 'doc.kml': N.encode(list, 'kml', -1, 0) });
        return N.encode(list, format, num(o.digits, format === 'geojson' ? 7 : -1), num(o.grid, 1e5));
    }

    function save(layers, path, options) {
        const o = options || {};
        const format = o.format || FORMATS[extOf(path)];
        if (!format) throw new TypeError(`bro.geo.save: '${path}' has no ending that names a format (${Object.keys(FORMATS).join(', ')})`);
        const data = write(layers, format, o);
        if (format !== 'shp') return N.writeFile(path, data);
        const base = path.replace(/\.shp$/i, '');
        for (const e of ['shp', 'shx', 'dbf', 'prj', 'cpg']) if (data[e].length) N.writeFile(`${base}.${e}`, data[e]);
        return undefined;
    }

    // ---- a layer's own ------------------------------------------------------------

    // The numbers of the features that match { column: value or values } or a
    // function of the properties.
    function match(layer, where) {
        const out = [];
        if (!where) {
            for (let i = 0; i < layer.length; i++) out.push(i);
            return out;
        }
        if (typeof where === 'function') {
            for (let i = 0; i < layer.length; i++) if (where(layer.properties(i), i)) out.push(i);
            return out;
        }
        const tests = Object.keys(where).map((k) => {
            const col = layer.column(k), v = where[k];
            const set = Array.isArray(v) ? new Set(v) : null;
            return (i) => {
                let got = col ? col[i] : undefined;
                if (got === undefined || got !== got) got = null;
                return typeof v === 'function' ? v(got) : set ? set.has(got) : got === (v === undefined ? null : v);
            };
        });
        for (let i = 0; i < layer.length; i++) if (tests.every((t) => t(i))) out.push(i);
        return out;
    }

    // Asked for one feature after the other, the layer is measured once.
    const measured = { area: new WeakMap(), length: new WeakMap() };
    const each = (layer, what, i) => {
        if (i === undefined) return N.measure(layer, what);
        let v = measured[what].get(layer);
        if (!v) measured[what].set(layer, v = N.measure(layer, what));
        return v[i];
    };
    const pairOf = (layer, what, i) => {
        const v = N.measure(i === undefined ? layer : layer.take([i]), what);
        if (i === undefined) return v;
        return Number.isNaN(v[0]) ? null : Array.from(v);
    };
    const add = (name, value) => Object.defineProperty(Layer.prototype, name, { value, writable: true, configurable: true });
    add('feature', function (i) { return { type: 'Feature', properties: this.properties(i), geometry: this.geometry(i) }; });
    add('filter', function (where) { return this.take(match(this, where)); });
    add('indices', function (where) { return match(this, where); });
    add('area', function (i) { return each(this, 'area', i); });
    add('lineLength', function (i) { return each(this, 'length', i); });
    add('centroid', function (i) { return pairOf(this, 'centroid', i); });
    add('labelPoint', function (i) { return pairOf(this, 'label', i); });
    add('featureBounds', function (i) { return pairOf(this, 'bounds', i); });
    add('toGeoJSON', function (options) { return JSON.parse(write(this, 'geojson', options)); });
    add('toTable', function (options) {
        const o = options || {}, schema = {}, data = {};
        const TYPES = { number: 'f64', boolean: 'bool', string: 'dict', json: 'string', null: 'string' };
        for (const c of this.columns) {
            schema[c.name] = TYPES[c.type];
            const v = this.column(c.name);
            data[c.name] = c.type === 'json' ? v.map((x) => (x === null ? null : JSON.stringify(x))) : c.type === 'number' ? Array.from(v, (x) => (x !== x ? null : x)) : v;
        }
        const where = o.geometry === undefined ? 'point' : o.geometry;
        if (where === 'wkt') {
            schema.wkt = 'string';
            data.wkt = Array.from({ length: this.length }, (_, i) => this.wkt(i, o.digits));
        } else if (where) {
            const at = N.measure(this, 'label');
            schema.lon = 'f64';
            schema.lat = 'f64';
            data.lon = Array.from({ length: this.length }, (_, i) => (at[i * 2] !== at[i * 2] ? null : at[i * 2]));
            data.lat = Array.from({ length: this.length }, (_, i) => (at[i * 2 + 1] !== at[i * 2 + 1] ? null : at[i * 2 + 1]));
        }
        const table = globalThis.bro.table.create(schema);
        if (this.length) table.insertMany(data);
        return table;
    });
    if (typeof Symbol === 'function' && Symbol.iterator) {
        add(Symbol.iterator, function* () { for (let i = 0; i < this.length; i++) yield this.feature(i); });
    }

    // ---- projections ----------------------------------------------------------------

    const CENTRED = new Set(['orthographic', 'azimuthalEqualArea', 'azimuthalEquidistant', 'stereographic', 'gnomonic', 'transverseMercator']);
    function projection(name, options) {
        const o = options || {};
        const c = o.center || [0, 0];
        let rotate = o.rotate, parallels = o.parallels;
        if (name === 'utm') {
            const zone = o.zone || Math.floor((((c[0] + 180) % 360) + 360) % 360 / 6) + 1;
            rotate = [183 - 6 * zone, 0, 0];
        } else if (!rotate && o.center) {
            // The globe turned so that the centre is in the middle, and the map
            // cut on its far side.
            rotate = CENTRED.has(name) ? [-c[0], -c[1], o.roll || 0] : name === 'plane' ? [0, 0, 0] : [-c[0], 0, 0];
        }
        if (!parallels) {
            const b = o.fit && o.fit.bounds ? o.fit.bounds : o.center ? [0, c[1] - 12, 0, c[1] + 12] : [0, 20, 0, 60];
            parallels = [b[1] + (b[3] - b[1]) / 6, b[3] - (b[3] - b[1]) / 6];
        }
        if (o.fit && !o.center && !rotate && name !== 'plane') {
            const layers = Array.isArray(o.fit) ? o.fit : [o.fit];
            const b = layers.map((l) => l.bounds).filter(Boolean);
            if (b.length) {
                const x = (Math.min(...b.map((v) => v[0])) + Math.max(...b.map((v) => v[2]))) / 2, y = (Math.min(...b.map((v) => v[1])) + Math.max(...b.map((v) => v[3]))) / 2;
                rotate = CENTRED.has(name) ? [-x, -y, 0] : [-x, 0, 0];
            }
        }
        const t = o.translate || [0, 0];
        const p = N.projection(name, rotate || [0, 0, 0], parallels, [0, 0], num(o.scale, 0), t, num(o.horizon, 0));
        // However the globe is turned, the centre goes to `translate`.
        const q = o.center && p.project(c);
        if (q) p.translate = [2 * t[0] - q[0], 2 * t[1] - q[1]];
        if (o.box) p.fit(o.box, o.fit || undefined);
        if (o.view) p.view = o.view;
        return p;
    }

    // ---- tables of numbers --------------------------------------------------------------

    // Round levels that split a range into about `count` parts.
    function niceLevels(low, high, count) {
        const raw = (high - low) / Math.max(1, count);
        if (!(raw > 0) || !Number.isFinite(raw)) return [low];
        const power = 10 ** Math.floor(Math.log10(raw)), r = raw / power;
        const step = (r >= 7.07 ? 10 : r >= 3.16 ? 5 : r >= 1.41 ? 2 : 1) * power;
        const out = [];
        for (let k = Math.ceil(low / step); k * step <= high; k++) out.push(Number((k * step).toPrecision(12)));
        return out;
    }

    function contours(grid, options) {
        const o = options || {};
        const { values, width, height } = grid;
        if (!values || !(width * height <= values.length)) throw new TypeError('bro.geo.contours: { values, width, height } are needed, with width * height values');
        let levels = o.levels;
        if (!Array.isArray(levels) && !ArrayBuffer.isView(levels)) {
            let low = Infinity, high = -Infinity;
            for (let i = 0; i < width * height; i++) {
                if (values[i] < low) low = values[i];
                if (values[i] > high) high = values[i];
            }
            levels = niceLevels(low, high, num(levels, 10));
        }
        const crs = o.crs === undefined ? (grid.bounds ? 4326 : 0) : o.crs;
        return N.contours(values, width, height, grid.bounds, levels, o.bands === true, crs);
    }

    // ---- labels and scales -----------------------------------------------------------------

    // Where a label's box may be about its place, in the order they are tried.
    const SPOTS = { center: [0, 0], right: [1, 0], left: [-1, 0], top: [0, -1], bottom: [0, 1], topRight: [1, -1], topLeft: [-1, -1], bottomRight: [1, 1], bottomLeft: [-1, 1] };

    function placeLabels(labels, options) {
        const o = options || {};
        const pad = num(o.padding, 2), cell = 64, taken = new Map(), out = [];
        const over = (b, f) => {
            for (let y = Math.floor(b[1] / cell); y <= Math.floor(b[3] / cell); y++) {
                for (let x = Math.floor(b[0] / cell); x <= Math.floor(b[2] / cell); x++) if (f(`${x},${y}`)) return true;
            }
            return false;
        };
        const meets = (a, b) => a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3];
        const free = (b) => !over(b, (k) => (taken.get(k) || []).some((c) => meets(b, c)));
        const take = (b) => over(b, (k) => {
            if (!taken.has(k)) taken.set(k, []);
            taken.get(k).push(b);
            return false;
        });
        for (const b of o.avoid || []) take(b);
        const order = labels.map((_, i) => i).sort((a, b) => num(labels[b].priority, 0) - num(labels[a].priority, 0) || a - b);
        for (const i of order) {
            const l = labels[i];
            let w = l.width, h = l.height;
            if (w === undefined) {
                if (!o.context) throw new TypeError('bro.geo.placeLabels: labels need a width and height, or a canvas context to measure them with');
                if (l.font) o.context.font = l.font;
                const m = o.context.measureText(l.text);
                w = m.width;
                h = num(h, (m.fontBoundingBoxAscent || 9) + (m.fontBoundingBoxDescent || 3));
            }
            const gap = num(l.radius, 0) + (l.radius ? 3 : 0);
            let cut = null;
            const put = (p) => {
                take(p.box);
                out.push({ index: i, label: l, x: p.x, y: p.y, width: w, height: h, spot: p.spot });
            };
            for (const spot of l.spots || o.spots || (l.radius ? ['right', 'left', 'top', 'bottom', 'topRight', 'bottomRight', 'topLeft', 'bottomLeft'] : ['center'])) {
                const [sx, sy] = SPOTS[spot];
                const x = l.x + sx * (w / 2 + gap), y = l.y + sy * (h / 2 + gap);
                const box = [x - w / 2 - pad, y - h / 2 - pad, x + w / 2 + pad, y + h / 2 + pad];
                const outside = o.bounds && (box[0] < o.bounds[0] || box[1] < o.bounds[1] || box[2] > o.bounds[2] || box[3] > o.bounds[3]);
                if (outside && (!o.cut || cut)) continue;
                if (!free(box)) continue;
                cut = { box, x, y, spot };
                if (outside) continue;
                put(cut);
                cut = null;
                break;
            }
            // Nowhere all of it is seen: over the edge, if that may be.
            if (cut) put(cut);
        }
        return out;
    }

    const UNITS = {
        metric: [[1000, 'km'], [1, 'm']],
        imperial: [[1609.344, 'mi'], [0.3048, 'ft']],
        nautical: [[1852, 'nmi'], [1, 'm']],
    };
    function scaleBar(proj, options) {
        const o = options || {};
        const max = num(o.maxWidth, 120), at = o.at || (proj.view ? [(proj.view[0] + proj.view[2]) / 2, (proj.view[1] + proj.view[3]) / 2] : proj.translate);
        const a = proj.invert([at[0] - 10, at[1]]), b = proj.invert([at[0] + 10, at[1]]);
        if (!a || !b) return null;
        const perPixel = N.distance(a, b) / 20;
        const units = UNITS[o.units || 'metric'];
        if (!units) throw new TypeError(`bro.geo.scaleBar: units are ${Object.keys(UNITS).join(', ')}`);
        const [size, unit] = perPixel * max >= units[0][0] ? units[0] : units[1];
        const most = perPixel * max / size, power = 10 ** Math.floor(Math.log10(most)), r = most / power;
        const value = Number(((r >= 5 ? 5 : r >= 2 ? 2 : 1) * power).toPrecision(6));
        return { width: value * size / perPixel, value, unit, label: `${value} ${unit}`, metresPerPixel: perPixel };
    }

    // ---- tilesets ------------------------------------------------------------------------------

    const TILE_TYPES = ['', 'vector', 'png', 'jpeg', 'webp', 'avif'];
    class Tileset {
        constructor(about, get, close) {
            this.name = about.name || '';
            this.type = about.type;  // 'vector' or 'raster'
            this.minZoom = num(about.minZoom, 0);
            this.maxZoom = num(about.maxZoom, 22);
            this.bounds = about.bounds || [-180, -85.0511, 180, 85.0511];
            this.center = about.center || null;
            this.metadata = about.metadata || {};
            this._get = get;
            this._close = close;
        }
        /** The tile's bytes, unpacked, or null. */
        async tile(z, x, y) {
            const n = 2 ** z;
            if (z < this.minZoom || z > this.maxZoom || y < 0 || y >= n || x < 0 || x >= n) return null;
            const b = await this._get(z, x, y);
            return b && b.length ? N.unzip(b) : null;
        }
        /** A vector tile's layers, in longitude and latitude. */
        async layers(z, x, y) {
            const b = await this.tile(z, x, y);
            return b ? N.tile(b, z, x, y) : [];
        }
        close() {
            if (this._close) this._close();
            this._close = null;
        }
    }

    const isUrl = (s) => /^https?:\/\//i.test(s);
    function rangesOf(src) {
        if (isBytes(src)) {
            const b = src instanceof ArrayBuffer ? new Uint8Array(src) : new Uint8Array(src.buffer, src.byteOffset, src.byteLength);
            return async (at, n) => b.slice(at, at + n);
        }
        if (!isUrl(src)) {
            return async (at, n) => {
                const b = N.readRange(src, at, n);
                if (!b) throw new Error(`bro.geo.openTiles: there is no file '${src}'`);
                return b;
            };
        }
        return async (at, n) => {
            const r = await globalThis.fetch(src, { headers: { Range: `bytes=${at}-${at + n - 1}` } });
            if (r.status !== 206) throw new Error(`bro.geo.openTiles: ${src} answered ${r.status} to a request for a part of it`);
            return new Uint8Array(await r.arrayBuffer());
        };
    }

    async function openPmTiles(src) {
        const range = rangesOf(src);
        const first = await range(0, 16384);
        const h = N.pmHeader(first);
        const packed = (b, how, what) => {
            if (how > 2) throw new Error(`bro.geo.openTiles: the ${what} are compressed with ${how === 3 ? 'brotli' : 'zstd'}, which is not read`);
            return b;
        };
        const part = async (at, n) => (at + n <= first.length ? first.slice(at, at + n) : range(at, n));
        const directory = async (at, n) => N.pmDirectory(packed(await part(at, n), h.compression, 'directories'));
        const root = await directory(h.rootAt, h.rootBytes);
        let metadata = {};
        if (h.metaBytes) {
            const text = new globalThis.TextDecoder().decode(N.unzip(packed(await part(h.metaAt, h.metaBytes), h.compression, 'metadata')));
            metadata = JSON.parse(text);
        }
        const leaves = new Map();
        const leaf = (at, n) => {
            if (!leaves.has(at)) {
                if (leaves.size >= 64) leaves.delete(leaves.keys().next().value);
                const d = directory(h.leafAt + at, n);
                leaves.set(at, d);
                d.catch(() => leaves.delete(at));
            }
            return leaves.get(at);
        };
        return new Tileset({
            name: metadata.name, metadata, type: h.type === 1 ? 'vector' : 'raster', minZoom: h.minZoom, maxZoom: h.maxZoom, bounds: h.bounds,
            center: [h.center[0], h.center[1], h.centerZoom], format: TILE_TYPES[h.type],
        }, async (z, x, y) => {
            const id = N.pmTileId(z, x, y);
            let e = root.find(id);
            for (let depth = 0; e && e.leaf && depth < 4; depth++) e = (await leaf(e.offset, e.length)).find(id);
            return e && !e.leaf ? packed(await range(h.dataAt + e.offset, e.length), h.tileCompression, 'tiles') : null;
        });
    }

    function openMbTiles(path) {
        if (!N.readRange(path, 0, 16)) throw new Error(`bro.geo.openTiles: there is no file '${path}'`);
        const { DatabaseSync } = globalThis.require('sqlite');
        const db = new DatabaseSync(path);
        const metadata = {};
        for (const r of db.prepare('SELECT name, value FROM metadata').all()) metadata[r.name] = r.value;
        if (metadata.json) {
            try { Object.assign(metadata, JSON.parse(metadata.json)); } catch { /* the rest stands without it */ }
        }
        const zooms = db.prepare('SELECT min(zoom_level) AS low, max(zoom_level) AS high FROM tiles').get();
        const numbers = (s) => (s ? String(s).split(',').map(Number) : undefined);
        const get = db.prepare('SELECT tile_data AS data FROM tiles WHERE zoom_level = ? AND tile_column = ? AND tile_row = ?');
        return new Tileset({
            name: metadata.name, metadata, type: metadata.format === 'pbf' || metadata.format === 'mvt' ? 'vector' : 'raster',
            minZoom: zooms.low === null ? 0 : zooms.low, maxZoom: zooms.high === null ? 0 : zooms.high, bounds: numbers(metadata.bounds), center: numbers(metadata.center),
        }, async (z, x, y) => {
            const row = get.get(z, x, 2 ** z - 1 - y);  // its rows count from the south
            return row ? row.data : null;
        }, () => db.close());
    }

    async function openTiles(src, options) {
        const o = options || {};
        if (isBytes(src)) return openPmTiles(src);
        if (typeof src !== 'string') throw new TypeError('bro.geo.openTiles: a path, a URL or the bytes of a PMTiles archive are needed');
        const ext = extOf(src);
        if (src.includes('{z}')) {
            const type = o.type || (ext === 'pbf' || ext === 'mvt' ? 'vector' : 'raster');
            return new Tileset({ ...o, type }, async (z, x, y) => {
                const at = src.replace('{z}', z).replace('{x}', x).replace('{-y}', 2 ** z - 1 - y).replace('{y}', y);
                if (!isUrl(at)) return N.readRange(at, 0, 1e9);
                const r = await globalThis.fetch(at);
                if (r.status === 404 || r.status === 204) return null;
                if (!r.ok) throw new Error(`bro.geo: ${at} answered ${r.status}`);
                return new Uint8Array(await r.arrayBuffer());
            });
        }
        if (ext === 'mbtiles') return openMbTiles(src);
        return openPmTiles(src);
    }

    // ------------------------------------------------------------------------------------------

    const nearestArgs = (o) => [num(o && o.count, 1), num(o && o.within, Infinity)];
    N.kit = { match, placeLabels, num, LONLAT };
    globalThis.bro.geo = {
        read, readAll, from, fromTable, write, save, openTiles,
        fromArrays: (a) => N.build(a.xy, a.z, a.parts, a.kinds, a.features, a.crs),
        merge: (layers) => N.merge(layers),
        distance: (a, b, o) => N.distance(a, b, !!(o && o.ellipsoid)),
        bearing: (a, b) => N.bearing(a, b),
        destination: (p, bearing, metres) => N.destination(p, bearing, metres),
        between: (a, b, t) => N.between(a, b, t),
        transform: (v, to, source) => (isLayer(v) ? N.transform(v, to) : N.transformPoint(v, source === undefined ? 4326 : source, to)),
        withCrs: (layer, code) => N.withCrs(layer, code),
        crsList: () => N.crsList(),
        simplify: (layer, o) => {
            if (!o || (o.tolerance === undefined && o.keep === undefined)) throw new TypeError('bro.geo.simplify: { tolerance } or { keep } is needed');
            return N.simplify(layer, num(o.tolerance, 0), o.keep);
        },
        borders: (layer, which) => N.borders(layer, which || 'all'),
        clip: (layer, mask) => N.clip(layer, Array.isArray(mask) && mask.length === 4 ? boxLayer(mask, layer.crs) : mask, false),
        subtract: (layer, mask) => N.clip(layer, mask, true),
        intersect: (a, b, o) => N.intersect(a, b, (o && o.prefix) || ''),
        union: (layers, by) => N.dissolve(Array.isArray(layers) ? N.merge(layers) : layers, by || ''),
        repair: (layer) => N.repair(layer),
        buffer: (layer, distance, o) => N.buffer(from(layer), distance, num(o && o.steps, 16)),
        at: (layer, point) => N.at(layer, point),
        search: (layer, box) => N.search(layer, box),
        nearest: (layer, point, o) => N.nearest(layer, point, ...nearestArgs(o)),
        join: (layer, places, o) => N.join(layer, places, (o && o.prefix) || '', num(o && o.within, -1)),
        tally: (areas, things, o) => N.tally(areas, things, o && o.value),
        delaunay: (points) => N.delaunay(isLayer(points) ? points.arrays().xy : Array.isArray(points[0]) ? new Float64Array(points.flatMap((p) => [p[0], p[1]])) : points),
        voronoi: (points, box) => N.voronoi(from(points), box),
        bins: (points, o) => {
            if (!o || !(o.size > 0)) throw new TypeError('bro.geo.bins: { size } is needed');
            return N.bins(from(points), o.size, o.shape !== 'square', o.value);
        },
        contours, projection, placeLabels, scaleBar,
        graticule: (o) => {
            const step = num(o && o.step, 10);
            return N.graticule(num(o && o.lon, step), num(o && o.lat, step), o && o.bounds);
        },
        writeTile: (layers, z, x, y, o) => N.writeTile(layers, z, x, y, num(o && o.extent, 4096), num(o && o.margin, 1 / 64)),
        readTile: (bytes, z, x, y) => N.tile(bytes, z, x, y),
        GeoLayer: Layer, Tileset,
    };

    function boxLayer(b, crs) {
        const xy = new Float64Array([b[0], b[1], b[2], b[1], b[2], b[3], b[0], b[3]]);
        return N.build(xy, null, new Uint32Array([0, 4]), new Uint8Array([2]), new Uint32Array([0, 1]), crs);
    }
})();
