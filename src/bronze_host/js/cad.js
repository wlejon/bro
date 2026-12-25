// bro.cad (docs/cad-api.js) over the natives on `__bro_cad` (native_cad*.cpp):
// planes, outlines, what makes solids, how faces and edges are picked, what is done
// to solids, checks and files. Sketches are cad_sketch.js, the feature tree
// cad_part.js, drawings cad_drawing.js and assemblies cad_assembly.js.

(function () {
    const N = globalThis.__bro_cad;
    const Solid = N.Solid;
    const RAD = Math.PI / 180;
    const isNum = (v) => typeof v === 'number' && Number.isFinite(v);
    const num = (v, or) => (isNum(v) ? v : or);
    const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
    const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
    const add = (a, b, k) => [a[0] + b[0] * (k === undefined ? 1 : k), a[1] + b[1] * (k === undefined ? 1 : k), a[2] + b[2] * (k === undefined ? 1 : k)];
    const len = (a) => Math.sqrt(dot(a, a));
    const unit = (a) => {
        const l = len(a);
        if (!(l > 1e-12)) throw new RangeError('bro.cad: a direction has no length');
        return [a[0] / l, a[1] / l, a[2] / l];
    };
    const need = (v, what) => {
        if (!isNum(v)) throw new TypeError(`bro.cad: ${what} must be a number`);
        return v;
    };
    const positive = (v, what) => {
        if (!(need(v, what) > 0)) throw new RangeError(`bro.cad: ${what} must be above nothing`);
        return v;
    };

    // ---- directions and planes -------------------------------------------------

    const WAYS = { x: [1, 0, 0], y: [0, 1, 0], z: [0, 0, 1] };
    function direction(v) {
        if (Array.isArray(v)) return unit(v);
        const m = typeof v === 'string' && /^([+-]?)([xyz])$/i.exec(v);
        if (!m) throw new TypeError("bro.cad: a direction is [x, y, z] or '+x', '-y', 'z' and so on");
        const d = WAYS[m[2].toLowerCase()];
        return m[1] === '-' ? [-d[0], -d[1], -d[2]] : d.slice();
    }

    // { origin, x, normal } with y across them.
    function plane(v, offset) {
        let p;
        if (v === undefined || v === null || v === 'xy') p = { origin: [0, 0, 0], x: [1, 0, 0], normal: [0, 0, 1] };
        else if (v === 'xz') p = { origin: [0, 0, 0], x: [1, 0, 0], normal: [0, -1, 0] };
        else if (v === 'yz') p = { origin: [0, 0, 0], x: [0, 1, 0], normal: [1, 0, 0] };
        else if (v && typeof v === 'object' && v.normal) {
            const normal = direction(v.normal), origin = (v.origin || v.middle || v.center || [0, 0, 0]).slice();
            let x = v.x ? direction(v.x) : Math.abs(normal[2]) > 0.9 ? [1, 0, 0] : cross([0, 0, 1], normal);
            x = add(x, normal, -dot(x, normal));
            p = { origin, x: unit(x), normal };
        } else throw new TypeError("bro.cad: a plane is 'xy', 'xz', 'yz', a flat face, or { origin, normal, x }");
        if (offset) p.origin = add(p.origin, p.normal, offset);
        p.y = cross(p.normal, p.x);
        return p;
    }
    const frame = (p) => [...p.origin, ...p.x, ...p.normal];
    const onPlane = (p, u, v, w) => add(add(add(p.origin, p.x, u), p.y, v), p.normal, w || 0);

    // ---- outlines --------------------------------------------------------------

    // Pieces: { k: 0, a, b, name }, { k: 1, a, b, c, sweep, name }, { k: 2, p, name }.
    const TAU = 2 * Math.PI;
    const dist = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1]);
    const arcOf = (a, b, c, ccw, name) => {
        let s = (Math.atan2(b[1] - c[1], b[0] - c[0]) - Math.atan2(a[1] - c[1], a[0] - c[0])) % TAU;
        if (ccw && s <= 1e-12) s += TAU;
        if (!ccw && s >= -1e-12) s -= TAU;
        return { k: 1, a, b, c, sweep: s, name };
    };

    class CadOutline {
        constructor(rings) {
            this.rings = rings || [];
        }
        /** The numbers the natives read, and the names of the pieces. */
        _flat() {
            const v = [this.rings.length], names = [];
            for (const r of this.rings) {
                v.push(r.length);
                for (const s of r) {
                    names.push(s.name || '');
                    if (s.k === 2) {
                        v.push(2, s.p.length);
                        for (const p of s.p) v.push(p[0], p[1]);
                    } else {
                        v.push(s.k, s.a[0], s.a[1], s.b[0], s.b[1]);
                        if (s.k === 1) v.push(s.c[0], s.c[1], s.sweep);
                    }
                }
            }
            return [new Float64Array(v), names];
        }
        with(...others) {
            return new CadOutline(this.rings.concat(...others.map((o) => outline(o).rings)));
        }
        _map(f, flip) {
            return new CadOutline(this.rings.map((r) => r.map((s) => {
                if (s.k === 2) return { ...s, p: s.p.map(f) };
                const t = { ...s, a: f(s.a), b: f(s.b) };
                if (s.k === 1) t.c = f(s.c), t.sweep = flip ? -s.sweep : s.sweep;
                return t;
            })));
        }
        move(x, y) {
            return this._map((p) => [p[0] + x, p[1] + y]);
        }
        rotate(degrees, about) {
            const c = Math.cos(degrees * RAD), s = Math.sin(degrees * RAD), o = about || [0, 0];
            return this._map((p) => [o[0] + (p[0] - o[0]) * c - (p[1] - o[1]) * s, o[1] + (p[0] - o[0]) * s + (p[1] - o[1]) * c]);
        }
        scale(k) {
            positive(k, 'a scale');
            return this._map((p) => [p[0] * k, p[1] * k]);
        }
        mirror(axis) {
            if (axis === 'x') return this._map((p) => [p[0], -p[1]], true);
            if (axis === 'y') return this._map((p) => [-p[0], p[1]], true);
            throw new TypeError("CadOutline.mirror: 'x' or 'y', the axis that stays");
        }
        /** Named all round. */
        named(name) {
            return new CadOutline(this.rings.map((r) => r.map((s) => ({ ...s, name }))));
        }
        /** The data of an SVG path, y turned down. */
        svgPath(chord) {
            return N.svgPath(this._flat()[0], num(chord, 0.01));
        }
    }

    function outlineFrom(numbers) {
        let at = 0;
        const next = () => numbers[at++], pt = () => [next(), next()];
        const rings = [];
        for (let r = next(); r > 0; r--) {
            const ring = [];
            for (let n = next(); n > 0; n--) {
                const k = next();
                if (k === 2) {
                    const p = [];
                    for (let c = next(); c > 0; c--) p.push(pt());
                    ring.push({ k, p, name: '' });
                } else {
                    const s = { k, a: pt(), b: pt(), name: '' };
                    if (k === 1) s.c = pt(), s.sweep = next();
                    ring.push(s);
                }
            }
            rings.push(ring);
        }
        return new CadOutline(rings);
    }

    // An outline, a sketch, or a list of corners.
    function outline(v) {
        if (v instanceof CadOutline) return v;
        if (v && typeof v.outline === 'function') return v.outline();
        if (Array.isArray(v) && Array.isArray(v[0])) return polygon(v);
        throw new TypeError('bro.cad: an outline is needed: bro.cad.rect, circle, path, a sketch, or a list of [x, y]');
    }

    function polygon(points) {
        if (points.length < 3) throw new RangeError('bro.cad.polygon: three corners or more are needed');
        return new CadOutline([points.map((p, i) => ({ k: 0, a: p.slice(0, 2), b: points[(i + 1) % points.length].slice(0, 2), name: '' }))]);
    }
    function rect(w, h, options) {
        const o = options || {}, at = o.at || [0, 0], r = num(o.radius, 0);
        positive(w, 'a width');
        positive(h, 'a height');
        const x0 = o.corner ? at[0] : at[0] - w / 2, y0 = o.corner ? at[1] : at[1] - h / 2, x1 = x0 + w, y1 = y0 + h;
        if (r < 0 || 2 * r > Math.min(w, h) + 1e-9) throw new RangeError('bro.cad.rect: the radius is more than half of the smaller side');
        const line = (a, b, name) => ({ k: 0, a, b, name });
        if (!r) return new CadOutline([[line([x0, y0], [x1, y0], 'front'), line([x1, y0], [x1, y1], 'right'), line([x1, y1], [x0, y1], 'back'), line([x0, y1], [x0, y0], 'left')]]);
        const all = [
            line([x0 + r, y0], [x1 - r, y0], 'front'), arcOf([x1 - r, y0], [x1, y0 + r], [x1 - r, y0 + r], true, 'corner'),
            line([x1, y0 + r], [x1, y1 - r], 'right'), arcOf([x1, y1 - r], [x1 - r, y1], [x1 - r, y1 - r], true, 'corner'),
            line([x1 - r, y1], [x0 + r, y1], 'back'), arcOf([x0 + r, y1], [x0, y1 - r], [x0 + r, y1 - r], true, 'corner'),
            line([x0, y1 - r], [x0, y0 + r], 'left'), arcOf([x0, y0 + r], [x0 + r, y0], [x0 + r, y0 + r], true, 'corner'),
        ];
        return new CadOutline([all.filter((s) => s.k === 1 || dist(s.a, s.b) > 1e-9)]);
    }
    function circle(r, options) {
        positive(r, 'a radius');
        const c = (options && options.at) || [0, 0], a = [c[0] + r, c[1]];
        return new CadOutline([[{ k: 1, a, b: a, c: c.slice(), sweep: TAU, name: '' }]]);
    }
    function regular(sides, across, options) {
        const o = options || {}, n = Math.round(sides), at = o.at || [0, 0];
        if (!(n >= 3)) throw new RangeError('bro.cad.regular: three sides or more');
        const r = positive(across, 'the size') / 2 / (o.corners ? 1 : Math.cos(Math.PI / n));
        return polygon(Array.from({ length: n }, (_, i) => {
            const a = ((i + 0.5) / n) * TAU + num(o.angle, 0) * RAD;
            return [at[0] + r * Math.cos(a), at[1] + r * Math.sin(a)];
        }));
    }
    // `length` between the middles of its round ends.
    function slot(length, r, options) {
        const o = options || {}, h = positive(length, 'a length') / 2;
        positive(r, 'a radius');
        const s = new CadOutline([[
            { k: 0, a: [-h, -r], b: [h, -r], name: 'front' }, arcOf([h, -r], [h, r], [h, 0], true, 'right'),
            { k: 0, a: [h, r], b: [-h, r], name: 'back' }, arcOf([-h, r], [-h, -r], [-h, 0], true, 'left'),
        ]]).rotate(num(o.angle, 0));
        return o.at ? s.move(o.at[0], o.at[1]) : s;
    }

    class CadPath {
        constructor(start) {
            this.pieces = [];
            this.first = start.slice(0, 2);
            this.at = this.first;
        }
        _to(p, by) {
            const q = by ? [this.at[0] + p[0], this.at[1] + p[1]] : [p[0], p[1]];
            if (!isNum(q[0]) || !isNum(q[1])) throw new TypeError('CadPath: a place is [x, y]');
            return q;
        }
        line(to, name) {
            const b = this._to(to);
            if (dist(b, this.at) > 1e-9) this.pieces.push({ k: 0, a: this.at, b, name: name || '' });
            this.at = b;
            return this;
        }
        by(d, name) {
            return this.line(this._to(d, true), name);
        }
        // { center, clockwise }, { radius, clockwise, large } or { through }.
        arc(to, how, name) {
            const a = this.at, b = this._to(to), o = how || {};
            let c, ccw = !o.clockwise;
            if (o.center) c = o.center.slice(0, 2);
            else if (o.through) {
                const m = o.through, d = 2 * (a[0] * (m[1] - b[1]) + m[0] * (b[1] - a[1]) + b[0] * (a[1] - m[1]));
                if (Math.abs(d) < 1e-12) throw new RangeError('CadPath.arc: the three points are in a line');
                const s = (p) => p[0] * p[0] + p[1] * p[1];
                c = [(s(a) * (m[1] - b[1]) + s(m) * (b[1] - a[1]) + s(b) * (a[1] - m[1])) / d, (s(a) * (b[0] - m[0]) + s(m) * (a[0] - b[0]) + s(b) * (m[0] - a[0])) / d];
                ccw = d > 0;
            } else {
                const r = positive(o.radius, "an arc's radius"), l = dist(a, b) / 2;
                if (l > r * (1 + 1e-9) || l < 1e-9) throw new RangeError(`CadPath.arc: a radius of ${r} does not reach`);
                const h = Math.sqrt(Math.max(r * r - l * l, 0)) * (ccw !== !!o.large ? 1 : -1);
                c = [(a[0] + b[0]) / 2 - ((b[1] - a[1]) / (2 * l)) * h, (a[1] + b[1]) / 2 + ((b[0] - a[0]) / (2 * l)) * h];
            }
            if (Math.abs(dist(a, c) - dist(b, c)) > 1e-6) throw new RangeError("CadPath.arc: the centre is not as far from both ends");
            this.pieces.push(arcOf(a, b, c, ccw, name || ''));
            this.at = b;
            return this;
        }
        // On from the last piece without a corner.
        tangent(to, name) {
            const last = this.pieces[this.pieces.length - 1];
            if (!last || last.k === 2) throw new Error('CadPath.tangent: a line or an arc must come before');
            const a = this.at, b = this._to(to);
            let d = last.k === 0 ? [last.b[0] - last.a[0], last.b[1] - last.a[1]] : [-(a[1] - last.c[1]), a[0] - last.c[0]];
            if (last.k === 1 && last.sweep < 0) d = [-d[0], -d[1]];
            const n = [-d[1], d[0]], w = [b[0] - a[0], b[1] - a[1]], k = 2 * (w[0] * n[0] + w[1] * n[1]);
            if (Math.abs(k) < 1e-12) return this.line(to, name);
            const t = (w[0] * w[0] + w[1] * w[1]) / k;
            return this.arc(to, { center: [a[0] + n[0] * t, a[1] + n[1] * t], clockwise: t < 0 }, name);
        }
        spline(points, name) {
            const p = [this.at, ...points.map((q) => this._to(q))];
            this.pieces.push({ k: 2, p, name: name || '' });
            this.at = p[p.length - 1];
            return this;
        }
        close(name) {
            if (dist(this.at, this.first) > 1e-9) this.line(this.first, name);
            if (!this.pieces.length) throw new Error('CadPath.close: there is nothing to close');
            return new CadOutline([this.pieces]);
        }
    }

    // ---- making solids ---------------------------------------------------------

    const named = (s, name) => (name ? N.tagged(s, name) : s);

    function extrude(shape, depth, options) {
        const o = { ...(typeof depth === 'object' ? depth : { depth }), ...(options || {}) };
        const [v, names] = outline(shape)._flat(), p = plane(o.plane || (shape && shape.plane), o.offset);
        let from = num(o.from, 0), to = num(o.to, num(o.depth, NaN));
        if (o.both) from = -to / 2, to = to / 2;
        need(to, 'the depth');
        let s = N.extrude(v, names, frame(p), from, to);
        if (o.draft) s = s.draft((f) => f.tags.some((t) => t.startsWith(':side')), { angle: o.draft, plane: { origin: onPlane(p, 0, 0, from), normal: p.normal } });
        return named(s, o.name);
    }

    function revolve(shape, options) {
        const o = options || {}, axis = o.axis || 'y';
        const a = axis === 'x' ? [0, 0, 1, 0] : axis === 'y' ? [0, 0, 0, 1] : Array.isArray(axis) ? [axis[0][0], axis[0][1], axis[1][0] - axis[0][0], axis[1][1] - axis[0][1]] : null;
        if (!a) throw new TypeError("bro.cad.revolve: the axis is 'x', 'y' or two points of the outline's plane");
        const [v, names] = outline(shape)._flat(), from = num(o.from, 0) * RAD;
        return named(N.revolve(v, names, frame(plane(o.plane || (shape && shape.plane), o.offset)), a, from, from + num(o.angle, 360) * RAD), o.name);
    }

    // A path in space: points, with straight legs whose corners may be rounded.
    function legsOf(path, bend, closed) {
        const p = path.map((q) => {
            if (!Array.isArray(q) || q.length !== 3) throw new TypeError('bro.cad.sweep: a path is a list of [x, y, z]');
            return q;
        });
        const out = [], n = p.length;
        const corner = (i) => {
            const a = p[(i + n - 1) % n], b = p[i], c = p[(i + 1) % n], u = unit(sub(b, a)), w = unit(sub(c, b)), k = cross(u, w), s = len(k);
            if (!bend || s < 1e-9) return null;
            const turn = Math.atan2(s, dot(u, w)), cut = bend * Math.tan(turn / 2), axis = unit(k), start = add(b, u, -cut);
            return { cut, start, end: add(b, w, cut), axis, center: add(start, cross(axis, u), bend), turn };
        };
        const corners = p.map((_, i) => (closed || (i > 0 && i < n - 1) ? corner(i) : null));
        let at = closed && corners[0] ? corners[0].end : p[0];
        for (let i = 1; i < n + (closed ? 1 : 0); i++) {
            const c = corners[i % n], to = c ? c.start : p[i % n];
            if (dot(sub(to, at), sub(p[i % n], p[i - 1])) < -1e-9) throw new RangeError('bro.cad.sweep: the bends take more than the path has between two corners');
            if (len(sub(to, at)) > 1e-9) out.push(0, ...at, ...to);
            if (c) out.push(1, ...c.start, ...c.center, ...c.axis, c.turn);
            at = c ? c.end : to;
        }
        return out;
    }
    function sweep(shape, path, options) {
        const o = options || {}, [v, names] = outline(shape)._flat();
        if (!Array.isArray(path) || path.length < 2) throw new TypeError('bro.cad.sweep: a path has two points or more');
        let start = path[0], way = sub(path[1], path[0]);
        if (o.spline) {
            const f = frame(o.plane ? plane(o.plane) : plane({ origin: start, normal: way, x: o.x }));
            return named(N.sweepSpline(v, names, f, new Float64Array(path.flat())), o.name);
        }
        const legs = legsOf(path, num(o.bend, 0), !!o.closed);
        if (o.closed) start = legs.slice(1, 4);
        return named(N.sweep(v, names, frame(plane({ origin: start, normal: way, x: o.x })), new Float64Array(legs)), o.name);
    }

    function loft(sections, options) {
        const o = options || {}, flat = sections.map((s) => outline(s.outline)._flat());
        const s = N.loft(flat.map((f) => f[0]), flat.map((f) => f[1]), sections.map((q) => frame(plane(q.plane || (q.outline && q.outline.plane), q.offset))), !!o.ruled);
        return named(s, o.name);
    }

    // A sheet's flat parts and bends as one solid. A line named '|bend' is where a
    // flat part and that bend go on into each other.
    function foldSheet(thickness, flats, bends, options) {
        const part = (q) => [...outline(q.outline)._flat(), frame(plane(q.plane)), q.name || ''];
        const s = N.fold(positive(thickness, 'the thickness'), flats.map(part), (bends || []).map((b) => [...part(b), [positive(b.radius, 'the inner radius'), need(b.angle, 'the angle') * RAD, positive(b.length, 'the length of a bend')]]));
        return named(s, options && options.name);
    }

    function box(w, d, h, options) {
        const o = options || {}, at = o.at || [0, 0, 0];
        positive(w, 'a width'), positive(d, 'a depth'), positive(h, 'a height');
        const lo = o.centered === false ? at : [at[0] - w / 2, at[1] - d / 2, o.centered === true ? at[2] - h / 2 : at[2]];
        return named(N.box([lo[0], lo[1], lo[2], lo[0] + w, lo[1] + d, lo[2] + h]), o.name);
    }
    function standing(o) {
        return plane({ origin: o.at || [0, 0, 0], normal: o.axis || 'z' });
    }
    function cylinder(r, h, options) {
        const o = options || {};
        return named(N.extrude(...circle(r)._flat(), frame(standing(o)), o.centered ? -h / 2 : 0, o.centered ? h / 2 : positive(h, 'a height')), o.name);
    }
    // Turned about the axis, from an outline of [distance from it, height].
    function turnedSolid(shape, o) {
        const p = standing(o), up = { origin: p.origin, x: p.x, normal: [-p.y[0], -p.y[1], -p.y[2]] };
        return named(N.revolve(...outline(shape)._flat(), frame(up), [0, 0, 0, 1], 0, TAU), o.name);
    }
    function cone(r0, r1, h, options) {
        if (!(r0 >= 0 && r1 >= 0 && r0 + r1 > 0)) throw new RangeError('bro.cad.cone: the radii cannot both be nothing');
        const p = new CadPath([0, 0]).line([r0, 0], 'bottom').line([r1, positive(h, 'a height')], 'cone').line([0, h], 'top');
        return turnedSolid(p.close(), options || {});
    }
    function sphere(r, options) {
        const o = options || {};
        return named(N.ball([...(o.at || [0, 0, 0]), positive(r, 'a radius')]), o.name);
    }
    function torus(major, minor, options) {
        if (!(major > minor)) throw new RangeError('bro.cad.torus: the ring must be wider than its tube');
        return turnedSolid(circle(minor, { at: [major, 0] }), options || {});
    }

    // ---- picking faces and edges -----------------------------------------------

    const cache = new WeakMap();
    function known(s) {
        let c = cache.get(s);
        if (!c) cache.set(s, c = { faces: s._faces(), edges: s._edges() });
        return c;
    }
    // 'boss:top' is in 'boss:top' and 'boss:top:inside', 'top' in all of them.
    const tagged = (tags, want) => tags.some((t) => `:${t}:`.replace(/::+/g, ':').includes(`:${want}:`));
    const along = (d, want) => Math.abs(dot(d, want)) > 1 - 1e-6;

    function extreme(list, at, k) {
        const best = list.reduce((m, f) => Math.max(m, k * at(f)), -Infinity);
        return list.filter((f) => k * at(f) > best - 1e-5);
    }
    const near = (list, p, at) => (list.length ? [list.reduce((b, f) => (len(sub(at(f), p)) < len(sub(at(b), p)) ? f : b))] : []);

    // What all picks have: furthest along a direction, and ways to say "that one".
    function narrowed(list, q, at, size) {
        if (q.radius !== undefined) list = list.filter((f) => f.radius !== undefined && Math.abs(f.radius - q.radius) < 1e-5);
        if (q.type) list = list.filter((f) => f.type === q.type);
        if (q.where) list = list.filter(q.where);
        if (q.max !== undefined) list = extreme(list, ((d) => (f) => dot(at(f), d))(direction(q.max)), 1);
        if (q.min !== undefined) list = extreme(list, ((d) => (f) => dot(at(f), d))(direction(q.min)), -1);
        if (q.near) list = near(list, q.near, at);
        if (q.largest) list = extreme(list, size, 1);
        if (q.smallest) list = extreme(list, size, -1);
        return list;
    }

    function pickFaces(s, q) {
        const all = known(s).faces;
        if (q === undefined || q === 'all') return all;
        if (typeof q === 'number') return all[q] ? [all[q]] : [];
        if (typeof q === 'function') return all.filter(q);
        if (Array.isArray(q)) return [...new Set(q.flatMap((k) => pickFaces(s, k)))];
        if (typeof q === 'string') {
            const m = /^([<>])([+-]?[xyz])$/i.exec(q);
            if (m) return pickFaces(s, m[1] === '>' ? { normal: m[2], max: m[2] } : { normal: direction(m[2]).map((v) => -v), min: m[2] });
            return all.filter((f) => tagged(f.tags, q));
        }
        if (!q || typeof q !== 'object') throw new TypeError('bro.cad: a pick of faces is a tag, a number, a function or { tag, normal, type, max, largest, ... }');
        if (isNum(q.id) && q.tags) return all[q.id] ? [all[q.id]] : [];
        let r = all;
        if (q.tag !== undefined) r = r.filter((f) => tagged(f.tags, q.tag));
        if (q.normal !== undefined) r = ((d) => r.filter((f) => f.type === 'plane' && dot(f.normal, d) > 1 - 1e-6))(direction(q.normal));
        if (q.axis !== undefined) r = ((d) => r.filter((f) => f.axis && along(f.axis, d)))(direction(q.axis));
        if (q.inward !== undefined) r = r.filter((f) => f.inward === q.inward);
        return narrowed(r, q, (f) => f.center, (f) => f.area);
    }

    function pickEdges(s, q) {
        const { faces, edges } = known(s), sharp = edges.filter((e) => !e.smooth);
        if (q === undefined || q === 'all') return sharp;
        if (typeof q === 'number') return edges[q] ? [edges[q]] : [];
        if (typeof q === 'function') return sharp.filter(q);
        if (Array.isArray(q)) return [...new Set(q.flatMap((k) => pickEdges(s, k)))];
        if (typeof q === 'string') {
            const m = /^([|<>])([+-]?[xyz])$/i.exec(q);
            if (m) return pickEdges(s, m[1] === '|' ? { direction: m[2] } : m[1] === '>' ? { max: m[2] } : { min: m[2] });
            return pickEdges(s, { of: q });
        }
        if (!q || typeof q !== 'object') throw new TypeError('bro.cad: a pick of edges is a tag, a number, a function or { of, between, direction, max, ... }');
        if (isNum(q.id) && q.faces) return edges[q.id] ? [edges[q.id]] : [];
        let r = q.smooth ? edges : sharp;
        const ids = (p) => new Set(pickFaces(s, p).map((f) => f.id));
        if (q.of !== undefined) r = ((f) => r.filter((e) => f.has(e.faces[0]) || f.has(e.faces[1])))(ids(q.of));
        if (q.between) r = ((a, b) => r.filter((e) => (a.has(e.faces[0]) && b.has(e.faces[1])) || (a.has(e.faces[1]) && b.has(e.faces[0]))))(ids(q.between[0]), ids(q.between[1]));
        if (q.direction !== undefined) r = ((d) => r.filter((e) => e.type === 'line' && along(e.direction, d)))(direction(q.direction));
        if (q.convex !== undefined) r = r.filter((e) => e.convex === q.convex);
        if (q.closed !== undefined) r = r.filter((e) => e.closed === q.closed);
        // Furthest with both ends, not with one alone.
        const { max, min, ...rest } = q;
        r = narrowed(r, { type: q.type, radius: q.radius, where: q.where }, (e) => e.mid, (e) => e.length);
        for (const [way, sign] of [[max, 1], [min, -1]]) {
            if (way === undefined) continue;
            const d = direction(way);
            r = extreme(r, (e) => (e.closed ? sign * dot(e.center || e.mid, d) : Math.min(sign * dot(e.start, d), sign * dot(e.end, d))), 1);
        }
        return narrowed(r, rest, (e) => e.mid, (e) => e.length);
    }

    const said = (q) => {
        try {
            return typeof q === 'function' ? 'the function given' : JSON.stringify(q);
        } catch {
            return 'the pick';
        }
    };
    function someOf(s, q, pick, what) {
        const r = pick(s, q);
        if (!r.length) {
            const tags = [...new Set(known(s).faces.flatMap((f) => f.tags))].slice(0, 24).join(', ');
            throw new Error(`bro.cad: no ${what} is picked by ${said(q)}; the faces are tagged ${tags || 'nothing'}`);
        }
        return r;
    }
    function oneOf(s, q, pick, what) {
        const r = someOf(s, q, pick, what);
        if (r.length > 1) throw new Error(`bro.cad: ${r.length} ${what}s are picked by ${said(q)}, and one is needed: say more, such as { largest: true } or { max: 'z' }`);
        return r[0];
    }
    const ids = (list) => list.map((f) => f.id);

    // ---- what is done to solids ------------------------------------------------

    const method = (name, value) => Object.defineProperty(Solid.prototype, name, { value, writable: true, configurable: true });
    const solidOf = (v) => {
        if (v instanceof Solid) return v;
        if (v && v.solid instanceof Solid) return v.solid;
        throw new TypeError('bro.cad: a solid is needed');
    };

    method('faces', function (q) { return pickFaces(this, q).slice(); });
    method('edges', function (q) { return pickEdges(this, q).slice(); });
    method('face', function (q) { return oneOf(this, q, pickFaces, 'face'); });
    method('edge', function (q) { return oneOf(this, q, pickEdges, 'edge'); });
    method('tag', function (name) { return N.tagged(this, String(name)); });

    const joined = (op) => function (...others) {
        const list = others.flat().map(solidOf);
        if (!list.length) return this;
        const other = op !== 2 && list.length > 1 ? N.unite(list) : list[0];
        let s = N.combine(this, other, op);
        if (op === 2) for (const k of list.slice(1)) s = N.combine(s, k, op);
        return s;
    };
    method('add', joined(0));
    method('subtract', joined(1));
    method('intersect', joined(2));

    const moved = (s, x, y, z, t) => N.moved(s, new Float64Array([...x, ...y, ...z, ...t]));
    method('move', function (x, y, z) {
        const t = Array.isArray(x) ? x : [num(x, 0), num(y, 0), num(z, 0)];
        return moved(this, WAYS.x, WAYS.y, WAYS.z, t);
    });
    // The turn of a vector about a direction of length one.
    const turn = (v, k, a) => {
        const c = Math.cos(a), s = Math.sin(a);
        return add(add([v[0] * c, v[1] * c, v[2] * c], cross(k, v), s), k, dot(k, v) * (1 - c));
    };
    method('rotate', function (axis, degrees, about) {
        const k = direction(axis), a = need(degrees, 'an angle') * RAD, o = about || [0, 0, 0];
        return moved(this, turn(WAYS.x, k, a), turn(WAYS.y, k, a), turn(WAYS.z, k, a), sub(o, turn(o, k, a)));
    });
    method('scale', function (k) {
        positive(k, 'a scale');
        return moved(this, [k, 0, 0], [0, k, 0], [0, 0, k], [0, 0, 0]);
    });
    method('mirror', function (across, options) {
        const p = typeof across === 'string' && !WAYS[across.replace(/^[+-]/, '')] ? plane(across) : typeof across === 'string' ? { origin: [0, 0, 0], normal: direction(across) } : plane(across);
        const n = p.normal, ref = (v) => add(v, n, -2 * dot(v, n));
        const m = moved(this, ref(WAYS.x), ref(WAYS.y), ref(WAYS.z), [0, 1, 2].map((i) => 2 * dot(p.origin, n) * n[i]));
        return options && options.keep ? this.add(m) : m;
    });

    function blended(s, q, round, a, b, o) {
        return N.blend(s, ids(someOf(s, q, pickEdges, 'edge')), round, a, b, !(o && o.chain === false));
    }
    method('fillet', function (q, r, options) {
        return blended(this, q, true, positive(r, 'a radius'), 0, options);
    });
    method('chamfer', function (q, d, options) {
        const w = Array.isArray(d) ? d : [d, d];
        return blended(this, q, false, positive(w[0], "a chamfer's width"), positive(w[1], "a chamfer's width"), options);
    });
    method('shell', function (thickness, options) {
        const o = options || {}, t = new Float64Array(known(this).faces.length).fill(positive(thickness, 'the thickness'));
        for (const [q, d] of o.faces || []) for (const f of someOf(this, q, pickFaces, 'face')) t[f.id] = d;
        return N.shell(this, t, o.open === undefined ? [] : ids(someOf(this, o.open, pickFaces, 'face')), !!o.outward);
    });
    method('offsetFaces', function (q, d) {
        const t = new Float64Array(known(this).faces.length);
        for (const f of someOf(this, q, pickFaces, 'face')) t[f.id] = need(d, 'the distance');
        return N.offset(this, t);
    });
    method('draft', function (q, options) {
        const o = options || {}, p = plane(o.plane), pull = o.pull ? direction(o.pull) : p.normal;
        return N.draft(this, ids(someOf(this, q, pickFaces, 'face')), [...p.origin, ...pull], need(o.angle, "the draft's angle"));
    });
    method('split', function (at) {
        const p = plane(at), n = p.normal, back = N.cut(this, [...p.origin, ...n]), front = N.cut(this, [...p.origin, -n[0], -n[1], -n[2]]);
        return [front && front.solid, back && back.solid];
    });
    method('section', function (at) {
        const p = plane(at), c = N.cut(this, [...p.origin, ...p.normal]);
        if (!c) return { solid: null, outlines: [] };
        return { solid: c.solid, faces: Array.from(c.faces), outlines: Array.from(c.faces, (f) => outlineOn(c.solid, f, p)) };
    });
    method('lumps', function () { return N.lumps(this); });

    // A face's border, in the coordinates of a plane that it is in.
    function outlineOn(s, face, p) {
        const o = N.outline(s, face), f = Array.from(o.frame), from = plane({ origin: f.slice(0, 3), x: f.slice(3, 6), normal: f.slice(6, 9) });
        const flip = dot(from.normal, p.normal) < 0;
        const r = outlineFrom(o.outline)._map((q) => {
            const w = sub(onPlane(from, q[0], q[1]), p.origin);
            return [dot(w, p.x), dot(w, p.y)];
        }, flip);
        r.plane = p;
        return r;
    }
    method('outline', function (q) {
        const f = oneOf(this, q, pickFaces, 'face');
        if (f.type !== 'plane') throw new TypeError(`CadSolid.outline: the face is a ${f.type}; a flat one is needed`);
        return outlineOn(this, f.id, plane(f));
    });

    // Copies side by side or round an axis, united with `this` or cut from it.
    function spread(s, tool, places, cut) {
        const all = places.map((f) => f(tool));
        return cut ? s.subtract(...all) : s ? s.add(...all) : N.unite(all);
    }
    const steps = (count) => {
        const n = Math.round(count);
        if (!(n >= 1 && n <= 2000)) throw new RangeError('bro.cad: a pattern has 1 to 2000 copies');
        return Array.from({ length: n }, (_, i) => i);
    };
    function linear(o) {
        const a = o.step, b = o.step2 || [0, 0, 0];
        return steps(num(o.count2, 1)).flatMap((j) => steps(o.count).map((i) => (s) => s.move([0, 1, 2].map((k) => a[k] * i + b[k] * j))));
    }
    function circular(o) {
        const full = num(o.angle, 360), n = steps(o.count).length, each = Math.abs(full) >= 360 ? full / n : full / Math.max(n - 1, 1);
        return steps(n).map((i) => (s) => (i ? s.rotate(o.axis || 'z', each * i, o.about) : s));
    }
    const pattern = (places) => function (options) {
        const o = options || {}, p = places(o);
        if (o.cut || o.of) return spread(this, solidOf(o.cut || o.of), p, !!o.cut);
        return spread(null, this, p, false);
    };
    method('linearPattern', pattern(linear));
    method('circularPattern', pattern(circular));

    // ---- holes and threads -----------------------------------------------------

    // ISO metric threads, coarse: the pitch by the diameter; and clearance holes (medium).
    const COARSE = { 1.6: 0.35, 2: 0.4, 2.5: 0.45, 3: 0.5, 4: 0.7, 5: 0.8, 6: 1, 8: 1.25, 10: 1.5, 12: 1.75, 14: 2, 16: 2, 18: 2.5, 20: 2.5, 22: 2.5, 24: 3, 27: 3, 30: 3.5 };
    const CLEAR = { 1.6: 1.8, 2: 2.4, 2.5: 2.9, 3: 3.4, 4: 4.5, 5: 5.5, 6: 6.6, 8: 9, 10: 11, 12: 13.5, 14: 15.5, 16: 17.5, 18: 20, 20: 22, 22: 24, 24: 26, 27: 30, 30: 33 };
    // Cap screws: the head's diameter (and height, which is the thread's).
    const HEAD = { 1.6: 3, 2: 3.8, 2.5: 4.5, 3: 5.5, 4: 7, 5: 8.5, 6: 10, 8: 13, 10: 16, 12: 18, 14: 21, 16: 24, 20: 30, 24: 36, 30: 45 };

    function threadSize(v) {
        if (v && typeof v === 'object') return { name: v.name || `${v.diameter}x${v.pitch}`, d: positive(v.diameter, "a thread's diameter"), p: positive(v.pitch, 'a pitch') };
        const m = /^M(\d+(?:\.\d+)?)(?:x(\d+(?:\.\d+)?))?$/i.exec(String(v));
        const p = m && (m[2] ? Number(m[2]) : COARSE[Number(m[1])]);
        if (!p) throw new RangeError(`bro.cad: '${v}' is not a thread that is known: 'M6', 'M10x1' or { diameter, pitch }`);
        return { name: String(v).toUpperCase().replace('X', 'x'), d: Number(m[1]), p };
    }
    const H = 0.541266; // the depth of a metric thread, of its pitch

    // Puts a thread on a solid: cut for real, or said for drawings and the workshop.
    function withThread(s, t, at, axis, length, o, inside) {
        const major = t.d / 2, minor = major - H * t.p, left = !!o.left;
        if (o.real) {
            const cut = inside ? [minor, major, t.p, length, t.p / 4, t.p / 8] : [major, minor, t.p, length, t.p / 8, t.p / 4];
            const tool = N.threadCut([...at, ...plane({ normal: axis }).x, ...axis], [...cut, left ? 1 : 0, o.openStart === false ? 0 : 1, o.openEnd ? 1 : 0]);
            s = N.combine(s, named(tool, o.name || 'thread'), 1);
        }
        return N.withThread(s, t.name + (left ? ' LH' : ''), [...at, ...axis, t.d, 2 * minor, t.p, length, inside ? 1 : 0, left ? 1 : 0]);
    }

    method('thread', function (q, options) {
        const o = options || {}, f = oneOf(this, q, pickFaces, 'face'), t = threadSize(o.size);
        if (f.type !== 'cylinder') throw new TypeError(`CadSolid.thread: the face is a ${f.type}; a cylinder is needed`);
        const want = f.inward ? t.d / 2 - H * t.p : t.d / 2;
        if (Math.abs(f.radius - want) > 0.15 * t.p) throw new RangeError(`CadSolid.thread: ${t.name} needs a radius of ${want.toFixed(3)}, and the face has ${f.radius.toFixed(3)}`);
        // Its ends, and from which of them.
        const way = o.from ? direction(o.from).map((v) => -v) : f.axis, axis = dot(way, f.axis) < 0 ? f.axis.map((v) => -v) : f.axis;
        let lo = Infinity, hi = -Infinity;
        for (const e of known(this).edges) {
            if (!e.faces.includes(f.id)) continue;
            for (const p of [e.start, e.end, e.mid]) {
                const h = dot(sub(p, f.origin), axis);
                lo = Math.min(lo, h);
                hi = Math.max(hi, h);
            }
        }
        const length = Math.min(num(o.length, hi - lo), hi - lo);
        return withThread(this, t, add(f.origin, axis, lo), axis, length, o, f.inward);
    });

    method('hole', function (options) {
        const o = options || {};
        const p = o.on !== undefined && typeof o.on === 'object' && o.on !== null && o.on.origin && !o.on.tags ? plane(o.on)
            : plane(oneOf(this, o.on === undefined ? { normal: '+z', max: 'z' } : o.on, pickFaces, 'face'));
        const places = !o.at ? [[0, 0]] : Array.isArray(o.at[0]) ? o.at : [o.at];
        const t = o.thread ? threadSize(o.thread) : null, screw = o.clears ? threadSize(o.clears) : null;
        const d = num(o.diameter, t ? t.d - 2 * H * t.p : screw ? CLEAR[screw.d] || screw.d * 1.1 : NaN);
        const r = positive(d, "a hole's diameter") / 2;
        const box = this.bounds, reach = len(sub(box.max, box.min)) + len(sub(box.min, p.origin)) + 1;
        const through = o.depth === undefined, depth = through ? reach : positive(o.depth, "a hole's depth");
        const up = Math.max(1, r); // above the face
        const pieces = new CadPath([0, up]);
        const cb = o.counterbore === true && screw ? { diameter: (HEAD[screw.d] || screw.d * 1.5) + 1, depth: screw.d } : o.counterbore;
        const cs = o.countersink === true && screw ? { diameter: 2.2 * screw.d } : o.countersink;
        // Down the outside, seen as [distance from the axis, height].
        const down = [];
        if (cb) down.push([cb.diameter / 2, up], [cb.diameter / 2, -cb.depth, 'counterbore'], [r, -cb.depth, 'seat']);
        else if (cs) {
            const half = Math.tan((num(cs.angle, 90) / 2) * RAD), w = cs.diameter / 2;
            down.push([w + up * half, up], [r, -(w - r) / half, 'countersink']);
        } else down.push([r, up]);
        down.push([r, -depth, 'wall']);
        const tip = through || o.flat ? 0 : r / Math.tan((num(o.tip, 118) / 2) * RAD);
        down.push([0, -depth - tip, tip ? 'tip' : 'floor']);
        for (const [x, y, name] of down) pieces.line([x, y], name);
        // Names go with the piece that leads to the point.
        const shape = pieces.close();
        let s = this;
        const tools = places.map((q) => {
            const at = onPlane(p, q[0], q[1]);
            return N.tagged(N.revolve(...shape._flat(), [...at, ...p.x, -p.y[0], -p.y[1], -p.y[2]], [0, 0, 0, 1], 0, TAU), '');
        });
        const tool = tools.length > 1 ? N.unite(tools) : tools[0];
        s = N.combine(s, named(tool, o.name), 1);
        if (t)
            for (const q of places) {
                const seat = cb ? cb.depth : 0, whole = through ? throughLength(this, p, q, r) : depth;
                const run = Math.min(num(o.threadDepth, whole - seat), whole - seat);
                s = withThread(s, t, onPlane(p, q[0], q[1], -seat), p.normal.map((v) => -v), run, { ...o, openEnd: run >= whole - seat - 1e-9 && through }, true);
            }
        return s;
    });
    // How deep the solid is under a place of a plane, by what a pin through it shares.
    function throughLength(s, p, q, r) {
        const at = onPlane(p, q[0], q[1]), b = s.bounds, reach = len(sub(b.max, b.min)) + len(sub(b.min, p.origin)) + 1;
        const pin = N.extrude(...circle(r * 0.5)._flat(), [...at, ...p.x, ...p.normal], -reach, 0);
        const c = N.clash(s, pin);
        if (!(c.volume > 0)) return reach;
        const h = [c.bounds.min, c.bounds.max].flatMap((k, i, m) => [0, 1, 2, 3, 4, 5, 6, 7].map((j) => dot(sub([m[j & 1][0], m[(j >> 1) & 1][1], m[(j >> 2) & 1][2]], at), p.normal)));
        return -Math.min(...h);
    }

    // ---- measures and checks ---------------------------------------------------

    method('mass', function (density) {
        // Millimetres and kilograms per cubic metre: grams, and g mm2.
        const k = num(density, 1000) * 1e-6, i = this._inertia();
        return {
            volume: this.volume, area: this.area, center: this.center, mass: this.volume * k,
            inertia: [[i[0] * k, i[3] * k, i[5] * k], [i[3] * k, i[1] * k, i[4] * k], [i[5] * k, i[4] * k, i[2] * k]],
        };
    });
    method('thickness', function (options) {
        const o = options || {}, thin = N.walls(this, num(o.min, 0), num(o.samples, 20000));
        return { min: thin.length ? thin[0].thickness : null, thin: thin.filter((t) => o.min !== undefined && t.thickness < o.min), at: thin.length ? thin[0] : null };
    });
    method('distance', function (other, options) {
        return options && options.tolerance ? N.apart(this, solidOf(other), options.tolerance / 2) : N.apart(this, solidOf(other));
    });
    method('interference', function (other) { return N.clash(this, solidOf(other)); });
    method('contains', function (p) { return N.inside(this, p); });
    method('sameAs', function (other) { return N.same(this, solidOf(other)); });
    method('draftAngles', function (pull, options) {
        const min = num(options && options.min, 1), all = known(this).faces;
        return N.pulled(this, direction(pull || 'z')).map((r) => {
            const steep = Math.min(Math.abs(r.min), Math.abs(r.max)), crosses = r.min < 0 && r.max > 0;
            return { ...r, tags: all[r.face].tags, draft: crosses ? 0 : steep, ok: r.undercut < 1e-3 && (crosses ? 0 : steep) >= min - 1e-6 };
        });
    });
    method('overhangs', function (options) {
        const o = options || {}, all = known(this).faces, bridge = num(o.bridge, 10);
        return N.overhangs(this, direction(o.up || 'z'), num(o.angle, 45)).map((h) => ({ ...h, tags: all[h.face].tags, ok: h.angle > 89 && h.cantilever === 0 && h.bridge <= bridge }));
    });
    method('reach', function (options) {
        const o = options || {}, r = positive(o.diameter, "the cutter's diameter") / 2, all = known(this).faces;
        const from = (Array.isArray(o.from) && !isNum(o.from[0]) ? o.from : [o.from || 'z']).map(direction);
        const best = all.map(() => 0);
        for (const d of from)
            N.reached(this, d, [r, num(o.length, 1e9), num(o.holder, 0) / 2, o.ball ? r : num(o.corner, 0)], num(o.cell, 0)).forEach((v, i) => { best[i] = Math.max(best[i], v); });
        return all.map((f, i) => ({ face: f.id, tags: f.tags, reached: best[i], ok: best[i] > 0.98 }));
    });
    method('check', function () {
        const open = N.closed(this), problems = [];
        if (open) problems.push(open);
        if (!this.exact) problems.push(`the solid is a watertight mesh, not exact: ${this.why}`);
        const n = N.lumps(this).length;
        if (n > 1) problems.push(`the solid is ${n} separate lumps`);
        return { closed: !open, exact: this.exact, lumps: n, ok: !problems.length, problems };
    });

    // ---- showing ---------------------------------------------------------------

    const chordOf = (s, o) => num(o && o.chord, len(s.bounds.size) / 2000);
    method('mesh', function (options) { return this._mesh(chordOf(this, options)); });
    method('edgeMesh', function (options) {
        const o = options || {};
        return this._bars(num(o.width, len(this.bounds.size) / 900) / 2, chordOf(this, o));
    });
    function show(scene, solid, options) {
        const o = options || {}, s = solidOf(solid), m = s.mesh(o), k = num(o.scale, 1);
        const place = { position: o.position, rotation: o.rotation, scale: [k, k, k] };
        for (const key of Object.keys(place)) if (place[key] === undefined) delete place[key];
        const faces = scene.createMesh({ positions: m.positions, normals: m.normals, indices: m.indices, color: o.color || [0.62, 0.66, 0.7], metallic: num(o.metallic, 0.1), roughness: num(o.roughness, 0.55), ...place });
        if (o.edges === false) return { faces, edges: null };
        const e = s.edgeMesh(o);
        const edges = e.indices.length ? scene.createMesh({ positions: e.positions, normals: e.normals, indices: e.indices, color: o.edgeColor || [0.05, 0.06, 0.07], unlit: true, ...place }) : null;
        return { faces, edges };
    }

    // ---- files -----------------------------------------------------------------

    // [{ name, solid, color }] from a solid, a list or { name: solid }.
    function partsOf(v) {
        if (v && typeof v.placed === 'function') return v.placed();
        if (v && Array.isArray(v.nodes) && Array.isArray(v.parts)) return v.parts; // from read
        if (v instanceof Solid || (v && v.solid instanceof Solid)) return [{ name: v.name || 'part', solid: solidOf(v), color: v.color }];
        if (Array.isArray(v)) return v.flatMap((k, i) => partsOf(k).map((p) => ({ ...p, name: p.name === 'part' ? `part ${i + 1}` : p.name })));
        if (v && typeof v === 'object') return Object.entries(v).map(([name, s]) => ({ name, solid: solidOf(s), color: s.color }));
        throw new TypeError('bro.cad: a solid, a list of them or { name: solid } is needed');
    }
    const colorNumber = (c) => (Array.isArray(c) ? c.slice(0, 3).reduce((n, v) => n * 256 + Math.round(Math.min(Math.max(v, 0), 1) * 255), 0) : isNum(c) ? c : -1);
    const colorParts = (n) => (n >= 0 ? [(n >> 16 & 255) / 255, (n >> 8 & 255) / 255, (n & 255) / 255] : undefined);

    function encode(what, format, options) {
        const o = options || {};
        if ((format === 'step' || format === 'stp') && what && (typeof what._nodes === 'function' || Array.isArray(what.nodes))) {
            // An assembly's first node is itself, and the others its parts.
            const nodes = what._nodes ? what._nodes().map((n) => (n.parent < 0 ? n : { ...n, colors: [what._part(n.name).color] })) : what.nodes;
            return encodeTree(nodes, o.schema === 'AP242');
        }
        const parts = partsOf(what), solids = parts.map((p) => p.solid), names = parts.map((p) => p.name);
        const chord = num(o.chord, Math.max(...solids.map((s) => len(s.bounds.size))) / 5000);
        switch (format) {
            case 'step': case 'stp': return N.step(solids, names, o.schema === 'AP242', parts.map((p) => colorNumber(p.color)));
            case 'stl': return N.stl(solids, names, chord);
            case 'obj': return N.obj(solids, names, chord);
            case '3mf': return globalThis.bro.zip.pack({
                '[Content_Types].xml': '<?xml version="1.0" encoding="UTF-8"?>\n<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="model" ContentType="application/vnd.ms-package.3dmanufacturing-3dmodel+xml"/></Types>',
                '_rels/.rels': '<?xml version="1.0" encoding="UTF-8"?>\n<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Target="/3D/3dmodel.model" Id="rel0" Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel"/></Relationships>',
                '3D/3dmodel.model': N.model3mf(solids, names, chord, parts.map((p) => colorNumber(p.color))),
            });
            default: throw new RangeError(`bro.cad: '${format}' is not a format that solids are written in: step, stl, 3mf, obj`);
        }
    }

    // Outlines on layers: { name: outline }, a list, or one.
    function encodeFlat(what, format, options) {
        const chord = num(options && options.chord, 0.01);
        const layers = what instanceof CadOutline || Array.isArray(what) || (what && typeof what.outline === 'function')
            ? (Array.isArray(what) && !Array.isArray(what[0]) ? what : [what]).map((k) => ['cut', outline(k)]) : Object.entries(what).map(([k, v]) => [k, outline(v)]);
        if (format === 'dxf') return N.dxf(layers.map((l) => l[1]._flat()[0]), layers.map((l) => l[0]), chord);
        const pts = layers.flatMap((l) => l[1].rings.flat().flatMap((s) => (s.k === 2 ? s.p : s.k === 0 ? [s.a, s.b] : [[s.c[0] - dist(s.a, s.c), s.c[1] - dist(s.a, s.c)], [s.c[0] + dist(s.a, s.c), s.c[1] + dist(s.a, s.c)]])));
        const m = num(options && options.margin, 1);
        const mm = (v) => Math.round(v * 1e4) / 1e4 || 0;
        const x0 = mm(Math.min(...pts.map((p) => p[0])) - m), x1 = mm(Math.max(...pts.map((p) => p[0])) + m), y0 = mm(Math.min(...pts.map((p) => p[1])) - m), y1 = mm(Math.max(...pts.map((p) => p[1])) + m);
        const w = mm(x1 - x0), h = mm(y1 - y0);
        const colors = ['#ff0000', '#0000ff', '#00a000', '#ff00ff', '#ff8000', '#008080'];
        return `<svg xmlns="http://www.w3.org/2000/svg" width="${w}mm" height="${h}mm" viewBox="${x0} ${-y1} ${w} ${h}">\n`
            + layers.map((l, i) => `<g id="${escapeXml(l[0])}" fill="none" stroke="${colors[i % colors.length]}" stroke-width="0.1"><path d="${l[1].svgPath(chord)}"/></g>`).join('\n') + '\n</svg>\n';
    }
    const escapeXml = (s) => String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');

    function write(path, what, options) {
        const ext = ((options && options.format) || (/\.([a-z0-9]+)$/i.exec(path) || ['', ''])[1]).toLowerCase();
        N.writeFile(path, ext === 'dxf' || ext === 'svg' ? encodeFlat(what, ext, options) : encode(what, ext, options));
        return path;
    }
    // Places as twelve numbers: where x, y and z go, and how far the origin does.
    const HERE = [1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0];
    function placed(a, b) {
        const dir = (k) => [0, 1, 2].map((i) => a[i] * b[k] + a[3 + i] * b[k + 1] + a[6 + i] * b[k + 2]);
        return [...dir(0), ...dir(3), ...dir(6), ...add(dir(9), a.slice(9))];
    }
    function read(source) {
        const r = N.readStep(typeof source === 'string' && !source.startsWith('ISO-10303') ? N.readFile(source) : source);
        const parts = [], whole = [];
        const nodes = r.nodes.map((n, i) => {
            const place = Array.from(n.place), all = n.parent >= 0 ? placed(whole[n.parent], place) : place;
            whole.push(all);
            const still = all.every((v, k) => Math.abs(v - HERE[k]) < 1e-12);
            for (const k of n.bodies) {
                const { name, solid, color } = r.parts[k];
                parts.push({ name: (n.bodies.length > 1 && name) || n.name || name, node: i, solid: still ? solid : N.moved(solid, new Float64Array(all)), color: colorParts(color) });
            }
            return { name: n.name, parent: n.parent, place, solids: n.bodies.map((k) => r.parts[k].solid), colors: n.bodies.map((k) => colorParts(r.parts[k].color)) };
        });
        return { parts, nodes, warnings: r.warnings };
    }
    // A DXF file's closed rings by layer, and what does not close.
    function readOutlines(source, options) {
        const text = typeof source !== 'string' || source.includes('\n') ? source : N.readFile(source);
        const r = N.readDxf(text, positive(num(options && options.gap, 0.01), 'the gap')), layers = {};
        for (const s of r.sheets) layers[s.layer] = outlineFrom(s.outline);
        return {
            layers, warnings: r.warnings,
            open: Array.from(r.open, (o) => ({ layer: o.layer, points: Array.from({ length: o.points.length / 2 }, (_, i) => [o.points[2 * i], o.points[2 * i + 1]]) })),
        };
    }
    // An assembly as nodes; the same solid in several places is written once, or once
    // in each of its colours.
    function encodeTree(nodes, ap242) {
        const solids = [], colors = [], numbers = [];
        for (const n of nodes) {
            const own = (n.solids || []).map(solidOf);
            numbers.push(isNum(n.parent) ? n.parent : -1, ...(n.place || HERE), own.length);
            own.forEach((s, i) => {
                const color = colorNumber(n.colors && n.colors[i]);
                let at = solids.findIndex((k, j) => k === s && colors[j] === color);
                if (at < 0) at = solids.push(s) - 1, colors.push(color);
                numbers.push(at);
            });
        }
        return N.stepTree(solids, nodes.map((n) => String(n.name || 'part')), new Float64Array(numbers), ap242, colors);
    }

    const BEADS = ['outer', 'inner', 'solid', 'infill', 'support', 'skirt', 'brim', 'bridge'];
    function slice(solid, options) {
        const r = N.slice(solidOf(solid), options || {});
        const all = { gcode: r.gcode, layers: r.layers, seconds: r.seconds, filament: r.filament, volume: r.volume, grams: r.volume * num(options && options.density, 1240) * 1e-6, warnings: r.warnings };
        /** The beads of a layer, on the bed. */
        all.paths = (layer) => {
            const out = [];
            for (let i = 0; i < r.layerOf.length; i++) if (r.layerOf[i] === layer) out.push({ kind: BEADS[r.kindOf[i]], points: r.xy.slice(2 * r.starts[i], 2 * r.starts[i + 1]) });
            return out;
        };
        if (options && options.path) N.writeFile(options.path, r.gcode);
        return all;
    }

    globalThis.bro.cad = {
        CadSolid: Solid, CadOutline, plane, direction, rect, circle, polygon, regular, slot,
        path: (start) => new CadPath(start || [0, 0]),
        extrude, revolve, sweep, loft, foldSheet, box, cylinder, cone, sphere, torus,
        union: (...s) => N.unite(s.flat().map(solidOf)),
        show, encode, encodeOutline: encodeFlat, write, read, readOutlines, slice,
    };
    // For the other cad modules; cad_assembly.js, the last, takes it away.
    globalThis.__bro_cad_js = { N, Solid, CadOutline, RAD, dot, cross, sub, add, len, unit, num, isNum, need, positive, direction, plane, frame, onPlane, arcOf, dist, outline, outlineFrom, solidOf, partsOf, turn, moved, known, oneOf, someOf, pickFaces, pickEdges, escapeXml };
})();
