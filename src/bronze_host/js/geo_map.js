// bro.geo.map (docs/geo-map-api.js): a finished map from a few words. The map is
// laid out once, as a list of shapes, texts and pictures, which is then drawn on a
// canvas, written as SVG, or printed to a PDF. Also what else src/geo/bind/
// native_geo_map.cpp has: the whole globe, dated datums and tilesets.

(function () {
    const N = globalThis.__bro_geo, geo = globalThis.bro.geo;
    const { match, num, rampOf, isRaster, shadeRamp, shadeSteepness, pictureOf, LONLAT } = N.kit;
    const clamp = (v, a, b) => (v < a ? a : v > b ? b : v);
    const isLayer = (v) => v instanceof N.Layer;

    // What a projection was made with, for pictures drawn through it.
    const MADE = new WeakMap(), makeProjection = N.projection;
    N.projection = (...a) => {
        const p = makeProjection(...a);
        MADE.set(p, a);
        return p;
    };

    // ---- looks ----------------------------------------------------------------------

    const SANS = 'system-ui, "Segoe UI", Helvetica, Arial, sans-serif', SERIF = 'Georgia, "Times New Roman", serif';
    const THEMES = {
        paper: {
            page: '#fbf9f4', water: '#d5e4ea', land: '#f3eee1', park: '#dbe5c8', built: '#e6ded0', ice: '#ffffff', edge: '#8fb0bf', border: '#a08f7c', road: '#ffffff', casing: '#c6b9a3',
            major: '#f4d58b', majorCasing: '#c49a4a', rail: '#9a948a', river: '#8fb8cc', text: '#2f2b26', soft: '#6f675c', waterText: '#4d7f97', halo: '#fbf7ec', grid: '#9db3bc', accent: '#b3402a',
            font: SANS, titleFont: SERIF, areaFont: SERIF,
        },
        atlas: {
            page: '#ffffff', water: '#c3dff0', land: '#f7f2dc', park: '#cfe3b4', built: '#ead9c4', ice: '#f7fbff', edge: '#5b9cc4', border: '#8c4a6b', road: '#ffffff', casing: '#b98f6a',
            major: '#f0a35e', majorCasing: '#a8602c', rail: '#555555', river: '#4f9fd0', text: '#1c1c1c', soft: '#555555', waterText: '#2a6f9e', halo: '#ffffff', grid: '#7fb4d3', accent: '#c1272d',
            font: SANS, titleFont: SERIF, areaFont: SERIF,
        },
        light: {
            page: '#ffffff', water: '#dfe7ec', land: '#f6f6f4', park: '#e6ede0', built: '#ecebe8', ice: '#ffffff', edge: '#bccbd3', border: '#b9b6b0', road: '#ffffff', casing: '#d4d1cb',
            major: '#ffffff', majorCasing: '#bdb8af', rail: '#c0bdb8', river: '#c3d3dc', text: '#33363a', soft: '#7a7f85', waterText: '#7e98a6', halo: '#ffffff', grid: '#c9d2d7', accent: '#2a6fdb',
            font: SANS, titleFont: SANS, areaFont: SANS,
        },
        dark: {
            page: '#14181d', water: '#0f1a24', land: '#232a31', park: '#24332c', built: '#2b3036', ice: '#39434d', edge: '#36506a', border: '#59636e', road: '#4a545f', casing: '#1a1f25',
            major: '#a98a4f', majorCasing: '#1a1f25', rail: '#4d555e', river: '#22435c', text: '#e8ecf0', soft: '#9aa5b0', waterText: '#6fa0c4', halo: '#14181d', grid: '#33414d', accent: '#ff7a59',
            font: SANS, titleFont: SANS, areaFont: SANS,
        },
    };

    // What the words of `as` mean. `rank` says whose names go first.
    const roadWidth = { motorway: 5, trunk: 4.4, primary: 3.8, secondary: 3, tertiary: 2.4, unclassified: 1.7, residential: 1.7, living_street: 1.4, service: 0.9 };
    const KINDS = {
        land: (t) => ({ fill: t.land, stroke: t.edge, width: 0.6 }),
        country: (t) => ({ fill: t.land, stroke: t.border, width: 0.7, rank: 4 }),
        region: (t) => ({ stroke: t.border, width: 0.5, dash: [4, 2.5], rank: 3, color: t.soft }),
        water: (t) => ({ fill: t.water, stroke: t.edge, width: 0.5, italic: true, color: t.waterText, rank: 3 }),
        ice: (t) => ({ fill: t.ice, stroke: t.edge, width: 0.4 }),
        park: (t) => ({ fill: t.park, italic: true, color: t.soft, rank: 1 }),
        built: (t) => ({ fill: t.built }),
        river: (t) => ({ stroke: t.river, width: 1.1, color: t.waterText, italic: true, rank: 2, repeat: 420 }),
        road: (t) => ({ road: true, stroke: t.road, casing: t.casing, width: 2, rank: 2, repeat: 320, textSize: 10 }),
        rail: (t) => ({ stroke: t.rail, width: 1.1, dash: [7, 3] }),
        border: (t) => ({ stroke: t.border, width: 0.9, dash: [6, 2, 1.5, 2] }),
        coast: (t) => ({ stroke: t.edge, width: 0.7 }),
        city: (t) => ({ fill: t.page, stroke: t.text, width: 1.2, radius: 2.6, rank: 5, named: true }),
        place: (t) => ({ fill: t.accent, stroke: t.page, width: 1.2, radius: 4, rank: 6 }),
        route: (t) => ({ stroke: t.accent, width: 3, casing: t.page, casingWidth: 1.4, rank: 6 }),
        area: (t) => ({ fill: `${t.accent}33`, stroke: t.accent, width: 1.2, rank: 4 }),
    };
    const LABELS = { country: 'NAME', region: 'NAME', water: 'name', river: 'name', road: 'name', city: 'NAME', park: 'name' };

    // ---- measuring text -------------------------------------------------------------------

    let ruler = null;
    const widths = new Map();
    function widthOf(text, font) {
        const key = `${font}|${text}`;
        let w = widths.get(key);
        if (w === undefined) {
            if (!ruler) ruler = new globalThis.OffscreenCanvas(4, 4).getContext('2d');
            ruler.font = font;
            w = ruler.measureText(text).width;
            if (widths.size > 20000) widths.clear();
            widths.set(key, w);
        }
        return w;
    }
    // A text's letters, with the marks on them. Scripts whose letters join or change
    // beside each other stay whole.
    function lettersOf(text) {
        if (/[\u0590-\u08ff\u0900-\u109f\u1780-\u17ff\ufb1d-\ufdff\ufe70-\ufeff]/.test(text)) return [text];
        const out = [];
        for (const c of text) {
            if (out.length && /[\u0300-\u036f\u200d\ufe0f]/.test(c)) out[out.length - 1] += c;
            else out.push(c);
        }
        return out;
    }
    // The even split of a name on two lines.
    function wrapped(text) {
        const words = text.split(' ');
        let best = null, least = Infinity;
        for (let i = 1; i < words.length; i++) {
            const a = words.slice(0, i).join(' '), b = words.slice(i).join(' '), longer = Math.max(a.length, b.length);
            if (longer < least) least = longer, best = [a, b];
        }
        return best;
    }

    // ---- the projection and how much ground a pixel is -----------------------------------------

    function boxOf(layers) {
        const b = [Infinity, Infinity, -Infinity, -Infinity];
        for (const l of layers) {
            const x = l.bounds;
            if (x) b[0] = Math.min(b[0], x[0]), b[1] = Math.min(b[1], x[1]), b[2] = Math.max(b[2], x[2]), b[3] = Math.max(b[3], x[3]);
        }
        return b[0] <= b[2] ? b : null;
    }
    // A box as an outline with enough points to follow a projection's curves.
    function outlineOf(b) {
        const xy = [], n = 24;
        const side = (x0, y0, x1, y1) => { for (let i = 0; i < n; i++) xy.push(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n); };
        side(b[0], b[1], b[2], b[1]), side(b[2], b[1], b[2], b[3]), side(b[2], b[3], b[0], b[3]), side(b[0], b[3], b[0], b[1]);
        return N.build(new Float64Array(xy), null, new Uint32Array([0, xy.length / 2]), new Uint8Array([1]), new Uint32Array([0, 1]), 4326);
    }
    // The projection a cartographer would take for an extent.
    function usualProjection(b) {
        const w = b[2] - b[0], h = b[3] - b[1], lat = (b[1] + b[3]) / 2, center = [(b[0] + b[2]) / 2, clamp(lat, -89, 89)];
        if (w > 200) return h > 100 || Math.abs(lat) < 40 ? ['equalEarth', {}] : ['azimuthalEqualArea', { center: [center[0], lat > 0 ? 90 : -90] }];
        if (Math.max(w * Math.cos(lat * Math.PI / 180), h) < 4) return ['transverseMercator', { center }];
        if (Math.abs(lat) > 65 || w > 100 || h > 60) return ['azimuthalEqualArea', { center }];
        if (Math.abs(lat) > 15 && w > h) return ['albers', { center, parallels: [b[1] + h / 6, b[3] - h / 6] }];
        return ['azimuthalEqualArea', { center }];
    }

    // ---- laying out ---------------------------------------------------------------------------------

    class Layout {
        constructor(spec) {
            const s = this.spec = spec || {};
            this.width = num(s.width, 900);
            this.height = num(s.height, 620);
            const base = typeof s.theme === 'string' || !s.theme ? THEMES[s.theme || 'paper'] : { ...THEMES[s.theme.base || 'paper'], ...s.theme };
            if (!base) throw new RangeError(`bro.geo.map: there is no theme '${s.theme}'; there are ${Object.keys(THEMES).join(', ')}`);
            this.theme = base;
            this.scaleText = num(s.textScale, 1);
            this.items = [];
            this.texts = [];
            this.legend = [];
            this.labels = [];
            this.layers = (s.layers || []).map((l) => this.layerOf(l));
            this.frame();
            this.project();
            this.ground();
            for (const l of this.layers) if (l.raster) this.rasterLayer(l);
            this.shapes();
            if (s.graticule) this.graticule();
            this.furniture();
            this.names();
            this.items.push({ kind: 'clip', box: null });
            this.items.push(...this.over, ...this.texts);
        }

        font(size, options) {
            const o = options || {};
            return `${o.italic ? 'italic ' : ''}${o.weight ? `${o.weight} ` : ''}${Math.round(size * this.scaleText * 10) / 10}px ${o.family || this.theme.font}`;
        }

        // A layer's own words over what its kind says.
        layerOf(given) {
            if (isLayer(given) || isRaster(given)) given = isLayer(given) ? { data: given } : { raster: given };
            const l = { ...given };
            if (l.raster) return l;
            l.data = geo.from(l.data);
            if (l.data.crs && !LONLAT.has(l.data.crs)) l.data = N.transform(l.data, 4326);
            const first = l.data.length ? l.data.type(0) || '' : '';
            const kind = l.as || (/Point/.test(first) ? 'place' : /Line/.test(first) ? 'route' : 'land');
            if (!KINDS[kind]) throw new RangeError(`bro.geo.map: there is no kind '${l.as}'; there are ${Object.keys(KINDS).join(', ')}`);
            const out = { ...KINDS[kind](this.theme), ...l, as: kind };
            if (out.label === true || (out.label === undefined && LABELS[kind])) {
                const names = l.data.columns.map((c) => c.name);
                out.label = [LABELS[kind], 'name', 'NAME', 'Name'].find((n) => names.includes(n));
            }
            return out;
        }

        // Title above, map below, both within the page's margins.
        frame() {
            const s = this.spec, m = num(s.margin, s.title ? 22 : 0);
            let top = m;
            this.over = [];
            const line = (text, size, options, color) => {
                this.over.push({ kind: 'text', text, x: m, y: top + size, font: this.font(size, options), color, align: 'left' });
                top += size * 1.35;
            };
            if (s.title) line(s.title, 26, { family: this.theme.titleFont, weight: 600 }, this.theme.text);
            if (s.subtitle) line(s.subtitle, 13, {}, this.theme.soft);
            if (s.title || s.subtitle) top += 8;
            const foot = s.source ? 18 : 0;
            if (s.source) this.over.push({ kind: 'text', text: s.source, x: this.width - m, y: this.height - Math.max(m, 14) + 6, font: this.font(10), color: this.theme.soft, align: 'right' });
            this.box = [m, top, this.width - m, this.height - Math.max(m, foot ? 14 : 0) - (foot ? 8 : 0)];
        }

        project() {
            const s = this.spec, [x0, y0, x1, y1] = this.box, pad = num(s.padding, s.bounds ? 0 : 16);
            const fit = s.fit ? [].concat(s.fit).map((l) => geo.from(l)) : this.layers.filter((l) => l.data).map((l) => l.data);
            let b = s.bounds || boxOf(fit);
            if (!b) {
                const r = this.layers.find((l) => l.raster);
                if (!r) b = [-180, -90, 180, 90];
                else {
                    const x = r.raster.bounds;
                    b = LONLAT.has(r.raster.crs) || !r.raster.crs ? x : boxOf([N.transform(N.withCrs(outlineOf(x), r.raster.crs), 4326)]);
                }
            }
            this.bounds = b;
            const inner = [x0 + pad, y0 + pad, x1 - pad, y1 - pad];
            if (s.projection && typeof s.projection === 'object' && typeof s.projection.project === 'function') this.proj = s.projection;
            else {
                const [name, usual] = usualProjection(b);
                const given = typeof s.projection === 'string' ? { name: s.projection } : s.projection || {};
                const o = given.name && given.name !== name ? { center: [(b[0] + b[2]) / 2, (b[1] + b[3]) / 2], ...given } : { ...usual, ...given };
                const world = b[2] - b[0] >= 359 && b[3] - b[1] >= 170;
                if (world && !given.center) delete o.center;
                this.proj = geo.projection(given.name || name, { ...o, box: inner, fit: undefined });
                // The box alone when it was asked for; the things themselves when not.
                if (!world) this.proj.fit(inner, s.bounds ? outlineOf(b) : fit.length ? fit : outlineOf(b));
                this.world = world;
            }
            this.proj.view = this.box;
            // Metres to a pixel in the middle.
            const c = [(x0 + x1) / 2, (y0 + y1) / 2];
            const metres = () => {
                const p = this.proj.invert([c[0] - 4, c[1]]), q = this.proj.invert([c[0] + 4, c[1]]);
                return p && q ? N.distance(p, q) / 8 : 40000000 / this.width;
            };
            this.ground1 = metres();
            if (!(s.scale > 0)) return;
            // So many to one on paper, where 96 pixels are an inch.
            const t = this.proj.translate, m = this.proj.project([(b[0] + b[2]) / 2, (b[1] + b[3]) / 2]) || c, k = this.ground1 / (s.scale * 0.0254 / 96);
            this.proj.scale *= k;
            this.proj.translate = [c[0] - (m[0] - t[0]) * k, c[1] - (m[1] - t[1]) * k];
            this.ground1 = metres();
            // What the sheet shows now.
            const seen = [];
            for (const x of [x0, c[0], x1]) for (const y of [y0, c[1], y1]) seen.push(this.proj.invert([x, y]));
            const at = seen.filter(Boolean), xs = at.map((p) => p[0]), ys = at.map((p) => p[1]);
            if (at.length === 9 && Math.max(...xs) - Math.min(...xs) < 180) this.bounds = [Math.min(...xs), Math.min(...ys), Math.max(...xs), Math.max(...ys)];
        }

        ground() {
            const t = this.theme, [x0, y0, x1, y1] = this.box;
            this.items.push({ kind: 'rect', x: 0, y: 0, w: this.width, h: this.height, fill: t.page });
            this.items.push({ kind: 'clip', box: this.box });
            const water = this.spec.background || (this.layers.some((l) => ['land', 'country', 'water', 'coast'].includes(l.as)) ? t.water : t.land);
            if (this.world) this.items.push({ kind: 'sphere', fill: water });
            else this.items.push({ kind: 'rect', x: x0, y: y0, w: x1 - x0, h: y1 - y0, fill: water });
        }

        // ---- pictures ---------------------------------------------------------------------

        drape(r) {
            const made = MADE.get(this.proj);
            if (!made) throw new Error('bro.geo.map: a raster needs a projection from bro.geo.projection');
            const [x0, y0, x1, y1] = this.box, fine = Math.min(num(this.spec.pixelRatio, 2), 4096 / Math.max(x1 - x0, y1 - y0));
            const w = Math.round((x1 - x0) * fine), h = Math.round((y1 - y0) * fine);
            return N.drape(r, made[0], made[1], made[2], made[3], this.proj.scale, this.proj.translate, made[6] || 0, this.box, w, h, 'bilinear');
        }
        // No finer than the paper shows, so that nothing glitters.
        coarser(r) {
            const b = r.bounds, metres = LONLAT.has(r.crs) ? (b[3] - b[1]) * 111195 / r.height : (b[3] - b[1]) / r.height;
            const share = this.ground1 / 2 / metres;
            return share > 1.5 ? N.warp(r, 0, undefined, 0, Math.max(2, Math.round(r.width / share)), Math.max(2, Math.round(r.height / share)), 'average') : r;
        }
        rasterLayer(l) {
            const [x0, y0, x1, y1] = this.box;
            const put = (image, opacity) => this.items.push({ kind: 'image', image, x: x0, y: y0, w: x1 - x0, h: y1 - y0, opacity });
            const r = this.coarser(l.raster);
            if (Array.isArray(l.bands)) put(geo.rasterImage(this.drape(r), { bands: l.bands, range: l.range }), num(l.opacity, 1));
            else if (l.ramp) {
                const s = l.range ? { min: l.range[0], max: l.range[1] } : r.range(0);
                put(geo.rasterImage(this.drape(r), { ramp: l.ramp, range: [s.min, s.max], steps: l.steps }), num(l.opacity, 1));
                if (l.title) this.legend.push({ kind: 'ramp', text: l.title, ...rampOf(l.ramp, s.min, s.max), unit: l.unit || '' });
            }
            if (l.hillshade) this.shade(r, l.hillshade);
        }
        // Laid over with little weight, so that the colours beneath stay themselves on
        // level ground.
        shade(r, options) {
            const o = options === true ? {} : options, [x0, y0, x1, y1] = this.box;
            const lit = geo.hillshade(r, { soft: true, azimuth: o.azimuth, altitude: o.altitude, exaggeration: num(o.exaggeration, shadeSteepness(this.ground1)) });
            const image = geo.rasterImage(this.drape(lit), { ramp: shadeRamp(o.strength, o.altitude) });
            this.items.push({ kind: 'image', image, x: x0, y: y0, w: x1 - x0, h: y1 - y0, opacity: 1 });
        }

        // ---- shapes -------------------------------------------------------------------------

        // Without the detail that is too small to see, with borders still shared.
        generalised(l) {
            const detail = num(l.detail, num(this.spec.detail, 0.5));
            if (!(detail > 0) || !l.data.length || /Point/.test(l.data.type(0) || '')) return l.data;
            return N.simplify(l.data, detail * this.ground1);
        }

        shapes() {
            const at = (v, data, i) => (typeof v === 'function' ? v(data.properties(i), i) : v);
            let shaded = false;
            const hill = () => {
                if (shaded || !this.spec.hillshade) return;
                shaded = true;
                const h = this.spec.hillshade;
                this.shade(this.coarser(isRaster(h) ? h : h.raster), isRaster(h) ? true : h);
            };
            const LAND = new Set(['land', 'country', 'park', 'built', 'ice']);
            for (let k = 0; k < this.layers.length; k++) {
                const l = this.layers[k];
                if (l.raster) continue;
                if (!LAND.has(l.as)) hill();  // over the land, under water, roads and names
                const data = l.shown = this.generalised(l);
                let which = match(data, l.where);
                // Areas too small to see at this scale go, unless that is all there is.
                const small = num(l.smallest, 0.6) * this.ground1;
                if (l.fill && which.length > 1 && /Polygon/.test(data.type(which[0]) || '')) {
                    const area = data.area();
                    which = which.filter((i) => area[i] >= small * small);
                }
                l.which = which;
                const classes = l.value ? this.classesOf(l, data, which) : null;
                const size = l.size && this.sizesOf(l, data, which);
                const live = ['fill', 'stroke', 'width', 'radius', 'opacity', 'casing'].filter((p) => typeof l[p] === 'function');
                const groups = new Map();
                for (const i of which) {
                    const look = { fill: l.fill, stroke: l.stroke, width: l.width, radius: l.radius, opacity: l.opacity, casing: l.casing, casingWidth: l.casingWidth };
                    for (const p of live) look[p] = at(l[p], data, i);
                    if (l.road) this.roadLook(l, data, i, look);
                    if (classes) look[/Line/.test(data.type(i) || '') ? 'stroke' : 'fill'] = classes(i);
                    if (size) look.radius = size(i);
                    const key = JSON.stringify(look);
                    if (!groups.has(key)) groups.set(key, { look, which: [] });
                    groups.get(key).which.push(i);
                }
                l.radiusOf = size || ((i) => num(at(l.radius, data, i), 0));
                if (l.named) continue;  // drawn with its name, where there is room for both
                const list = [...groups.values()].sort((a, b) => (l.road || size ? (size ? b.look.radius - a.look.radius : a.look.width - b.look.width) : 0));
                // All casings lie beneath all roads, so that crossings are open.
                for (const g of list) if (g.look.casing) this.items.push({ kind: 'shape', layer: data, which: g.which, stroke: g.look.casing, width: g.look.width + 2 * num(g.look.casingWidth, 0.8), opacity: g.look.opacity, round: true });
                for (const g of list) this.items.push({ kind: 'shape', layer: data, which: g.which, dash: l.dash, round: !!g.look.casing, ...g.look });
                if (l.title && !classes && !size) this.legend.push({ kind: /Point/.test(data.type(which[0] || 0) || '') ? 'point' : list[0] && list[0].look.fill ? 'area' : 'line', text: l.title, dash: l.dash, ...(list.length ? list[list.length - 1].look : {}) });
            }
            hill();
        }

        // A road by its class, thinner the more ground a pixel is.
        roadLook(l, data, i, look) {
            const c = String(data.get(i, l.classes || 'highway') || '').replace(/_link$/, '');
            const share = clamp((12 / this.ground1) ** 0.4, 0.35, 2.2);
            if (typeof l.width !== 'function') look.width = Math.round((roadWidth[c] || 1.6) * share * 10) / 10;
            if (c === 'motorway' || c === 'trunk' || c === 'primary') look.stroke = this.theme.major, look.casing = this.theme.majorCasing;
            if (this.ground1 > 30 && !['motorway', 'trunk', 'primary', 'secondary', 'tertiary'].includes(c) && c) look.casing = undefined, look.stroke = this.theme.casing, look.width = 0.5;
        }

        // Values in classes: { value: 'people', ramp: 'heat', classes: 5, method: 'quantile' }
        classesOf(l, data, which) {
            const v = typeof l.value === 'function' ? Float64Array.from({ length: data.length }, (_, i) => l.value(data.properties(i), i)) : data.column(l.value);
            if (!v) throw new RangeError(`bro.geo.map: the layer has no property '${l.value}'`);
            const some = which.map((i) => v[i]).filter((x) => typeof x === 'number' && x === x).sort((a, b) => a - b);
            const count = Array.isArray(l.classes) ? l.classes.length + 1 : clamp(num(l.classes, 5), 2, 12);
            let breaks = Array.isArray(l.classes) ? l.classes : [];
            if (!Array.isArray(l.classes) && some.length) {
                for (let k = 1; k < count; k++) {
                    const q = l.method === 'equal' ? some[0] + (some[some.length - 1] - some[0]) * k / count : some[Math.min(some.length - 1, Math.floor(some.length * k / count))];
                    const b = Number(q.toPrecision(2));
                    if (!breaks.length || b > breaks[breaks.length - 1]) breaks.push(b);
                }
            }
            const n = breaks.length + 1, ramp = rampOf(l.ramp || 'heat', 0, 1);
            const color = (k) => {
                const t = n > 1 ? k / (n - 1) * (ramp.values.length - 1) : 0, a = Math.floor(t), b = Math.min(a + 1, ramp.values.length - 1);
                const c = [0, 1, 2].map((j) => Math.round(ramp.rgba[a * 4 + j] + (ramp.rgba[b * 4 + j] - ramp.rgba[a * 4 + j]) * (t - a)));
                return `#${c.map((x) => x.toString(16).padStart(2, '0')).join('')}`;
            };
            const say = l.format || ((x) => x.toLocaleString('en-US')), none = l.none || '#cfcac0';
            const text = (k) => (!k ? `under ${say(breaks[0])}` : k === n - 1 ? `${say(breaks[k - 1])} and more` : `${say(breaks[k - 1])} to ${say(breaks[k])}`);
            if (n > 1) this.legend.push({ kind: 'classes', text: l.title || String(l.value), colors: Array.from({ length: n }, (_, k) => color(k)), texts: Array.from({ length: n }, (_, k) => text(k)), none: some.length < which.length ? none : null });
            return (i) => {
                const x = v[i];
                if (typeof x !== 'number' || x !== x) return none;
                let k = 0;
                while (k < breaks.length && x >= breaks[k]) k++;
                return color(k);
            };
        }

        // Circles whose areas are as the values.
        sizesOf(l, data, which) {
            const v = data.column(l.size);
            if (!v) throw new RangeError(`bro.geo.map: the layer has no property '${l.size}'`);
            const most = which.reduce((m, i) => (v[i] > m ? v[i] : m), 0) || 1, top = num(l.most, 22);
            const radius = (x) => Math.max(1.2, Math.sqrt(Math.max(0, x === x ? x : 0) / most) * top);
            const power = 10 ** Math.floor(Math.log10(most)), big = Math.floor(most / power) * power;
            if (l.title) this.legend.push({ kind: 'sizes', text: l.title, fill: l.fill, stroke: l.stroke, sizes: [big, big / 4].map((x) => [radius(x), (l.format || ((y) => y.toLocaleString('en-US')))(x)]) });
            return (i) => Math.round(radius(v[i]) * 4) / 4;
        }

        graticule() {
            const g = this.spec.graticule, w = this.box[2] - this.box[0], span = this.ground1 * w / 111195;
            const step = typeof g === 'number' ? g : [0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30].find((s) => span / s <= 9) || 30;
            const b = this.world ? undefined : [Math.max(-180, this.bounds[0] - 40), Math.max(-90, this.bounds[1] - 30), Math.min(180, this.bounds[2] + 40), Math.min(90, this.bounds[3] + 30)];
            const lines = geo.graticule({ step, bounds: step < 1 ? this.bounds : b });
            this.items.push({ kind: 'shape', layer: lines, which: null, stroke: this.theme.grid, width: 0.5, opacity: 0.7 });
            if (this.world) return;
            // Degrees where the lines meet the frame.
            const [x0, y0, x1, y1] = this.box, digits = step < 1 ? (step < 0.1 ? 2 : 1) : 0;
            const say = (v, axis) => `${Math.abs(v).toFixed(digits)}\u00b0${v === 0 ? '' : axis ? (v > 0 ? 'N' : 'S') : v > 0 ? 'E' : 'W'}`;
            const walk = (axis, n, place, put) => {
                let was = null;
                for (let i = 0; i <= n; i++) {
                    const p = this.proj.invert(place(i));
                    if (p && was !== null && Math.abs(p[axis] - was) < 90) {
                        const low = Math.min(p[axis], was), high = Math.max(p[axis], was), k = Math.ceil(low / step - 1e-9);
                        if (k * step <= high && high > low) put(place(i), say(k * step + 0, axis));
                    }
                    was = p ? p[axis] : null;
                }
            };
            const font = this.font(8.5), color = this.theme.soft;
            this.gridTexts = [];
            walk(0, Math.floor((x1 - x0 - 40) / 2), (i) => [x0 + 20 + i * 2, y1 - 1], ([x], text) => this.gridTexts.push({ kind: 'text', text, x, y: y1 - 5, font, color, align: 'center', halo: this.theme.halo, haloWidth: 2 }));
            walk(1, Math.floor((y1 - y0 - 40) / 2), (i) => [x0 + 1, y0 + 20 + i * 2], ([, y], text) => this.gridTexts.push({ kind: 'text', text, x: x0 + 4, y: y + 3, font, color, align: 'left', halo: this.theme.halo, haloWidth: 2 }));
        }

        // ---- legend, scale bar, arrow, inset --------------------------------------------------

        furniture() {
            const s = this.spec, t = this.theme, [x0, y0, x1, y1] = this.box;
            this.placer = N.labels(this.box, 2);
            this.taken = [];
            const reserve = (b) => {
                this.taken.push(b);
                this.placer.avoid(b);
            };
            for (const g of this.gridTexts || []) {
                const w = widthOf(g.text, g.font);
                this.placer.avoid(g.align === 'center' ? [g.x - w / 2, g.y - 9, g.x + w / 2, g.y + 2] : [g.x, g.y - 9, g.x + w, g.y + 2]);
                this.over.push(g);
            }
            if (s.frame !== false && !this.world) this.over.push({ kind: 'rect', x: x0, y: y0, w: x1 - x0, h: y1 - y0, stroke: t.text, width: 0.8 });
            const gap = 12, lift = this.gridTexts ? 12 : 0;
            if (s.scaleBar !== false && !this.world) {
                const units = typeof s.scaleBar === 'string' ? s.scaleBar : 'metric';
                const bar = geo.scaleBar(this.proj, { maxWidth: 130, units });
                if (bar) {
                    const x = x0 + gap + lift * 2, y = y1 - gap - lift;
                    for (let k = 0; k < 4; k++) this.over.push({ kind: 'rect', x: x + bar.width * k / 4, y: y - 4, w: bar.width / 4, h: 4, fill: k % 2 ? t.page : t.text, stroke: t.text, width: 0.6 });
                    const font = this.font(9.5);
                    this.over.push({ kind: 'text', text: '0', x, y: y - 8, font, color: t.text, align: 'center', halo: t.halo, haloWidth: 2.5 });
                    this.over.push({ kind: 'text', text: bar.label, x: x + bar.width, y: y - 8, font, color: t.text, align: 'center', halo: t.halo, haloWidth: 2.5 });
                    reserve([x - 6, y - 20, x + bar.width + 24, y + 3]);
                }
            }
            if (s.inset) this.inset(reserve);
            if (s.north === true || (s.north !== false && !this.world && this.ground1 < 3000)) {
                const at = s.inset ? [x0 + gap + 14, y0 + gap + 26] : [x1 - gap - 14, y0 + gap + 26];
                const here = this.proj.invert(at), up = here && this.proj.project([here[0], Math.min(89.99, here[1] + this.ground1 * 20 / 111195)]);
                if (up) {
                    const a = Math.atan2(up[0] - at[0], at[1] - up[1]), c = Math.cos(a), n = Math.sin(a), turn = (x, y) => [at[0] + x * c - y * n, at[1] + x * n + y * c];
                    this.over.push({ kind: 'poly', points: [turn(0, -15), turn(5.5, 9), turn(0, 5)], fill: t.text, stroke: t.text, width: 0.8 });
                    this.over.push({ kind: 'poly', points: [turn(0, -15), turn(-5.5, 9), turn(0, 5)], fill: t.page, stroke: t.text, width: 0.8 });
                    const [lx, ly] = turn(0, -21);
                    this.over.push({ kind: 'text', text: 'N', x: lx, y: ly + 4, font: this.font(11, { weight: 700 }), color: t.text, align: 'center', halo: t.halo, haloWidth: 2.5 });
                    reserve([at[0] - 14, at[1] - 30, at[0] + 14, at[1] + 14]);
                }
            }
            if (s.legend !== false && this.legend.length) this.drawLegend(reserve, typeof s.legend === 'object' ? s.legend : {});
        }

        // The corner with the least on it.
        corner(w, h, given) {
            const [x0, y0, x1, y1] = this.box, g = 12, up = this.gridTexts ? 12 : 0;
            const spots = { topLeft: [x0 + g + up, y0 + g], topRight: [x1 - g - w, y0 + g], bottomLeft: [x0 + g + up, y1 - g - h - up], bottomRight: [x1 - g - w, y1 - g - h - up] };
            if (given) {
                if (!spots[given]) throw new RangeError(`bro.geo.map: corners are ${Object.keys(spots).join(', ')}`);
                return spots[given];
            }
            const clash = ([x, y]) => this.taken.some((b) => x < b[2] + 6 && b[0] < x + w + 6 && y < b[3] + 6 && b[1] < y + h + 6);
            const busy = (at) => {
                let sum = clash(at) ? 1000 : 0;
                for (let i = 0; i < 25; i++) {
                    const p = this.proj.invert([at[0] + w * (i % 5 + 0.5) / 5, at[1] + h * (Math.floor(i / 5) + 0.5) / 5]);
                    if (p) for (const l of this.layers) if (l.shown && l.as !== 'water' && N.at(l.shown, p).length) sum++;
                }
                for (const l of this.layers) {
                    if (!l.shown || !l.radius) continue;
                    const c = N.measure(l.shown, 'centroid');
                    for (const i of l.which.slice(0, 2000)) {
                        const q = c[i * 2] === c[i * 2] && this.proj.project([c[i * 2], c[i * 2 + 1]]);
                        if (q && q[0] > at[0] && q[0] < at[0] + w && q[1] > at[1] && q[1] < at[1] + h) sum += 3;
                    }
                }
                return sum;
            };
            return Object.values(spots).map((at) => [busy(at), at]).sort((a, b) => a[0] - b[0])[0][1];
        }

        drawLegend(reserve, o) {
            const t = this.theme, font = this.font(10.5), head = this.font(10.5, { weight: 600 }), out = [];
            let y = 10, w = 0;
            const text = (s, x, base, f) => {
                out.push({ kind: 'text', text: s, x, y: base, font: f || font, color: t.text, align: 'left' });
                w = Math.max(w, x + widthOf(s, f || font));
            };
            if (o.title) text(o.title, 10, y + 10, this.font(12, { weight: 600 })), y += 20;
            for (const e of this.legend) {
                if (e.kind === 'classes') {
                    text(e.text, 10, y + 9, head), y += 16;
                    const rows = e.colors.map((c, k) => [c, e.texts[k]]).concat(e.none ? [[e.none, 'no value']] : []);
                    for (const [c, s] of rows) {
                        out.push({ kind: 'rect', x: 10, y, w: 18, h: 11, fill: c, stroke: t.soft, width: 0.4 });
                        text(s, 34, y + 9.5), y += 15;
                    }
                    y += 4;
                } else if (e.kind === 'ramp') {
                    text(e.text, 10, y + 9, head), y += 16;
                    const n = 40, wide = 130, low = e.values[0], high = e.values[e.values.length - 1];
                    for (let k = 0; k < n; k++) {
                        const v = low + (high - low) * (k + 0.5) / n;
                        let i = 0;
                        while (i < e.values.length - 2 && v >= e.values[i + 1]) i++;
                        const u = e.values[i + 1] > e.values[i] ? (v - e.values[i]) / (e.values[i + 1] - e.values[i]) : 0;
                        const c = [0, 1, 2].map((j) => Math.round(e.rgba[i * 4 + j] + ((e.rgba[i * 4 + 4 + j] ?? e.rgba[i * 4 + j]) - e.rgba[i * 4 + j]) * u));
                        out.push({ kind: 'rect', x: 10 + wide * k / n, y, w: wide / n + 0.3, h: 9, fill: `rgb(${c.join(',')})` });
                    }
                    const say = (v) => `${Number(v.toPrecision(3)).toLocaleString('en-US')}${e.unit ? ` ${e.unit}` : ''}`;
                    text(say(low), 10, y + 20);
                    const last = say(high);
                    text(last, Math.max(10 + wide - widthOf(last, font), 20 + widthOf(say(low), font)), y + 20), y += 30;
                } else if (e.kind === 'sizes') {
                    text(e.text, 10, y + 9, head), y += 16;
                    const big = e.sizes[0][0];
                    for (const [r, s] of e.sizes) {
                        out.push({ kind: 'circle', x: 10 + big, y: y + big * 2 - r, r, fill: e.fill, stroke: e.stroke, width: 0.8 });
                        out.push({ kind: 'poly', open: true, points: [[10 + big, y + big * 2 - r * 2], [18 + big * 2, y + big * 2 - r * 2]], stroke: t.soft, width: 0.5 });
                        text(s, 22 + big * 2, y + big * 2 - r * 2 + 4);
                    }
                    y += big * 2 + 8;
                } else {
                    if (e.kind === 'area') out.push({ kind: 'rect', x: 10, y, w: 18, h: 11, fill: e.fill, stroke: e.stroke, width: Math.min(1, num(e.width, 1)) });
                    else if (e.kind === 'point') out.push({ kind: 'circle', x: 19, y: y + 5.5, r: Math.min(6, num(e.radius, 3)), fill: e.fill, stroke: e.stroke, width: num(e.width, 1) });
                    else {
                        const points = [[10, y + 5.5], [28, y + 5.5]];
                        if (e.casing) out.push({ kind: 'poly', open: true, points, stroke: e.casing, width: num(e.width, 1) + 1.6 });
                        out.push({ kind: 'poly', open: true, points, stroke: e.stroke, width: num(e.width, 1), dash: e.dash });
                    }
                    text(e.text, 34, y + 9.5), y += 17;
                }
            }
            w += 12, y += 4;
            const [x, top] = this.corner(w, y, o.at);
            this.over.push({ kind: 'rect', x, y: top, w, h: y, fill: t.page, stroke: t.soft, width: 0.5, opacity: 0.93 });
            for (const i of out) this.over.push(i.points ? { ...i, points: i.points.map(([a, b]) => [a + x, b + top]) } : { ...i, x: i.x + x, y: i.y + top });
            reserve([x, top, x + w, top + y]);
        }

        // Where on the globe this is.
        inset(reserve) {
            const o = this.spec.inset === true ? {} : this.spec.inset, t = this.theme, size = num(o.size, 110);
            const land = o.data ? geo.from(o.data) : (this.layers.find((l) => l.as === 'country' || l.as === 'land') || {}).data;
            const b = this.bounds, center = [(b[0] + b[2]) / 2, clamp((b[1] + b[3]) / 2, -60, 60)];
            const [x, y] = this.corner(size, size, o.at || 'topRight'), box = [x, y, x + size, y + size];
            const p = geo.projection('orthographic', { center, horizon: 90, box: [x + 2, y + 2, x + size - 2, y + size - 2] });
            const put = (i) => this.over.push({ proj: p, ...i });
            put({ kind: 'sphere', fill: t.water, stroke: t.soft, width: 0.8 });
            if (land) put({ kind: 'shape', layer: N.simplify(land, 40000), which: null, fill: t.land, stroke: t.edge, width: 0.4 });
            const mark = outlineOf(b), at = p.bounds(mark);
            if (at && Math.max(at[2] - at[0], at[3] - at[1]) < 7) this.over.push({ kind: 'circle', x: (at[0] + at[2]) / 2, y: (at[1] + at[3]) / 2, r: 4, stroke: t.accent, width: 1.6 });
            else put({ kind: 'shape', layer: mark, which: null, stroke: t.accent, width: 1.6 });
            reserve(box);
        }

        // ---- names ---------------------------------------------------------------------------------

        names() {
            const jobs = this.layers.filter((l) => l.shown && (l.label || l.named)).sort((a, b) => num(b.rank, 0) - num(a.rank, 0));
            for (const l of jobs) {
                const text = (i) => {
                    const v = typeof l.label === 'function' ? l.label(l.shown.properties(i), i) : l.label ? l.shown.get(i, l.label) : '';
                    return v === undefined || v === null ? '' : String(v);
                };
                const first = (i) => (typeof l.priority === 'function' ? l.priority(l.shown.properties(i), i) : typeof l.priority === 'string' ? l.shown.get(i, l.priority) : l.priority);
                const list = l.which.map((i) => ({ i, text: text(i), first: num(first(i), 0) })).filter((e) => e.text || l.named).sort((a, b) => b.first - a.first || a.i - b.i);
                const kind = l.shown.length ? l.shown.type(l.which[0] || 0) || '' : '';
                if (/Point/.test(kind)) this.pointNames(l, list);
                else if (/Line/.test(kind)) this.lineNames(l, list);
                else this.areaNames(l, list);
            }
        }

        look(l, size) {
            return { font: this.font(size, { italic: l.italic, weight: l.weight }), color: l.color || this.theme.text, halo: l.halo === undefined ? this.theme.halo : l.halo, haloWidth: num(l.haloWidth, 2.6) };
        }

        pointNames(l, list) {
            const at = N.measure(l.shown, 'centroid'), [x0, y0, x1, y1] = this.box;
            const most = list.length ? list[0].first : 0;
            for (const e of list) {
                const p = at[e.i * 2] === at[e.i * 2] && this.proj.project([at[e.i * 2], at[e.i * 2 + 1]]);
                if (!p || p[0] < x0 || p[0] > x1 || p[1] < y0 || p[1] > y1) continue;
                // The greater a place is beside the greatest, the larger its name.
                const share = most > 0 && e.first > 0 ? clamp(1 + Math.log10(e.first / most) / 3, 0, 1) : 0.4;
                const size = num(l.textSize, 9.5 + share * 5), look = this.look({ weight: share > 0.75 ? 600 : undefined, ...l }, size);
                const r = l.radiusOf(e.i) * (l.named ? 0.7 + share * 0.6 : 1), w = widthOf(e.text, look.font) + 1, h = size * this.scaleText, g = r + 3;
                const dot = () => { if (l.named) this.texts.push({ kind: 'circle', x: p[0], y: p[1], r, fill: l.fill, stroke: l.stroke, width: num(l.width, 1) }); };
                const spots = [[g, -h / 2], [g, -h], [-g - w, -h / 2], [-w / 2, -g - h], [-w / 2, g], [g, 0], [-g - w, -h], [-g - w, 0]];
                for (const [dx, dy] of spots) {
                    const x = p[0] + dx, y = p[1] + dy;
                    // Mark and name together, so that neither lies on another's.
                    const b = l.named || !l.fill ? [Math.min(x, p[0] - r), Math.min(y, p[1] - r), Math.max(x + w, p[0] + r), Math.max(y + h, p[1] + r)] : [x, y, x + w, y + h];
                    if (!this.placer.take(b)) continue;
                    dot();
                    this.texts.push({ kind: 'text', text: e.text, x, y: y + h * 0.82, align: 'left', ...look });
                    this.labels.push({ text: e.text, x: p[0], y: p[1], box: b });
                    break;
                }
            }
        }

        lineNames(l, list) {
            const size = num(l.textSize, 10.5), look = this.look(l, size);
            // Pieces of one name are one line.
            const names = new Map();
            for (const e of list) {
                if (!names.has(e.text)) names.set(e.text, []);
                names.get(e.text).push(e.i);
            }
            for (const [text, which] of names) {
                if (!text) continue;
                const runs = this.proj.runs(l.shown, which), letters = lettersOf(text), track = l.as === 'river' ? size * 0.12 : 0;
                const placed = this.placer.along(runs, letters.map((c) => widthOf(c, look.font) + track), size * this.scaleText, num(l.repeat, 0), 0.35);
                for (const p of placed) {
                    this.texts.push({ kind: 'letters', letters, at: p, size: size * this.scaleText, ...look });
                    this.labels.push({ text, x: p[0], y: p[1] });
                }
            }
        }

        areaNames(l, list) {
            const jobs = list.filter((e) => e.text).map((e) => {
                const runs = this.proj.runs(l.shown, e.i);
                let area = 0;
                for (let r = 0; r < runs.kinds.length; r++) {
                    let a = 0;
                    for (let i = runs.starts[r], j = runs.starts[r + 1] - 1; i < runs.starts[r + 1]; j = i++) a += runs.xy[j * 2] * runs.xy[i * 2 + 1] - runs.xy[i * 2] * runs.xy[j * 2 + 1];
                    area = Math.max(area, Math.abs(a) / 2);
                }
                return { ...e, runs, area };
            }).filter((e) => e.area > 60).sort((a, b) => b.first - a.first || b.area - a.area);
            const upper = l.as === 'country' || l.upper;
            for (const e of jobs) {
                const text = upper ? e.text.toUpperCase() : e.text, base = num(l.textSize, clamp(Math.sqrt(e.area) / 11, 8, 19)), two = wrapped(text);
                const tries = [], sizes = [];
                for (const k of [1, 0.85, 0.7]) {
                    const size = Math.max(7.5, base * k), look = { ...this.look({ ...l, weight: l.weight }, size) };
                    look.font = this.font(size, { italic: l.italic, weight: l.weight, family: this.theme.areaFont });
                    for (const lines of two ? [[text], two] : [[text]]) {
                        for (const loose of upper ? [0.22, 0.06] : [0.02]) {
                            const px = size * this.scaleText;
                            const rows = lines.map((s) => {
                                const letters = lettersOf(s), w = letters.map((c) => widthOf(c, look.font) + (letters.length > 1 ? px * loose : 0));
                                return { letters, w, all: w.reduce((a, b) => a + b, 0) };
                            });
                            tries.push({ rows, px, look });
                            sizes.push(Math.max(...rows.map((r) => r.all)), px * (1 + (rows.length - 1) * 1.15));
                        }
                    }
                }
                const put = this.placer.within(e.runs, sizes);
                if (!put) continue;
                const { rows, px, look } = tries[put[2]];
                rows.forEach((row, k) => {
                    let x = put[0] - row.all / 2;
                    const y = put[1] + (k - (rows.length - 1) / 2) * px * 1.15, at = [];
                    for (const w of row.w) at.push(x + w / 2, y, 0), x += w;
                    this.texts.push({ kind: 'letters', letters: row.letters, at, size: px, ...look });
                });
                this.labels.push({ text: e.text, x: put[0], y: put[1] });
            }
        }
    }

    // ---- drawn on a canvas ------------------------------------------------------------------------

    function paint(ctx, map) {
        const fillStroke = (i, path) => {
            ctx.globalAlpha = num(i.opacity, 1);
            if (i.fill) {
                ctx.fillStyle = i.fill;
                if (path) ctx.fill(path);
                else ctx.fill();
            }
            if (i.stroke && num(i.width, 1) > 0) {
                ctx.strokeStyle = i.stroke, ctx.lineWidth = num(i.width, 1);
                ctx.lineJoin = 'round', ctx.lineCap = i.round ? 'round' : 'butt';
                ctx.setLineDash(i.dash || []);
                if (path) ctx.stroke(path);
                else ctx.stroke();
            }
        };
        const write = (i, halo) => {
            ctx.globalAlpha = 1;
            ctx.font = i.font, ctx.textBaseline = 'alphabetic', ctx.lineJoin = 'round';
            ctx.setLineDash([]);
            if (halo) ctx.strokeStyle = i.halo, ctx.lineWidth = i.haloWidth * 2;
            else ctx.fillStyle = i.color;
            const put = (s, x, y) => (halo ? ctx.strokeText(s, x, y) : ctx.fillText(s, x, y));
            if (i.kind === 'text') {
                ctx.textAlign = i.align;
                put(i.text, i.x, i.y);
                return;
            }
            ctx.textAlign = 'center';
            i.letters.forEach((c, k) => {
                const a = i.at[k * 3 + 2];
                if (!a) {
                    put(c, i.at[k * 3], i.at[k * 3 + 1] + i.size * 0.35);
                    return;
                }
                ctx.save();
                ctx.translate(i.at[k * 3], i.at[k * 3 + 1]);
                ctx.rotate(a);
                put(c, 0, i.size * 0.35);
                ctx.restore();
            });
        };
        ctx.save();
        ctx.save();
        for (const i of map._items) {
            const p = i.proj || map.projection;
            if (i.kind === 'clip') {
                ctx.restore();
                ctx.save();
                if (i.box) ctx.beginPath(), ctx.rect(i.box[0], i.box[1], i.box[2] - i.box[0], i.box[3] - i.box[1]), ctx.clip();
            } else if (i.kind === 'rect') ctx.beginPath(), ctx.rect(i.x, i.y, i.w, i.h), fillStroke(i);
            else if (i.kind === 'circle') ctx.beginPath(), ctx.arc(i.x, i.y, i.r, 0, Math.PI * 2), fillStroke(i);
            else if (i.kind === 'poly') {
                ctx.beginPath();
                i.points.forEach(([x, y], k) => (k ? ctx.lineTo(x, y) : ctx.moveTo(x, y)));
                if (!i.open) ctx.closePath();
                fillStroke(i);
            } else if (i.kind === 'sphere') fillStroke(i, p.spherePath());
            else if (i.kind === 'shape') fillStroke(i, p.path(i.layer, i.which, i.radius));
            else if (i.kind === 'image') {
                ctx.globalAlpha = i.opacity;
                ctx.drawImage(pictureOf(i.image), i.x, i.y, i.w, i.h);
            } else {
                if (i.halo) write(i, true);
                write(i, false);
            }
        }
        ctx.restore();
        ctx.restore();
    }

    // ---- as SVG ------------------------------------------------------------------------------------------

    const escape = (s) => String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
    const r2 = (v) => String(Math.round(v * 100) / 100);

    function svgOf(map) {
        const out = [], defs = [];
        let clip = 0, open = false;
        const paintOf = (i) => {
            let s = i.fill ? ` fill="${escape(i.fill)}"` : ' fill="none"';
            if (i.stroke && num(i.width, 1) > 0) s += ` stroke="${escape(i.stroke)}" stroke-width="${r2(num(i.width, 1))}" stroke-linejoin="round"${i.round ? ' stroke-linecap="round"' : ''}${i.dash ? ` stroke-dasharray="${i.dash.join(' ')}"` : ''}`;
            return num(i.opacity, 1) < 1 ? `${s} opacity="${r2(i.opacity)}"` : s;
        };
        const fontOf = (font) => {
            const m = /^(italic )?(?:(\d+) )?([\d.]+)px (.*)$/.exec(font);
            return ` font-family="${escape(m[4])}" font-size="${m[3]}"${m[1] ? ' font-style="italic"' : ''}${m[2] ? ` font-weight="${m[2]}"` : ''}`;
        };
        const ink = (i) => ` fill="${escape(i.color)}"${i.halo ? ` stroke="${escape(i.halo)}" stroke-width="${r2(i.haloWidth * 2)}" stroke-linejoin="round" paint-order="stroke"` : ''}`;
        for (const i of map._items) {
            const p = i.proj || map.projection;
            if (i.kind === 'clip') {
                if (open) out.push('</g>');
                open = !!i.box;
                if (open) {
                    defs.push(`<clipPath id="frame${++clip}"><rect x="${r2(i.box[0])}" y="${r2(i.box[1])}" width="${r2(i.box[2] - i.box[0])}" height="${r2(i.box[3] - i.box[1])}"/></clipPath>`);
                    out.push(`<g clip-path="url(#frame${clip})">`);
                }
            } else if (i.kind === 'rect') out.push(`<rect x="${r2(i.x)}" y="${r2(i.y)}" width="${r2(i.w)}" height="${r2(i.h)}"${paintOf(i)}/>`);
            else if (i.kind === 'circle') out.push(`<circle cx="${r2(i.x)}" cy="${r2(i.y)}" r="${r2(i.r)}"${paintOf(i)}/>`);
            else if (i.kind === 'poly') out.push(`<path d="M${i.points.map((q) => `${r2(q[0])},${r2(q[1])}`).join('L')}${i.open ? '' : 'Z'}"${paintOf(i)}/>`);
            else if (i.kind === 'sphere') out.push(`<path d="${p.sphereSvg()}"${paintOf(i)}/>`);
            else if (i.kind === 'shape') {
                const d = p.svg(i.layer, i.which, i.radius);
                if (d) out.push(`<path d="${d}" fill-rule="nonzero"${paintOf(i)}/>`);
            } else if (i.kind === 'image') out.push(`<image x="${r2(i.x)}" y="${r2(i.y)}" width="${r2(i.w)}" height="${r2(i.h)}" preserveAspectRatio="none"${i.opacity < 1 ? ` opacity="${r2(i.opacity)}"` : ''} href="${pictureOf(i.image).toDataURL('image/png')}"/>`);
            else if (i.kind === 'text') out.push(`<text x="${r2(i.x)}" y="${r2(i.y)}" text-anchor="${i.align === 'left' ? 'start' : i.align === 'right' ? 'end' : 'middle'}"${fontOf(i.font)}${ink(i)}>${escape(i.text)}</text>`);
            else {
                // Each letter has a place of its own, and the name is still one text.
                const xs = [], ys = [], turns = [], whole = i.letters.every((c) => c.length === 1);
                i.letters.forEach((_, k) => {
                    const a = i.at[k * 3 + 2], off = i.size * 0.35;
                    xs.push(r2(i.at[k * 3] - Math.sin(a) * off)), ys.push(r2(i.at[k * 3 + 1] + Math.cos(a) * off)), turns.push(r2(a * 180 / Math.PI));
                });
                // The halo of all of them first, so that none covers the letter before it.
                const looks = [` fill="${escape(i.color)}"`];
                if (i.halo) looks.unshift(` aria-hidden="true" fill="none" stroke="${escape(i.halo)}" stroke-width="${r2(i.haloWidth * 2)}" stroke-linejoin="round"`);
                for (const look of looks) {
                    if (whole) out.push(`<text xml:space="preserve" text-anchor="middle" x="${xs.join(' ')}" y="${ys.join(' ')}" rotate="${turns.join(' ')}"${fontOf(i.font)}${look}>${escape(i.letters.join(''))}</text>`);
                    else i.letters.forEach((c, k) => out.push(`<text text-anchor="middle" transform="translate(${xs[k]},${ys[k]}) rotate(${turns[k]})"${fontOf(i.font)}${look}>${escape(c)}</text>`));
                }
            }
        }
        if (open) out.push('</g>');
        const { width: w, height: h } = map;
        return `<svg xmlns="http://www.w3.org/2000/svg" width="${w}" height="${h}" viewBox="0 0 ${w} ${h}">${defs.length ? `<defs>${defs.join('')}</defs>` : ''}${out.join('')}</svg>`;
    }

    // ---- a finished map ------------------------------------------------------------------------------------

    class GeoMap {
        constructor(spec) {
            const l = new Layout(spec);
            this.width = l.width;
            this.height = l.height;
            this.projection = l.proj;
            this.frame = l.box;
            this.labels = l.labels;
            this.metresPerPixel = l.ground1;
            Object.defineProperty(this, '_items', { value: l.items });
        }

        draw(context) {
            paint(context, this);
            return this;
        }
        /** Shown on a canvas, with as many pixels as the screen has. */
        show(canvas) {
            const k = globalThis.devicePixelRatio || 1;
            canvas.width = Math.round(this.width * k), canvas.height = Math.round(this.height * k);
            if (canvas.style) canvas.style.width = `${this.width}px`, canvas.style.height = `${this.height}px`;
            const ctx = canvas.getContext('2d');
            ctx.setTransform(k, 0, 0, k, 0, 0);
            return this.draw(ctx);
        }
        svg() { return svgOf(this); }
        pdf(options) {
            const o = typeof options === 'string' ? { path: options } : options || {}, doc = globalThis.document;
            if (!doc) throw new Error('GeoMap.pdf: a map is printed from a page, not a worker');
            const canvas = doc.createElement('canvas');
            canvas.width = this.width, canvas.height = this.height;
            canvas.style.cssText = `display:block;position:absolute;left:0;top:0;width:${this.width}px;height:${this.height}px`;
            doc.body.appendChild(canvas);
            try {
                this.draw(canvas.getContext('2d'));
                return globalThis.bro.pdf.print(canvas, { size: { width: this.width, height: this.height }, margins: 0, ...o });
            } finally {
                canvas.remove();
            }
        }
        save(path, options) {
            if (/\.svg$/i.test(path)) N.writeFile(path, this.svg());
            else if (/\.pdf$/i.test(path)) this.pdf({ ...options, path });
            else throw new TypeError(`GeoMap.save: '${path}' ends in neither .svg nor .pdf`);
        }
    }

    // ---- the whole globe, datums and tilesets --------------------------------------------------------------------

    const transform = geo.transform;
    Object.assign(geo, {
        map: (spec) => new GeoMap(spec),
        mapThemes: () => Object.keys(THEMES),
        GeoMap,
        labelPlacer: (box, padding) => N.labels(box, num(padding, 2)),
        fold: (layer) => N.fold(layer),
        buffer: (layer, distance, o) => N.globeBuffer(geo.from(layer), distance, num(o && o.steps, 16)),
        // With a { date }, the drift of continents between datums is counted.
        transform: (v, to, source, options) => {
            const o = source && typeof source === 'object' ? source : options;
            if (!o || o.date === undefined) return transform(v, to, typeof source === 'number' ? source : undefined);
            const d = o.date instanceof Date ? 1970 + o.date.getTime() / 31556952000 : o.date;
            return isLayer(v) ? N.transformAt(v, to, d) : N.transformPointAt(v, typeof source === 'number' ? source : num(o.source, 4326), to, d);
        },
        writeTileset: (layers, options) => {
            const o = options || {}, more = o.metadata ? JSON.stringify(o.metadata).slice(1, -1) : '';
            const list = (Array.isArray(layers) ? layers : [layers]).map((l) => (l.crs === 4326 ? l : N.transform(l, 4326)));
            const bytes = N.writeTiles(list, num(o.minZoom, 0), num(o.maxZoom, 14), num(o.detail, 1), num(o.most, 100000), o.name || list[0].name || '', more);
            if (o.path) N.writeFile(o.path, bytes);
            return bytes;
        },
    });
})();
