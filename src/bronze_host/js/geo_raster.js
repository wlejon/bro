// bro.geo's rasters (docs/geo-raster-api.js) over src/geo/bind/native_geo_raster.cpp:
// options read, colours, and GeoTIFFs read a part at a time.

(function () {
    const N = globalThis.__bro_geo, geo = globalThis.bro.geo;
    const { num } = N.kit;
    const isRaster = (v) => v instanceof N.Raster;
    const isBytes = (v) => v instanceof ArrayBuffer || ArrayBuffer.isView(v);
    const need = (v, what) => {
        if (!isRaster(v)) throw new TypeError(`bro.geo.${what}: a GeoRaster is needed (bro.geo.readRaster, bro.geo.raster)`);
        return v;
    };

    // ---- made, read and written ------------------------------------------------------

    function raster(options) {
        const o = options || {};
        if (o.like) {
            const l = need(o.like, 'raster');
            return raster({ width: l.width, height: l.height, transform: l.transform, crs: l.crs, bands: o.bands, values: o.values, fill: o.fill });
        }
        const at = o.transform || o.bounds;
        if (!(o.width > 0 && o.height > 0) || !at) throw new TypeError('bro.geo.raster: { width, height } and { bounds } or { transform } are needed, or { like }');
        const lists = !o.values ? [] : typeof o.values[0] === 'number' || ArrayBuffer.isView(o.values) ? [o.values] : o.values;
        const r = N.rasterMake(o.width, o.height, num(o.bands, Math.max(1, lists.length)), num(o.crs, 4326), at, o.fill);
        lists.forEach((v, i) => r.setBand(i, v));
        return r;
    }

    // The pixels a box covers.
    function windowOf(info, bounds) {
        const m = info.transform;
        if (!m) throw new Error('bro.geo: the raster does not say where it is, so it has no bounds to read');
        const det = m[1] * m[5] - m[2] * m[4];
        const px = [], py = [];
        for (const x of [bounds[0], bounds[2]]) {
            for (const y of [bounds[1], bounds[3]]) {
                px.push(((x - m[0]) * m[5] - (y - m[3]) * m[2]) / det);
                py.push(((y - m[3]) * m[1] - (x - m[0]) * m[4]) / det);
            }
        }
        const x0 = Math.max(0, Math.floor(Math.min(...px) + 1e-9)), y0 = Math.max(0, Math.floor(Math.min(...py) + 1e-9));
        const x1 = Math.min(info.width, Math.ceil(Math.max(...px) - 1e-9)), y1 = Math.min(info.height, Math.ceil(Math.max(...py) - 1e-9));
        return x1 > x0 && y1 > y0 ? [x0, y0, x1 - x0, y1 - y0] : null;
    }

    function readRaster(source, options) {
        const o = options || {};
        let w = o.window;
        if (!w && o.bounds) {
            w = windowOf(N.rasterInfo(source), o.bounds);
            if (!w) throw new RangeError('bro.geo.readRaster: the bounds do not meet the raster');
        }
        const r = w ? N.rasterRead(source, w[0], w[1], w[2], w[3]) : N.rasterRead(source, 0, 0, 0, 0);
        if (o.crs) r.crs = o.crs;
        if (typeof source === 'string') r.name = source.replace(/^.*[\\/]/, '').replace(/\.[^.]*$/, '');
        return r;
    }

    const encodeRaster = (r, o) => N.rasterWrite(need(r, 'encodeRaster'), (o && o.type) || 'float32', !(o && o.overviews === false));
    const saveRaster = (r, path, o) => N.writeFile(path, encodeRaster(r, o));

    // ---- a GeoTIFF by its parts ----------------------------------------------------------

    const TYPE_BYTES = [0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4, 0, 0, 8, 8, 8];

    function rangesOf(src) {
        if (isBytes(src)) {
            const b = src instanceof ArrayBuffer ? new Uint8Array(src) : new Uint8Array(src.buffer, src.byteOffset, src.byteLength);
            return async (at, n) => b.slice(at, at + n);
        }
        if (/^https?:\/\//i.test(src)) {
            return async (at, n) => {
                const r = await globalThis.fetch(src, { headers: { Range: `bytes=${at}-${at + n - 1}` } });
                if (r.status !== 206) throw new Error(`bro.geo.openRaster: ${src} answered ${r.status} to a request for a part of it`);
                return new Uint8Array(await r.arrayBuffer());
            };
        }
        return async (at, n) => {
            const b = N.readRange(src, at, n);
            if (!b) throw new Error(`bro.geo.openRaster: there is no file '${src}'`);
            return b;
        };
    }

    class Reader {
        constructor(range) {
            this.range = range;
            this.at = 0;
            this.head = null;
        }
        // From the start of the file, which holds the directories of a cloud-optimized one.
        async bytes(at, n) {
            if (!this.head) this.head = await this.range(0, 65536);
            return at + n <= this.head.length ? this.head.subarray(at, at + n) : this.range(at, n);
        }
        async view(at, n) {
            const b = await this.bytes(at, n);
            if (b.length < n) throw new Error('bro.geo.openRaster: the file ends too soon');
            return new DataView(b.buffer, b.byteOffset, b.byteLength);
        }
    }

    async function readDirectories(file) {
        const head = await file.view(0, 16);
        const mark = head.getUint16(0), little = mark === 0x4949;
        const version = head.getUint16(2, little), big = version === 43;
        if ((mark !== 0x4949 && mark !== 0x4d4d) || (version !== 42 && !big)) throw new Error('bro.geo.openRaster: it is not a TIFF');
        const long = (v, at) => Number(v.getBigUint64(at, little));
        const number = (v, type, at) => {
            switch (type) {
                case 1: case 2: case 7: return v.getUint8(at);
                case 6: return v.getInt8(at);
                case 3: return v.getUint16(at, little);
                case 8: return v.getInt16(at, little);
                case 4: case 13: return v.getUint32(at, little);
                case 9: return v.getInt32(at, little);
                case 5: return v.getUint32(at, little) / v.getUint32(at + 4, little);
                case 11: return v.getFloat32(at, little);
                case 12: return v.getFloat64(at, little);
                default: return long(v, at);
            }
        };
        const out = [];
        const size = big ? 20 : 12;
        for (let at = big ? long(head, 8) : head.getUint32(4, little); at && out.length < 64;) {
            const count = big ? long(await file.view(at, 8), 0) : (await file.view(at, 2)).getUint16(0, little);
            if (count > 4096) throw new Error('bro.geo.openRaster: the TIFF is damaged');
            const from = at + (big ? 8 : 2), v = await file.view(from, count * size + (big ? 8 : 4));
            const tags = new Map();
            for (let i = 0; i < count; i++) {
                const e = i * size, type = v.getUint16(e + 2, little), n = big ? long(v, e + 4) : v.getUint32(e + 4, little);
                const each = TYPE_BYTES[type] || 0, bytes = each * n, inline = big ? 8 : 4, place = e + (big ? 12 : 8);
                if (!each) continue;
                tags.set(v.getUint16(e, little), async () => {
                    let w = v, p = place;
                    if (bytes > inline) {
                        w = await file.view(big ? long(v, place) : v.getUint32(place, little), bytes);
                        p = 0;
                    }
                    return Array.from({ length: n }, (_, k) => number(w, type, p + k * each));
                });
            }
            const read = async (tag, or) => (tags.has(tag) ? tags.get(tag)() : or);
            out.push({ read, has: (tag) => tags.has(tag) });
            at = big ? long(v, count * size) : v.getUint32(count * size, little);
        }
        return { list: out, big: !little };
    }

    async function levelOf(d) {
        const one = async (tag, or) => (await d.read(tag, [or]))[0];
        const width = await one(256, 0), height = await one(257, 0), samples = await one(277, 1);
        const tiled = d.has(322);
        const bits = await d.read(258, [1]);
        return {
            width, height, samples, tiled,
            tileWidth: tiled ? await one(322, 0) : width,
            tileHeight: tiled ? await one(323, 0) : Math.min(height, await one(278, height)),
            offsets: await d.read(tiled ? 324 : 273, []),
            bytes: await d.read(tiled ? 325 : 279, []),
            bits: bits[0], format: await one(339, 1), compression: await one(259, 1), predictor: await one(317, 1),
            fillOrder: await one(266, 1), planes: (await one(284, 1)) === 2 && samples > 1, kind: await one(254, 0),
        };
    }

    class RasterFile {
        constructor(about) { Object.assign(this, about); }

        /** The part within `bounds`, about as fine as `width` by `height` ask for. */
        async read(options) {
            const o = options || {};
            const box = o.bounds || this.bounds;
            const full = windowOf(this, box);
            if (!full) throw new RangeError('GeoRasterFile.read: the bounds do not meet the raster');
            // The coarsest copy that is still as fine as asked.
            const want = Math.max(1, Math.min(o.width ? full[2] / o.width : Infinity, o.height ? full[3] / o.height : Infinity));
            const coarse = Number.isFinite(want) ? want : 1;
            let level = this._levels[0];
            for (const l of this._levels) if (this.width / l.width <= coarse * 1.001 && l.width < level.width) level = l;
            const kx = this.width / level.width, ky = this.height / level.height;
            const x0 = Math.floor(full[0] / kx), y0 = Math.floor(full[1] / ky);
            const x1 = Math.min(level.width, Math.ceil((full[0] + full[2]) / kx)), y1 = Math.min(level.height, Math.ceil((full[1] + full[3]) / ky));
            const m = this.transform;
            const at = [m[0] + x0 * kx * m[1] + y0 * ky * m[2], m[1] * kx, m[2] * ky, m[3] + x0 * kx * m[4] + y0 * ky * m[5], m[4] * kx, m[5] * ky];
            const bands = level.samples;
            const out = N.rasterMake(x1 - x0, y1 - y0, bands, this.crs, at);
            out.name = this.name;
            const across = Math.ceil(level.width / level.tileWidth), down = Math.ceil(level.height / level.tileHeight);
            const wanted = [];
            for (let p = 0; p < (level.planes ? bands : 1); p++) {
                for (let ty = Math.floor(y0 / level.tileHeight); ty * level.tileHeight < y1; ty++) {
                    for (let tx = Math.floor(x0 / level.tileWidth); tx * level.tileWidth < x1; tx++) {
                        const i = p * across * down + ty * across + tx;
                        if (level.bytes[i] > 0) wanted.push({ at: level.offsets[i], n: level.bytes[i], tx, ty, p });
                    }
                }
            }
            // Tiles that lie together in the file are asked for together.
            wanted.sort((a, b) => a.at - b.at);
            const runs = [];
            for (const t of wanted) {
                const last = runs[runs.length - 1];
                if (last && t.at - last.end < 16384 && t.at + t.n - last.at < 4 << 20) {
                    last.tiles.push(t);
                    last.end = Math.max(last.end, t.at + t.n);
                } else runs.push({ at: t.at, end: t.at + t.n, tiles: [t] });
            }
            const next = async () => {
                for (let r = runs.shift(); r; r = runs.shift()) {
                    const b = await this._range(r.at, r.end - r.at);
                    for (const t of r.tiles) {
                        const rows = level.tiled ? level.tileHeight : Math.min(level.tileHeight, level.height - t.ty * level.tileHeight);
                        const about = [level.tileWidth, rows, level.planes ? 1 : level.samples, level.bits, level.format, level.compression, level.predictor, this._big ? 1 : 0, level.fillOrder];
                        N.rasterTile(out, b.subarray(t.at - r.at, t.at - r.at + t.n), about, t.tx * level.tileWidth - x0, t.ty * level.tileHeight - y0, t.p, this.nodata === null ? undefined : this.nodata);
                    }
                }
            };
            await Promise.all(Array.from({ length: Math.min(6, runs.length) }, next));
            return out;
        }
    }

    async function openRaster(source) {
        if (!isBytes(source) && typeof source !== 'string') throw new TypeError('bro.geo.openRaster: a path, a URL or bytes are needed');
        const range = rangesOf(source), file = new Reader(range);
        const { list, big } = await readDirectories(file);
        if (!list.length) throw new Error('bro.geo.openRaster: the TIFF has no picture');
        const first = list[0], levels = [];
        for (const d of list) {
            const l = await levelOf(d);
            if (!l.width || !l.tileWidth || !l.tileHeight) continue;
            // Masks and thumbnails are not copies of it.
            if (levels.length && ((l.kind & 4) || l.samples !== levels[0].samples || Math.abs(l.width / l.height / (levels[0].width / levels[0].height) - 1) > 0.05)) continue;
            levels.push(l);
        }
        const keys = await first.read(34735, []);
        const key = (id) => {
            for (let i = 4; i + 3 < keys.length; i += 4) if (keys[i] === id && keys[i + 1] === 0) return keys[i + 3];
            return 0;
        };
        const code = key(3072) || key(2048);
        const scale = await first.read(33550, null), tie = await first.read(33922, null), matrix = await first.read(34264, null);
        let transform = null;
        if (matrix && matrix.length === 16) transform = [matrix[3], matrix[0], matrix[1], matrix[7], matrix[4], matrix[5]];
        else if (scale && tie) transform = [tie[3] - tie[0] * scale[0], scale[0], 0, tie[4] + tie[1] * scale[1], 0, -scale[1]];
        if (transform && key(1025) === 2) {  // the numbers are of pixels' middles
            transform[0] -= (transform[1] + transform[2]) / 2;
            transform[3] -= (transform[4] + transform[5]) / 2;
        }
        if (!transform) transform = [0, 1, 0, levels[0].height, 0, -1];
        const { width, height } = levels[0];
        const xs = [0, width].flatMap((x) => [0, height].map((y) => transform[0] + x * transform[1] + y * transform[2]));
        const ys = [0, width].flatMap((x) => [0, height].map((y) => transform[3] + x * transform[4] + y * transform[5]));
        const none = await first.read(42113, null);
        const nodata = none ? Number.parseFloat(String.fromCharCode(...none)) : null;
        const f = new RasterFile({
            name: typeof source === 'string' ? source.replace(/[?#].*$/, '').replace(/^.*[\\/]/, '').replace(/\.[^.]*$/, '') : '',
            width, height, bands: levels[0].samples, crs: code === 32767 ? 0 : code, transform, nodata: Number.isNaN(nodata) ? null : nodata,
            bounds: [Math.min(...xs), Math.min(...ys), Math.max(...xs), Math.max(...ys)],
            overviews: levels.slice(1).map((l) => ({ width: l.width, height: l.height })),
        });
        for (const [k, value] of [['_levels', levels], ['_range', range], ['_big', big]]) Object.defineProperty(f, k, { value });
        return f;
    }

    // ---- rasters from rasters ---------------------------------------------------------------

    function warp(r, options) {
        const o = options || {};
        need(r, 'warp');
        if (o.like) {
            const l = need(o.like, 'warp');
            return N.warp(r, l.crs, l.bounds, 0, l.width, l.height, o.resampling || 'bilinear');
        }
        return N.warp(r, num(o.crs, 0), o.bounds, num(o.step, 0), num(o.width, 0), num(o.height, 0), o.resampling || 'bilinear');
    }
    const mosaic = (list, o) => N.mosaic(list.map((r) => need(r, 'mosaic')), (o && o.rule) || 'first', (o && o.resampling) || 'bilinear');

    function calc(expression, rasters) {
        const names = Object.keys(rasters), of = names.map((n) => (Array.isArray(rasters[n]) ? rasters[n] : [rasters[n], 0]));
        return N.calculate(expression, names, of.map((v) => need(v[0], 'calc')), of.map((v) => v[1]));
    }

    const hillshade = (r, o) => N.terrain(need(r, 'hillshade'), 'hillshade', num(o && o.azimuth, 315), num(o && o.altitude, 45), num(o && o.exaggeration, 1), !!(o && o.soft));
    const slope = (r, o) => N.terrain(need(r, 'slope'), 'slope', num(o && o.exaggeration, 1));
    const aspect = (r) => N.terrain(need(r, 'aspect'), 'aspect');
    const viewshed = (r, place, o) => N.terrain(need(r, 'viewshed'), 'viewshed', place, num(o && o.eye, 1.7), num(o && o.target, 0), num(o && o.reach, 0));

    const drainage = (r) => N.drainage(need(r, 'drainage'));
    const watersheds = N.Drainage.prototype.watersheds;
    Object.defineProperty(N.Drainage.prototype, 'watersheds', {
        value(places, o) { return watersheds.call(this, geo.from(places).arrays().xy, num(o && o.snap, 3)); },
        writable: true, configurable: true,
    });

    // ---- rasters and features -------------------------------------------------------------------

    const inSystem = (layer, r) => (layer.crs && r.crs && layer.crs !== r.crs ? geo.transform(layer, r.crs) : layer);

    function zonal(r, layer, o) {
        const out = N.zones(need(r, 'zonal'), inSystem(layer, r), num(o && o.band, 0), (o && o.prefix) || '');
        if (out.crs === layer.crs) return out;
        const same = layer.take(layer.indices());  // where it was, not as the raster has it
        for (const c of ['count', 'sum', 'mean', 'min', 'max', 'std']) {
            const name = ((o && o.prefix) || '') + c;
            same.setColumn(name, out.column(name));
        }
        return same;
    }

    function rasterize(layer, options) {
        const o = options || {};
        const r = raster({ ...o, fill: num(o.background, NaN), values: undefined });
        const l = inSystem(layer, r);
        let v = o.value;
        if (typeof v === 'string') v = l.column(v);
        else if (typeof v === 'function') v = Array.from({ length: l.length }, (_, i) => Number(o.value(l.properties(i), i)));
        else v = new Array(l.length).fill(num(v, 1));
        if (!v) throw new RangeError(`bro.geo.rasterize: the layer has no property '${o.value}'`);
        return N.burn(r, 0, l, v);
    }
    const vectorize = (r, o) => N.patches(need(r, 'vectorize'), num(o && o.band, 0), num(o && o.least, 1));

    // Contours of a raster go through the middles of its outermost pixels.
    const contoursOfGrid = geo.contours;
    geo.contours = (grid, options) => {
        if (!isRaster(grid)) return contoursOfGrid(grid, options);
        const b = grid.bounds, x = (b[2] - b[0]) / grid.width / 2, y = (b[3] - b[1]) / grid.height / 2;
        return contoursOfGrid({ values: grid.band(num(options && options.band, 0)), width: grid.width, height: grid.height, bounds: [b[0] + x, b[1] + y, b[2] - x, b[3] - y] }, { crs: grid.crs, ...options });
    };

    // ---- pictures ---------------------------------------------------------------------------------

    function rgba(c) {
        if (Array.isArray(c)) return [c[0], c[1], c[2], c.length > 3 ? c[3] : 255];
        const h = /^#([0-9a-f]{3,8})$/i.exec(c);
        if (h) {
            const s = h[1].length < 5 ? h[1].replace(/./g, '$&$&') : h[1];
            return [0, 2, 4, 6].map((i) => (i < s.length ? Number.parseInt(s.slice(i, i + 2), 16) : 255));
        }
        const f = /^rgba?\(([^)]+)\)$/i.exec(c);
        if (f) {
            const n = f[1].split(/[\s,/]+/).filter(Boolean).map(Number.parseFloat);
            return [n[0], n[1], n[2], n.length > 3 ? n[3] * 255 : 255];
        }
        if (c === 'transparent') return [0, 0, 0, 0];
        throw new TypeError(`bro.geo: '${c}' is not a colour that is read here: #rrggbb, #rrggbbaa, rgb() or rgba()`);
    }

    const RAMPS = {
        gray: ['#000000', '#ffffff'],
        shade: ['#00000080', '#00000030', '#00000000', '#ffffff40'],
        land: ['#4f7f5b', '#7d9e66', '#b3b77b', '#d9c98f', '#c9a271', '#a77f5f', '#8f7a70', '#c8c4c2', '#ffffff'],
        sea: ['#0b2f4f', '#1b5479', '#3b7ea1', '#74aac4', '#b4d5e2'],
        heat: ['#fff5eb', '#fdd0a2', '#fd8d3c', '#d94801', '#7f2704'],
        viridis: ['#440154', '#414487', '#2a788e', '#22a884', '#7ad151', '#fde725'],
        diverging: ['#2166ac', '#67a9cf', '#d1e5f0', '#f7f7f7', '#fddbc7', '#ef8a62', '#b2182b'],
        green: ['#a1662f', '#e0cd9a', '#f2f0c4', '#9fc37b', '#3f8f45', '#0b4f27'],
    };

    // A ramp's values and colours: a name, colours spread over the range, or [value, colour] pairs.
    function rampOf(ramp, low, high) {
        const list = typeof ramp === 'string' ? RAMPS[ramp] : ramp || RAMPS.gray;
        if (!list) throw new RangeError(`bro.geo: there is no ramp '${ramp}'; there are ${Object.keys(RAMPS).join(', ')}`);
        const pairs = Array.isArray(list[0]) && list[0].length === 2 ? list : list.map((c, i) => [low + (high - low) * (list.length > 1 ? i / (list.length - 1) : 0), c]);
        return { values: pairs.map((p) => p[0]), colors: pairs.map((p) => p[1]), rgba: pairs.flatMap((p) => rgba(p[1])) };
    }

    function rasterImage(r, options) {
        const o = options || {};
        need(r, 'rasterImage');
        const { width, height } = r;
        if (Array.isArray(o.bands)) {
            const out = new Uint8ClampedArray(width * height * 4);
            for (let i = 3; i < out.length; i += 4) out[i] = 255;
            o.bands.slice(0, 3).forEach((b, c) => {
                const v = r.band(b), s = r.range(b), [low, high] = o.range || [s.min, s.max], k = 255 / (high - low || 1);
                for (let i = 0; i < v.length; i++) {
                    if (v[i] !== v[i]) out[i * 4 + 3] = 0;
                    else out[i * 4 + c] = (v[i] - low) * k;
                }
            });
            return { width, height, data: out };
        }
        const band = num(o.band, 0), s = o.range ? null : r.range(band), [low, high] = o.range || [s.min, s.max];
        const ramp = rampOf(o.ramp, num(low, 0), num(high, 1));
        const b = N.paint(r, band, ramp.values, ramp.rgba, o.steps !== true);
        return { width, height, data: new Uint8ClampedArray(b.buffer, b.byteOffset, b.byteLength) };
    }

    // The colours a soft hillshade is laid over others with: black and white of little
    // weight, clear where the ground is level.
    function shadeRamp(strength, altitude) {
        const flat = raster({ width: 3, height: 3, bounds: [0, 0, 3, 3], crs: 3857, values: new Float32Array(9) });
        const level = hillshade(flat, { soft: true, altitude }).band(0)[4], k = num(strength, 1);
        const weight = (v) => Math.round(Math.min(1, Math.max(0, v * k)) * 255);
        return [[0, [20, 22, 40, weight(0.62)]], [level, [20, 22, 40, 0]], [level + 1e-4, [255, 255, 245, 0]], [1, [255, 255, 245, weight(0.38)]]];
    }
    // Mountains seen from afar are drawn steeper: by the metres to a pixel.
    const shadeSteepness = (metres) => Math.max(1, (metres / 60) ** 0.45);

    // What `rasterImage` gives, as something to draw on a canvas.
    function pictureOf(image) {
        if (image.canvas) return image.canvas;
        const c = globalThis.document ? globalThis.document.createElement('canvas') : new globalThis.OffscreenCanvas(image.width, image.height);
        c.width = image.width, c.height = image.height;
        c.getContext('2d').putImageData(new globalThis.ImageData(image.data, image.width, image.height), 0, 0);
        Object.defineProperty(image, 'canvas', { value: c });
        return c;
    }

    // ---- terrain in 3D ---------------------------------------------------------------------------------

    function terrainMesh(r, options) {
        const o = options || {};
        need(r, 'terrainMesh');
        const s = r.range(0);
        return N.terrainMesh(r, num(o.error, Math.max(0.01, (s.max - s.min) / 500)), num(o.exaggeration, 1), num(o.skirt, 0), num(o.size, 1025));
    }

    Object.assign(N.kit, { rampOf, isRaster, shadeRamp, shadeSteepness, pictureOf });
    Object.assign(geo, {
        raster, readRaster, encodeRaster, saveRaster, openRaster, rasterInfo: (s) => N.rasterInfo(s), warp, mosaic, calc, hillshade, slope, aspect, viewshed, drainage,
        zonal, rasterize, vectorize, rasterImage, terrainMesh, GeoRaster: N.Raster,
    });
})();
