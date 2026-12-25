// bro.geo.triangulate (docs/geo-mesh-api.js) over src/geo/bind/native_geo_mesh.cpp.

(function () {
    const N = globalThis.__bro_geo, geo = globalThis.bro.geo;
    const { num } = N.kit;

    // A place inside of rings taken together (even-odd): on a level between two
    // vertices, where that is widest.
    function inside(rings) {
        const ys = [...new Set(rings.flatMap((r) => r.map((p) => p[1])))].sort((a, b) => a - b);
        let best = null, widest = 0;
        const levels = ys.slice(1).map((y, i) => ({ y: (y + ys[i]) / 2, gap: y - ys[i] })).sort((a, b) => b.gap - a.gap).slice(0, 8);
        for (const { y, gap } of levels) {
            const xs = [];
            for (const r of rings) {
                r.forEach((p, i) => {
                    const q = r[(i + 1) % r.length];
                    if ((p[1] > y) !== (q[1] > y)) xs.push(p[0] + (y - p[1]) / (q[1] - p[1]) * (q[0] - p[0]));
                });
            }
            xs.sort((a, b) => a - b);
            for (let i = 0; i + 1 < xs.length; i += 2) {
                const w = Math.min(xs[i + 1] - xs[i], gap);
                if (w > widest) widest = w, best = [(xs[i] + xs[i + 1]) / 2, y];
            }
        }
        return best;
    }

    const pair = (p) => (Array.isArray(p) || ArrayBuffer.isView(p) ? [p[0], p[1]] : [p.lon !== undefined ? p.lon : p.x, p.lat !== undefined ? p.lat : p.y]);

    class Input {
        constructor() {
            this.xy = [];
            this.edges = [];
            this.markers = [];
            this.holes = [];
            this.regions = [];
        }
        line(points, closed, marker) {
            const from = this.xy.length / 2;
            for (const p of points) this.xy.push(p[0], p[1]);
            for (let i = closed ? 0 : 1; i < points.length; i++) {
                this.edges.push(from + (i ? i - 1 : points.length - 1), from + i);
                this.markers.push(marker);
            }
        }
        // An outline and the holes in it.
        area(rings, marker) {
            for (const r of rings) this.line(r, true, marker);
            for (const h of rings.slice(1)) {
                const p = inside([h]);
                if (p) this.holes.push(...p);
            }
            const p = inside(rings);
            if (p) this.regions.push(p[0], p[1], marker, 0);
        }
    }

    // Outlines, lines and points of a layer; what is of feature f has marker f + 1.
    function fromLayer(layer, to) {
        const { xy, parts, kinds, features } = layer.arrays();
        for (let f = 0; f + 1 < features.length; f++) {
            let rings = [];
            const close = () => {
                if (rings.length) to.area(rings, f + 1);
                rings = [];
            };
            for (let p = features[f]; p < features[f + 1]; p++) {
                const points = [];
                for (let i = parts[p]; i < parts[p + 1]; i++) points.push([xy[i * 2], xy[i * 2 + 1]]);
                if (kinds[p] === 2) close();
                if (kinds[p] >= 2) rings.push(points);
                else if (kinds[p] === 1) to.line(points, false, f + 1);
                else for (const q of points) to.xy.push(q[0], q[1]);
            }
            close();
        }
    }

    function triangulate(source, options) {
        const o = options || {}, to = new Input();
        let { xy, edges, markers } = to;
        if (source instanceof N.Layer) {
            fromLayer(source, to);
        } else if (source && source.rings) {
            to.area(source.rings.map((r) => Array.from(r, pair)), 1);
        } else {
            const points = source && source.points ? source.points : source;
            if (!Array.isArray(points) && !ArrayBuffer.isView(points)) throw new TypeError('bro.geo.triangulate: a GeoLayer, { rings }, { points, edges } or an array of points is needed');
            xy = ArrayBuffer.isView(points) || typeof points[0] === 'number' ? points : new Float64Array(points.flatMap(pair));
            const e = (source && source.edges) || [];
            if (Array.isArray(e[0])) {
                edges = e.flatMap((s) => [s[0], s[1]]);
                markers = e.map((s) => num(s[2], 0));
            } else {
                edges = e;
                markers = source.markers || [];
            }
        }
        for (const h of (source && source.holes) || []) to.holes.push(...pair(h));
        for (const r of (source && source.regions) || []) to.regions.push(...pair(r.at), num(r.marker, 0), num(r.area, 0));
        const size = o.size;
        const m = N.triangulate(xy, edges, markers, to.holes, to.regions,
            [num(o.angle, 0), num(o.area, 0), num(size, 0), num(o.most, 1e6)],
            o.hull !== undefined ? !!o.hull : edges.length === 0, typeof size === 'function' ? size : undefined);
        // Its triangles as a layer, with `region`.
        Object.defineProperty(m, 'layer', {
            value: (crs) => {
                const n = m.regions.length, out = new Float64Array(n * 8), parts = new Uint32Array(n + 1), kinds = new Uint8Array(n).fill(2), features = new Uint32Array(n + 1);
                for (let t = 0; t < n; t++) {
                    for (let k = 0; k < 4; k++) {
                        const v = m.triangles[t * 3 + k % 3];
                        out[t * 8 + k * 2] = m.points[v * 2];
                        out[t * 8 + k * 2 + 1] = m.points[v * 2 + 1];
                    }
                    parts[t + 1] = (t + 1) * 4;
                    features[t + 1] = t + 1;
                }
                const l = N.build(out, null, parts, kinds, features, num(crs, source instanceof N.Layer ? source.crs : 0));
                l.setColumn('region', m.regions);
                return l;
            },
        });
        return m;
    }

    Object.assign(geo, { triangulate });
})();
