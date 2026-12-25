// bro.geo.view (docs/geo-api.js): a map on a canvas that is panned and zoomed,
// of tilesets, layers and rasters. World coordinates are 0 to 1 across the Mercator
// square; at zoom z it is 256 * 2^z CSS pixels wide.

(function () {
    const N = globalThis.__bro_geo;
    const { match, placeLabels, num, LONLAT } = N.kit;
    const TILE = 512;      // the size vector tiles' paths are made at
    const KEEP = 384;      // tiles held for each tileset
    const LOADS = 6;       // at once

    const clamp = (v, a, b) => (v < a ? a : v > b ? b : v);
    const toWorld = (p) => {
        const s = Math.sin(clamp(p[1], -85.0511287798066, 85.0511287798066) * Math.PI / 180);
        return [(p[0] + 180) / 360, 0.5 - Math.atanh(s) / (2 * Math.PI)];
    };
    const toLonLat = (w) => [w[0] * 360 - 180, Math.atan(Math.sinh(Math.PI * (1 - 2 * w[1]))) * 180 / Math.PI];
    const now = () => globalThis.performance.now();

    // The features a rule draws, together where they look the same: a style may be
    // a function of the properties.
    function groupsOf(layer, rule) {
        const which = match(layer, rule.where);
        const live = ['fill', 'stroke', 'width', 'opacity', 'radius'].filter((k) => typeof rule[k] === 'function');
        if (!live.length) return which.length ? [{ style: rule, which }] : [];
        const groups = new Map();
        for (const i of which) {
            const p = layer.properties(i), style = { ...rule };
            for (const k of live) style[k] = rule[k](p, i);
            const key = live.map((k) => style[k]).join('|');
            if (!groups.has(key)) groups.set(key, { style, which: [] });
            groups.get(key).which.push(i);
        }
        return [...groups.values()];
    }

    function paint(ctx, path, style, scale) {
        const opacity = num(style.opacity, 1);
        if (opacity <= 0) return;
        ctx.globalAlpha = opacity;
        if (style.fill) {
            ctx.fillStyle = style.fill;
            ctx.fill(path);
        }
        if (style.stroke) {
            ctx.strokeStyle = style.stroke;
            ctx.lineWidth = num(style.width, 1) / scale;
            ctx.setLineDash((style.dash || []).map((v) => v / scale));
            ctx.stroke(path);
        }
    }

    const textFor = (rule, layer, i) => {
        const v = typeof rule.label === 'function' ? rule.label(layer.properties(i), i) : layer.get(i, rule.label);
        return v === undefined || v === null ? '' : String(v);
    };
    const priorityFor = (rule, layer, i) => {
        const v = typeof rule.priority === 'function' ? rule.priority(layer.properties(i), i) : typeof rule.priority === 'string' ? layer.get(i, rule.priority) : rule.priority;
        return num(v, 0);
    };
    // { text, at: [x, y], priority, rule }, `at` in the layer's own coordinates.
    function labelsOf(layer, rule) {
        const at = N.measure(layer, 'label'), out = [];
        for (const i of match(layer, rule.where)) {
            const text = textFor(rule, layer, i);
            if (text && at[i * 2] === at[i * 2]) out.push({ text, at: [at[i * 2], at[i * 2 + 1]], priority: priorityFor(rule, layer, i), rule, point: /Point$/.test(layer.type(i)) });
        }
        return out;
    }

    // ---- a tileset on the map -------------------------------------------------------

    class TileSource {
        constructor(view, spec) {
            this.view = view;
            this.spec = spec;
            this.set = spec.tiles;
            this.rules = spec.rules || [];
            this.tiles = new Map();
            this.wanted = [];
            this.loading = 0;
            this.clock = 0;
        }

        tile(z, x, y) { return this.tiles.get(`${z}/${x}/${y}`); }

        async load(z, x, y) {
            const t = { z, x, y, ready: false, failed: false, used: this.clock, paths: new Map(), labels: new Map() };
            this.tiles.set(`${z}/${x}/${y}`, t);
            this.loading++;
            try {
                const bytes = await this.set.tile(z, x, y);
                if (bytes && this.set.type === 'vector') t.layers = N.tile(bytes);
                else if (bytes) t.image = await globalThis.createImageBitmap(new globalThis.Blob([bytes]));
            } catch (e) {
                t.failed = true;
                this.view._failed(e);
            }
            t.ready = true;
            this.loading--;
            this.next();
            this.view.redraw();
        }

        next() {
            while (this.loading < LOADS && this.wanted.length) {
                const [z, x, y] = this.wanted.shift();
                if (!this.tile(z, x, y)) this.load(z, x, y);
            }
        }

        // What covers the view: tiles at the best zoom, and for those still to come
        // whatever is held above or below them.
        cover() {
            const { zoom, _size: size } = this.view, set = this.set;
            const z = clamp(set.type === 'vector' ? Math.floor(zoom + 0.001) - 1 : Math.round(zoom), set.minZoom, set.maxZoom);
            const n = 2 ** z, a = this.view._worldAt([0, 0]), b = this.view._worldAt(size), c = this.view._centre;
            const show = new Map(), missing = [];
            this.clock++;
            for (let y = Math.max(0, Math.floor(a[1] * n)); y <= Math.min(n - 1, Math.floor(b[1] * n)); y++) {
                for (let x = Math.floor(a[0] * n); x <= Math.floor(b[0] * n); x++) {
                    const wrapped = ((x % n) + n) % n, turn = Math.floor(x / n);
                    const t = this.tile(z, wrapped, y);
                    const put = (u, level) => {
                        u.used = this.clock;
                        show.set(`${turn}:${u.z}/${u.x}/${u.y}`, { t: u, turn, level });
                    };
                    if (t && t.ready) {
                        put(t, 2);
                        continue;
                    }
                    if (t) t.used = this.clock;
                    else missing.push([z, wrapped, y, Math.hypot((x + 0.5) / n - c[0], (y + 0.5) / n - c[1])]);
                    for (let up = 1; z - up >= set.minZoom; up++) {
                        const p = this.tile(z - up, wrapped >> up, y >> up);
                        if (!p || !p.ready || p.failed) continue;
                        put(p, 0);
                        break;
                    }
                    for (let k = 0; k < 4; k++) {
                        const p = this.tile(z + 1, wrapped * 2 + (k & 1), y * 2 + (k >> 1));
                        if (p && p.ready) put(p, 1);
                    }
                }
            }
            this.wanted = missing.sort((p, q) => p[3] - q[3]);
            this.next();
            if (this.tiles.size > KEEP) {
                const old = [...this.tiles.entries()].filter(([, t]) => t.ready && t.used < this.clock).sort((p, q) => p[1].used - q[1].used);
                for (const [k, t] of old.slice(0, this.tiles.size - KEEP)) {
                    if (t.image) t.image.close();
                    this.tiles.delete(k);
                }
            }
            return [...show.values()].sort((p, q) => p.level - q.level || p.t.z - q.t.z);
        }

        place({ t, turn }) {
            const n = 2 ** t.z, a = this.view._pixelAt([turn + t.x / n, t.y / n]), size = this.view._across / n;
            return [a[0], a[1], size];
        }

        draw(ctx, labels) {
            const ratio = this.view._ratio, snap = (v) => Math.round(v * ratio) / ratio;
            for (const s of this.cover()) {
                const [x, y, size] = this.place(s), t = s.t;
                const left = snap(x), top = snap(y), right = snap(x + size), bottom = snap(y + size);
                if (t.image) {
                    ctx.globalAlpha = num(this.spec.opacity, 1);
                    ctx.drawImage(t.image, left, top, right - left, bottom - top);
                    continue;
                }
                if (!t.layers) continue;
                ctx.save();
                ctx.beginPath();
                ctx.rect(left, top, right - left, bottom - top);
                ctx.clip();
                // What is only standing in gives way to what is there.
                if (s.level && this.first && this.view.background) {
                    ctx.globalAlpha = 1;
                    ctx.fillStyle = this.view.background;
                    ctx.fillRect(left, top, right - left, bottom - top);
                }
                ctx.translate(x, y);
                ctx.scale(size / TILE, size / TILE);
                this.rules.forEach((rule, i) => {
                    if (!this.view._shows(rule)) return;
                    for (const g of this.paths(t, rule, i)) paint(ctx, g.path, g.style, size / TILE);
                });
                ctx.restore();
                if (s.level !== 0) this.addLabels(s, x, y, size, labels);
            }
        }

        paths(t, rule, i) {
            if (!rule.fill && !rule.stroke) return [];
            if (!t.paths.has(i)) {
                const layer = t.layers.find((l) => l.name === rule.source);
                // Points keep about their size on screen: a tile is shown at half to
                // the whole of TILE.
                t.paths.set(i, !layer ? [] : groupsOf(layer, rule).map((g) => ({ style: g.style, path: N.tilePath(layer, g.which, TILE, num(g.style.radius, 3)) })));
            }
            return t.paths.get(i);
        }

        addLabels(s, x, y, size, labels) {
            this.rules.forEach((rule, i) => {
                if (!rule.label || !this.view._shows(rule)) return;
                if (!s.t.labels.has(i)) {
                    const layer = s.t.layers.find((l) => l.name === rule.source);
                    // A label's place in the margin is another tile's.
                    s.t.labels.set(i, layer ? labelsOf(layer, rule).filter((l) => l.at[0] >= 0 && l.at[0] < 1 && l.at[1] >= 0 && l.at[1] < 1) : []);
                }
                for (const l of s.t.labels.get(i)) labels.push({ ...l, x: x + l.at[0] * size, y: y + l.at[1] * size });
            });
        }

        close() {
            for (const t of this.tiles.values()) if (t.image) t.image.close();
            this.tiles.clear();
            this.wanted = [];
        }
    }

    // ---- a layer on the map -------------------------------------------------------------

    class LayerSource {
        constructor(view, spec) {
            this.view = view;
            this.spec = spec;
            this.layer = spec.layer;
            if (this.layer.crs && !LONLAT.has(this.layer.crs)) this.layer = N.transform(this.layer, 4326);
            this.rules = spec.rules || [spec];
            this.looks = [];  // of each rule, what looks the same
            this.made = null;
        }

        // Paths of what is on the screen and as much again around it, at one zoom,
        // kept until the view leaves them.
        paths() {
            const view = this.view, m = this.made, [w, h] = view._size;
            if (m) {
                const k = 2 ** (view.zoom - m.zoom), a = view._worldAt([0, 0]), b = view._worldAt(view._size);
                if (k > 0.7 && k < 1.5 && a[0] >= m.box[0] && a[1] >= m.box[1] && b[0] <= m.box[2] && b[1] <= m.box[3]) return m;
            }
            const zoom = view.zoom, across = 256 * 2 ** zoom, c = view._centre.slice();
            const centre = toLonLat(c);
            const p = N.projection('mercator', [-centre[0], 0, 0], [30, 60], [0, centre[1]], across / (2 * Math.PI), [0, 0], 0);
            p.view = [-w * 1.5, -h * 1.5, w * 1.5, h * 1.5];
            const groups = this.rules.map((rule, i) => {
                // Not for rules that are out of sight as long as these paths serve.
                if (!(rule.fill || rule.stroke) || zoom + 0.6 < num(rule.minZoom, -1) || zoom - 0.6 >= num(rule.maxZoom, 99)) return [];
                this.looks[i] = this.looks[i] || groupsOf(this.layer, rule);
                return this.looks[i].map((g) => ({ style: g.style, path: p.path(this.layer, g.which, num(g.style.radius, 3)) }));
            });
            this.made = { zoom, centre: c, groups, box: [c[0] - w * 1.5 / across, c[1] - h * 1.5 / across, c[0] + w * 1.5 / across, c[1] + h * 1.5 / across] };
            return this.made;
        }

        draw(ctx, labels) {
            const m = this.paths(), at = this.view._pixelAt(m.centre), k = 2 ** (this.view.zoom - m.zoom);
            ctx.save();
            ctx.translate(at[0], at[1]);
            ctx.scale(k, k);
            m.groups.forEach((groups, i) => {
                if (this.view._shows(this.rules[i])) for (const g of groups) paint(ctx, g.path, g.style, k);
            });
            ctx.restore();
            this.rules.forEach((rule, i) => {
                if (!rule.label || !this.view._shows(rule)) return;
                this.labels = this.labels || [];
                this.labels[i] = this.labels[i] || labelsOf(this.layer, rule).map((l) => ({ ...l, world: toWorld(l.at) }));
                const turn = Math.floor(this.view._centre[0]);
                for (const l of this.labels[i]) {
                    let dx = l.world[0] + turn - this.view._centre[0];
                    if (dx > 0.5) dx--;
                    else if (dx < -0.5) dx++;
                    const [x, y] = this.view._pixelAt([this.view._centre[0] + dx, l.world[1]]);
                    labels.push({ ...l, x, y });
                }
            });
        }

        close() {}
    }

    // ---- a raster on the map ------------------------------------------------------------

    const AROUND = 2 * Math.PI * 6378137;  // of Web Mercator's square, in its metres
    class RasterSource {
        constructor(view, spec) {
            const { isRaster } = N.kit, r = spec.raster;
            if (!isRaster(r)) throw new TypeError('bro.geo.view: { raster } is a GeoRaster (from bro.geo.readRaster or bro.geo.raster)');
            if (!r.crs) throw new TypeError('bro.geo.view: the raster does not say which coordinate system it is in: set its crs');
            this.view = view;
            this.spec = spec;
            this.made = null;
            const b = globalThis.bro.geo.warp(r, { crs: 3857, width: 2, height: 2 }).bounds;
            this.extent = [b[0] / AROUND + 0.5, 0.5 - b[3] / AROUND, b[2] / AROUND + 0.5, 0.5 - b[1] / AROUND];
            const of = (spec.bands || [num(spec.band, 0)]).map((k) => r.range(k));
            this.range = spec.range || [Math.min(...of.map((s) => num(s.min, 0))), Math.max(...of.map((s) => num(s.max, 1)))];
        }

        // Pictures of what is on the screen and some way around it, as fine as the screen.
        // While the view moves they are only stretched.
        pictures() {
            const view = this.view, m = this.made, e = this.extent, a = view._worldAt([0, 0]), b = view._worldAt(view._size);
            const meet = (x0, y0, x1, y1) => [Math.max(x0, e[0]), Math.max(y0, e[1]), Math.min(x1, e[2]), Math.min(y1, e[3])];
            const need = meet(a[0], a[1], b[0], b[1]);
            if (!(need[0] < need[2] && need[1] < need[3])) return null;
            if (m && need[0] >= m.box[0] && need[1] >= m.box[1] && need[2] <= m.box[2] && need[3] <= m.box[3]) {
                const k = 2 ** (view.zoom - m.zoom), slack = view._move || view._pointers.size ? 4 : 1.2;
                if (k < slack && k > 1 / slack) return m;
            }
            const x = (b[0] - a[0]) / 4, y = (b[1] - a[1]) / 4, box = meet(a[0] - x, a[1] - y, b[0] + x, b[1] + y);
            const { raster: r, bands, band, ramp, steps, hillshade: hills } = this.spec, geo = globalThis.bro.geo;
            const fine = view._across * Math.min(2, view._ratio), side = (v) => clamp(Math.round(v * fine), 2, 4096);
            const each = (e[2] - e[0]) * fine / r.width;  // the screen's pixels to one of the raster's
            const part = geo.warp(r, {
                crs: 3857, bounds: [(box[0] - 0.5) * AROUND, (0.5 - box[3]) * AROUND, (box[2] - 0.5) * AROUND, (0.5 - box[1]) * AROUND],
                width: side(box[2] - box[0]), height: side(box[3] - box[1]), resampling: this.spec.resampling || (each < 0.7 ? 'average' : each > 1.3 ? 'cubic' : 'bilinear'),
            });
            const images = [];
            if (bands) images.push(geo.rasterImage(part, { bands, range: this.range }));
            else if (ramp || !hills) images.push(geo.rasterImage(part, { band, ramp, steps, range: this.range }));
            if (hills) {
                // The Mercator square is stretched by as much as its cosine lacks.
                const o = hills === true ? {} : hills, squeeze = Math.cos(toLonLat([0, (box[1] + box[3]) / 2])[1] * Math.PI / 180);
                const steep = num(o.exaggeration, N.kit.shadeSteepness(AROUND * squeeze / view._across));
                const lit = geo.hillshade(part, { soft: true, azimuth: o.azimuth, altitude: o.altitude, exaggeration: steep / squeeze });
                images.push(geo.rasterImage(lit, { ramp: N.kit.shadeRamp(o.strength, o.altitude) }));
            }
            this.made = { zoom: view.zoom, box, list: images.map(N.kit.pictureOf) };
            return this.made;
        }

        draw(ctx) {
            const m = this.pictures();
            if (!m) return;
            const a = this.view._pixelAt([m.box[0], m.box[1]]), b = this.view._pixelAt([m.box[2], m.box[3]]);
            ctx.globalAlpha = num(this.spec.opacity, 1);
            for (const p of m.list) ctx.drawImage(p, a[0], a[1], b[0] - a[0], b[1] - a[1]);
        }

        close() { this.made = null; }
    }

    // ---- the view -------------------------------------------------------------------------

    class MapView {
        constructor(canvas, options) {
            const o = options || {};
            this.canvas = canvas;
            this.background = o.background || null;
            this.minZoom = num(o.minZoom, 0);
            this.maxZoom = num(o.maxZoom, 22);
            this.onchange = o.onchange || null;
            this.onerror = o.onerror || null;
            this._zoom = clamp(num(o.zoom, 1), this.minZoom, this.maxZoom);
            this._centre = toWorld(o.center || [0, 0]);
            this._move = null;      // what is under way: a flight, a glide or a zoom
            this._frame = 0;
            this._pointers = new Map();
            this._trail = [];
            this._off = [];
            this._measure();
            this.layers = o.layers || [];
            if (o.bounds) this.fitBounds(o.bounds, o);
            if (o.interactive !== false && canvas.addEventListener) this._listen();
            this.redraw();
        }

        get zoom() { return this._zoom; }
        set zoom(z) { this.setView({ zoom: z }); }
        get center() {
            const [x, y] = toLonLat(this._centre);
            return [((x + 180) % 360 + 360) % 360 - 180, y];
        }
        set center(p) { this.setView({ center: p }); }
        /** [west, south, east, north] of what is shown. */
        get bounds() {
            const a = toLonLat(this._worldAt([0, 0])), b = toLonLat(this._worldAt(this._size));
            return [a[0], b[1], b[0], a[1]];
        }
        get layers() { return this._specs; }
        set layers(specs) {
            const old = this._sources || [];
            this._specs = specs;
            this._sources = specs.map((s) => {
                const kept = old.find((x) => x.spec === s);
                if (kept) return kept;
                if (s.tiles) return new TileSource(this, s);
                if (s.layer) return new LayerSource(this, s);
                if (s.raster) return new RasterSource(this, s);
                throw new TypeError('bro.geo.view: a layer has { tiles } (from bro.geo.openTiles), { layer } (a GeoLayer) or { raster } (a GeoRaster)');
            });
            this._sources.forEach((s, i) => { s.first = i === 0; });
            for (const s of old) if (!this._sources.includes(s)) s.close();
            this.redraw();
        }

        get _across() { return 256 * 2 ** this._zoom; }
        _worldAt(p) { return [this._centre[0] + (p[0] - this._size[0] / 2) / this._across, this._centre[1] + (p[1] - this._size[1] / 2) / this._across]; }
        _pixelAt(w) { return [(w[0] - this._centre[0]) * this._across + this._size[0] / 2, (w[1] - this._centre[1]) * this._across + this._size[1] / 2]; }
        _shows(rule) { return this._zoom >= num(rule.minZoom, -1) && this._zoom < num(rule.maxZoom, 99) && rule.visible !== false; }
        _failed(e) {
            if (this.onerror) this.onerror(e);
            else console.warn('bro.geo.view: a tile could not be read:', e && e.message);
        }

        _measure() {
            const c = this.canvas, w = c.clientWidth || c.width, h = c.clientHeight || c.height;
            this._size = [w, h];
            this._ratio = c.width / Math.max(1, w);
        }
        /** Makes the canvas as sharp as the screen at its size on the page. */
        resize() {
            const c = this.canvas, r = globalThis.devicePixelRatio || 1;
            if (c.clientWidth) {
                c.width = Math.round(c.clientWidth * r);
                c.height = Math.round(c.clientHeight * r);
            }
            this._measure();
            this.redraw();
        }

        /** Longitude and latitude to the canvas's CSS pixels, and back. */
        project(p) {
            const w = toWorld(p);
            let dx = w[0] - this._centre[0];
            dx -= Math.round(dx);
            return this._pixelAt([this._centre[0] + dx, w[1]]);
        }
        unproject(p) {
            const [x, y] = toLonLat(this._worldAt(p));
            return [((x + 180) % 360 + 360) % 360 - 180, y];
        }

        _settle(centre, zoom) {
            this._zoom = clamp(zoom, this.minZoom, this.maxZoom);
            const half = Math.min(0.5, this._size[1] / 2 / this._across);
            this._centre = [centre[0], clamp(centre[1], half, 1 - half)];
        }
        _zoomAbout(pixel, zoom) {
            const w = this._worldAt(pixel);
            zoom = clamp(zoom, this.minZoom, this.maxZoom);
            const across = 256 * 2 ** zoom;
            this._settle([w[0] - (pixel[0] - this._size[0] / 2) / across, w[1] - (pixel[1] - this._size[1] / 2) / across], zoom);
        }

        setView(to, options) {
            const zoom = clamp(num(to.zoom, this._zoom), this.minZoom, this.maxZoom);
            const centre = to.center ? toWorld(to.center) : this._centre.slice();
            centre[0] += Math.round(this._centre[0] - centre[0]);  // the short way around
            const ms = options && options.animate ? num(options.duration, 600) : 0;
            if (!ms) {
                this._move = null;
                this._settle(centre, zoom);
                this.redraw();
                return;
            }
            const from = this._centre.slice(), z0 = this._zoom, start = now();
            const dz = zoom - z0, far = Math.hypot(centre[0] - from[0], centre[1] - from[1]);
            // Far away: out until both ends are in sight, and in again.
            const both = Math.log2(Math.max(1e-9, Math.min(...this._size) / (256 * Math.max(far, 1e-12))));
            const dip = Math.max(0, Math.min(z0, zoom) - Math.max(both, this.minZoom));
            this._move = (t) => {
                const u = clamp((t - start) / ms, 0, 1), e = u * u * (3 - 2 * u);
                // Moves as the scale allows: most of the way while zoomed out.
                const k = dz === 0 ? e : (1 - 2 ** (-dz * e)) / (1 - 2 ** -dz);
                const s = dip > 0.5 ? clamp((e - 0.25) * 2, 0, 1) : k, along = dip > 0.5 ? s * s * (3 - 2 * s) : s;
                this._settle([from[0] + (centre[0] - from[0]) * along, from[1] + (centre[1] - from[1]) * along], z0 + dz * e - dip * Math.min(1, 4 * e, 4 * (1 - e)));
                return u < 1;
            };
            this.redraw();
        }

        fitBounds(b, options) {
            const pad = num(options && options.padding, 20), p = toWorld([b[0], b[3]]), q = toWorld([b[2], b[1]]);
            const w = Math.max(1, this._size[0] - pad * 2), h = Math.max(1, this._size[1] - pad * 2);
            const zoom = Math.min(Math.log2(w / 256 / Math.max(1e-12, q[0] - p[0])), Math.log2(h / 256 / Math.max(1e-12, q[1] - p[1])));
            this.setView({ center: toLonLat([(p[0] + q[0]) / 2, (p[1] + q[1]) / 2]), zoom }, options);
        }

        redraw() {
            if (this._frame || this._closed || !globalThis.requestAnimationFrame) return;
            this._frame = globalThis.requestAnimationFrame((t) => {
                this._frame = 0;
                const move = this._move;
                if (move && !move(now()) && this._move === move) this._move = null;
                this.draw();
                if (this._move) this.redraw();
            });
        }

        /** Draws now, on the canvas or on another context in CSS pixels. */
        draw(context) {
            if (this._closed) return;
            this._measure();
            const ctx = context || this.canvas.getContext('2d'), [w, h] = this._size;
            ctx.save();
            if (!context) {
                ctx.setTransform(this._ratio, 0, 0, this._ratio, 0, 0);
                ctx.clearRect(0, 0, w, h);
            }
            ctx.beginPath();
            ctx.rect(0, 0, w, h);
            ctx.clip();
            if (this.background) {
                ctx.fillStyle = this.background;
                ctx.fillRect(0, 0, w, h);
            }
            ctx.lineJoin = ctx.lineCap = 'round';
            const labels = [];
            for (const s of this._sources) {
                ctx.globalAlpha = 1;
                if (s.spec.visible !== false && this._shows(s.spec)) s.draw(ctx, labels);
            }
            ctx.globalAlpha = 1;
            ctx.setLineDash([]);
            this._labels(ctx, labels);
            ctx.restore();
            const at = `${this._centre}|${this._zoom}|${this._size}`;
            if (this.onchange && at !== this._last) this.onchange(this);
            this._last = at;
        }

        _labels(ctx, labels) {
            const [w, h] = this._size;
            const list = labels.filter((l) => l.x > -100 && l.y > -40 && l.x < w + 100 && l.y < h + 40).map((l) => {
                const r = l.rule;
                return { ...l, font: r.font || '12px sans-serif', radius: l.point && (r.fill || r.stroke) ? (typeof r.radius === 'number' ? r.radius : 3) : 0, spots: r.spots };
            });
            ctx.textAlign = 'center';
            ctx.textBaseline = 'middle';
            const said = new Map();
            this.labels = placeLabels(list, { context: ctx, padding: 3, bounds: [0, 0, w, h], cut: true }).filter(({ label, x, y }) => {
                // The same name from two tiles is one thing.
                const near = (said.get(label.text) || []).some((p) => Math.hypot(p[0] - x, p[1] - y) < 250);
                if (!near) said.set(label.text, [...(said.get(label.text) || []), [x, y]]);
                return !near;
            });
            for (const { label, x, y } of this.labels) {
                const r = label.rule;
                ctx.font = label.font;
                if (r.halo !== null) {
                    ctx.strokeStyle = r.halo || 'rgba(255,255,255,0.85)';
                    ctx.lineWidth = num(r.haloWidth, 3);
                    ctx.strokeText(label.text, x, y);
                }
                ctx.fillStyle = r.color || '#222';
                ctx.fillText(label.text, x, y);
            }
        }

        /** The features under a pixel, the topmost first. */
        pick(pixel, tolerance) {
            const at = this.unproject(pixel), reach = num(tolerance, 4), out = [];
            const beside = this.unproject([pixel[0] + reach, pixel[1]]), metres = N.distance(at, beside);
            for (const s of [...this._sources].reverse()) {
                if (s instanceof RasterSource) continue;
                if (s instanceof LayerSource) {
                    for (const n of N.nearest(s.layer, at, 16, metres)) out.push({ spec: s.spec, layer: s.layer, index: n.index, properties: s.layer.properties(n.index) });
                    continue;
                }
                for (const shown of s.cover().reverse()) {
                    if (shown.level === 0 || !shown.t.layers) continue;
                    const [x, y, size] = s.place(shown), p = [(pixel[0] - x) / size, (pixel[1] - y) / size];
                    if (p[0] < 0 || p[1] < 0 || p[0] >= 1 || p[1] >= 1) continue;
                    for (const rule of [...s.rules].reverse()) {
                        const layer = shown.t.layers.find((l) => l.name === rule.source);
                        if (!layer || !this._shows(rule)) continue;
                        const drawn = new Set(match(layer, rule.where));
                        for (const n of N.nearest(layer, p, 16, reach / size)) {
                            if (drawn.has(n.index) && !out.some((o) => o.layer === layer && o.index === n.index)) out.push({ spec: s.spec, layer, index: n.index, properties: layer.properties(n.index) });
                        }
                    }
                }
            }
            return out;
        }

        // ---- the pointer ---------------------------------------------------------

        _listen() {
            const c = this.canvas;
            const on = (name, f, o) => {
                c.addEventListener(name, f, o);
                this._off.push(() => c.removeEventListener(name, f, o));
            };
            const place = (e) => {
                const r = c.getBoundingClientRect();
                return [e.clientX - r.left, e.clientY - r.top];
            };
            on('pointerdown', (e) => {
                if (e.button > 0) return;
                if (c.setPointerCapture) c.setPointerCapture(e.pointerId);
                this._move = null;
                this._trail = [];
                this._pointers.set(e.pointerId, place(e));
            });
            on('pointermove', (e) => {
                const was = this._pointers.get(e.pointerId);
                if (!was) return;
                const at = place(e), others = [...this._pointers.entries()].filter(([id]) => id !== e.pointerId);
                this._pointers.set(e.pointerId, at);
                if (others.length) {  // two fingers: about the point between them
                    const o = others[0][1], mid = [(at[0] + o[0]) / 2, (at[1] + o[1]) / 2], before = [(was[0] + o[0]) / 2, (was[1] + o[1]) / 2];
                    const k = Math.hypot(at[0] - o[0], at[1] - o[1]) / Math.max(1, Math.hypot(was[0] - o[0], was[1] - o[1]));
                    this._drag(mid[0] - before[0], mid[1] - before[1]);
                    this._zoomAbout(mid, this._zoom + Math.log2(Math.max(k, 1e-3)));
                } else this._drag(at[0] - was[0], at[1] - was[1]);
                this._trail.push([now(), at[0], at[1]]);
                if (this._trail.length > 12) this._trail.shift();
                this.redraw();
            });
            const up = (e) => {
                if (!this._pointers.delete(e.pointerId) || this._pointers.size) return;
                this._glide();
            };
            on('pointerup', up);
            on('pointercancel', up);
            on('wheel', (e) => {
                e.preventDefault();
                const lines = e.deltaMode === 1 ? 20 : e.deltaMode === 2 ? 400 : 1;
                this._wheel(place(e), -e.deltaY * lines / (e.ctrlKey ? 60 : 240));
            }, { passive: false });
            on('dblclick', (e) => this._wheel(place(e), e.shiftKey ? -1 : 1));
        }

        _drag(dx, dy) { this._settle([this._centre[0] - dx / this._across, this._centre[1] - dy / this._across], this._zoom); }

        // On after the hand lets go, slowing down.
        _glide() {
            const t1 = now(), recent = this._trail.filter((p) => t1 - p[0] < 80);
            if (recent.length < 2) return;
            const a = recent[0], b = recent[recent.length - 1], ms = Math.max(8, b[0] - a[0]);
            const v = [(b[1] - a[1]) / ms, (b[2] - a[2]) / ms];
            if (Math.hypot(v[0], v[1]) < 0.05) return;
            let last = t1;
            this._move = (t) => {
                const dt = Math.min(64, t - last), k = Math.exp(-dt / 220);
                last = t;
                this._drag(v[0] * 220 * (1 - k), v[1] * 220 * (1 - k));
                v[0] *= k;
                v[1] *= k;
                return Math.hypot(v[0], v[1]) > 0.01;
            };
            this.redraw();
        }

        // Towards a zoom that each turn of the wheel moves on.
        _wheel(pixel, by) {
            const w = this._wheeling && this._move === this._wheeling.move ? this._wheeling : { to: this._zoom };
            w.to = clamp(w.to + by, this.minZoom, this.maxZoom);
            w.pixel = pixel;
            let last = now();
            w.move = (t) => {
                const k = 1 - Math.exp(-Math.min(64, t - last) / 60), left = w.to - this._zoom;
                last = t;
                this._zoomAbout(w.pixel, Math.abs(left) < 0.002 ? w.to : this._zoom + left * k);
                return Math.abs(left) >= 0.002;
            };
            this._wheeling = w;
            this._move = w.move;
            this.redraw();
        }

        /** True when every tile in view is there. */
        get settled() {
            return !this._move && this._sources.every((s) => !(s instanceof TileSource) || (!s.loading && !s.wanted.length));
        }

        close() {
            this._closed = true;
            if (this._frame) globalThis.cancelAnimationFrame(this._frame);
            for (const f of this._off) f();
            for (const s of this._sources) s.close();
            this._sources = [];
        }
    }

    globalThis.bro.geo.view = (canvas, options) => new MapView(canvas, options);
    globalThis.bro.geo.MapView = MapView;
})();
