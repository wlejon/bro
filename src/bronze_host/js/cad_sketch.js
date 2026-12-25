// bro.cad.sketch (docs/cad-api.js): points, lines, arcs and circles in a plane, held
// by constraints that src/cad/sketch.cpp solves, and what they enclose.

(function () {
    const { N, RAD, CadOutline, plane, isNum, dist } = globalThis.__bro_cad_js;
    // By src/cad/sketch.h's Rule.
    const RULE = {
        coincident: 0, horizontal: 1, vertical: 2, distance: 3, distanceX: 4, distanceY: 5, lineDistance: 6, parallel: 7, perpendicular: 8, angle: 9,
        equalLength: 10, same: 11, value: 12, tangentLine: 13, tangentCircles: 14, tangentAt: 15, tangentArcs: 16, onLine: 17, onCircle: 18, symmetric: 19, middle: 20,
    };

    class SketchPoint {
        constructor(sketch, at) {
            this.sketch = sketch;
            this.i = at;
        }
        get x() { return this.sketch._v[this.i]; }
        get y() { return this.sketch._v[this.i + 1]; }
        get at() { return [this.x, this.y]; }
    }
    // A line (from, to), an arc (from, to, center, ccw), a circle (center) or a
    // spline (points).
    class SketchCurve {
        constructor(sketch, kind, parts, name) {
            Object.assign(this, { sketch, kind, name: name || '', construction: false }, parts);
        }
        get radius() { return this.r === undefined ? undefined : this.sketch._v[this.r]; }
        get length() {
            if (this.kind === 'line') return dist(this.from.at, this.to.at);
            if (this.kind === 'circle') return 2 * Math.PI * this.radius;
            return this.kind === 'arc' ? this.radius * Math.abs(this._sweep()) : undefined;
        }
        _sweep() {
            const c = this.center, s = Math.atan2(this.to.y - c.y, this.to.x - c.x) - Math.atan2(this.from.y - c.y, this.from.x - c.x), t = 2 * Math.PI;
            const up = ((s % t) + t) % t;
            return this.ccw ? up || t : up - t;
        }
        get ends() { return this.kind === 'spline' ? [this.points[0], this.points[this.points.length - 1]] : this.from ? [this.from, this.to] : []; }
    }

    const isPoint = (v) => v instanceof SketchPoint;
    const isLine = (v) => v instanceof SketchCurve && v.kind === 'line';
    const isRound = (v) => v instanceof SketchCurve && v.r !== undefined;
    const kindOf = (v) => (isPoint(v) ? 'point' : v instanceof SketchCurve ? v.kind : typeof v);

    class CadSketch {
        constructor(where) {
            this.plane = plane(where);
            this.points = [];
            this.curves = [];
            this.constraints = [];
            this._v = [];
            this._held = new Set();
            this._stale = true;
            this._report = null;
        }

        // ---- drawing ----

        point(x, y, options) {
            if (isPoint(x)) return x;
            if (Array.isArray(x)) return this.point(x[0], x[1], y);
            if (!isNum(x) || !isNum(y)) throw new TypeError('CadSketch.point: x and y are numbers');
            const p = new SketchPoint(this, this._v.push(x, y) - 2);
            this.points.push(p);
            if (options && options.fixed) this.fix(p);
            this._stale = true;
            return p;
        }
        _curve(kind, parts, name) {
            const c = new SketchCurve(this, kind, parts, name);
            this.curves.push(c);
            this._stale = true;
            return c;
        }
        line(from, to, name) {
            return this._curve('line', { from: this.point(from), to: this.point(to) }, name);
        }
        circle(center, radius, name) {
            const c = this.point(center);
            return this._curve('circle', { center: c, r: this._v.push(radius) - 1 }, name);
        }
        // Counterclockwise from `from` to `to`, unless `clockwise`.
        arc(center, from, to, options) {
            const o = options || {}, c = this.point(center), a = this.point(from), b = this.point(to);
            const k = this._curve('arc', { center: c, from: a, to: b, r: this._v.push(dist(c.at, a.at)) - 1, ccw: !o.clockwise }, o.name);
            // Both ends stay on it.
            this._add('arc', 'onCircle', [a.i, c.i, k.r], 0, [k], true);
            this._add('arc', 'onCircle', [b.i, c.i, k.r], 0, [k], true);
            return k;
        }
        spline(points, name) {
            return this._curve('spline', { points: points.map((p) => this.point(p)) }, name);
        }
        // Lines from point to point, the ends shared.
        polyline(points, options) {
            const p = points.map((q) => this.point(q)), o = options || {}, n = o.close === false ? p.length - 1 : p.length;
            return Array.from({ length: n }, (_, i) => this.line(p[i], p[(i + 1) % p.length], o.names && o.names[i]));
        }
        // Lines that stay level and upright: front, right, back, left.
        rect(x, y, w, h) {
            const s = this.polyline([[x, y], [x + w, y], [x + w, y + h], [x, y + h]], { names: ['front', 'right', 'back', 'left'] });
            this.horizontal(s[0]), this.vertical(s[1]), this.horizontal(s[2]), this.vertical(s[3]);
            return s;
        }

        // ---- constraints ----

        _add(name, rule, at, value, on, own) {
            const c = { name, rule, at, value: value || 0, on, own: !!own };
            const sketch = this;
            // What a script holds: it may give another value.
            const handle = {
                name, on,
                get value() { return rule === 'angle' ? c.value / RAD : c.name === 'diameter' ? c.value * 2 : c.value; },
                set value(v) {
                    if (!isNum(v)) throw new TypeError(`CadSketch: a ${name} is a number`);
                    c.value = rule === 'angle' ? v * RAD : name === 'diameter' ? v / 2 : v;
                    sketch._stale = true;
                },
                remove() {
                    sketch.constraints = sketch.constraints.filter((k) => k !== c);
                    sketch._stale = true;
                },
            };
            c.handle = handle;
            this.constraints.push(c);
            this._stale = true;
            return handle;
        }
        _wrong(what, ...on) {
            throw new TypeError(`CadSketch.${what}: not made for ${on.map(kindOf).join(' and ') || 'nothing'}`);
        }
        coincident(p, q) {
            if (isPoint(p) && isPoint(q)) return this._add('coincident', 'coincident', [p.i, q.i], 0, [p, q]);
            if (isPoint(p)) return this.on(p, q);
            return isPoint(q) ? this.on(q, p) : this._wrong('coincident', p, q);
        }
        on(p, curve) {
            if (!isPoint(p)) return this._wrong('on', p, curve);
            if (isLine(curve)) return this._add('on', 'onLine', [p.i, curve.from.i, curve.to.i], 0, [p, curve]);
            return isRound(curve) ? this._add('on', 'onCircle', [p.i, curve.center.i, curve.r], 0, [p, curve]) : this._wrong('on', p, curve);
        }
        horizontal(a, b) {
            if (isLine(a)) return this._add('horizontal', 'horizontal', [a.from.i, a.to.i], 0, [a]);
            return isPoint(a) && isPoint(b) ? this._add('horizontal', 'horizontal', [a.i, b.i], 0, [a, b]) : this._wrong('horizontal', a, b);
        }
        vertical(a, b) {
            if (isLine(a)) return this._add('vertical', 'vertical', [a.from.i, a.to.i], 0, [a]);
            return isPoint(a) && isPoint(b) ? this._add('vertical', 'vertical', [a.i, b.i], 0, [a, b]) : this._wrong('vertical', a, b);
        }
        parallel(a, b) {
            return isLine(a) && isLine(b) ? this._add('parallel', 'parallel', [a.from.i, a.to.i, b.from.i, b.to.i], 0, [a, b]) : this._wrong('parallel', a, b);
        }
        perpendicular(a, b) {
            return isLine(a) && isLine(b) ? this._add('perpendicular', 'perpendicular', [a.from.i, a.to.i, b.from.i, b.to.i], 0, [a, b]) : this._wrong('perpendicular', a, b);
        }
        // From the first line's way counterclockwise to the second's.
        angle(a, b, degrees) {
            return isLine(a) && isLine(b) && isNum(degrees) ? this._add('angle', 'angle', [a.from.i, a.to.i, b.from.i, b.to.i], degrees * RAD, [a, b]) : this._wrong('angle', a, b);
        }
        tangent(a, b) {
            if (isRound(a) && isLine(b)) return this.tangent(b, a);
            // Which rule it is depends on whether they meet at an end: known when solving.
            return (isLine(a) || isRound(a)) && isRound(b) ? this._add('tangent', 'tangent', null, 0, [a, b]) : this._wrong('tangent', a, b);
        }
        equal(a, b) {
            if (isLine(a) && isLine(b)) return this._add('equal', 'equalLength', [a.from.i, a.to.i, b.from.i, b.to.i], 0, [a, b]);
            return isRound(a) && isRound(b) ? this._add('equal', 'same', [a.r, b.r], 0, [a, b]) : this._wrong('equal', a, b);
        }
        distance(a, b, d) {
            if (isLine(a) && isNum(b)) return this._add('distance', 'distance', [a.from.i, a.to.i], b, [a]);
            if (!isNum(d) || d < 0) throw new TypeError('CadSketch.distance: a distance is a number, not below nothing');
            if (isPoint(a) && isPoint(b)) return d === 0 ? this.coincident(a, b) : this._add('distance', 'distance', [a.i, b.i], d, [a, b]);
            if (isLine(a) && isPoint(b)) return this.distance(b, a, d);
            if (isPoint(a) && isLine(b)) return this._add('distance', 'lineDistance', [a.i, b.from.i, b.to.i], d, [a, b]);
            // Two lines: parallel ones, measured from an end of the first.
            return isLine(a) && isLine(b) ? this._add('distance', 'lineDistance', [a.from.i, b.from.i, b.to.i], d, [a, b]) : this._wrong('distance', a, b);
        }
        distanceX(a, b, d) {
            return isPoint(a) && isPoint(b) && isNum(d) ? this._add('distanceX', 'distanceX', [a.i, b.i], d, [a, b]) : this._wrong('distanceX', a, b);
        }
        distanceY(a, b, d) {
            return isPoint(a) && isPoint(b) && isNum(d) ? this._add('distanceY', 'distanceY', [a.i, b.i], d, [a, b]) : this._wrong('distanceY', a, b);
        }
        radius(c, r) {
            return isRound(c) && isNum(r) ? this._add('radius', 'value', [c.r], r, [c]) : this._wrong('radius', c);
        }
        diameter(c, d) {
            return isRound(c) && isNum(d) ? this._add('diameter', 'value', [c.r], d / 2, [c]) : this._wrong('diameter', c);
        }
        concentric(a, b) {
            return isRound(a) && isRound(b) ? this._add('concentric', 'coincident', [a.center.i, b.center.i], 0, [a, b]) : this._wrong('concentric', a, b);
        }
        midpoint(p, l) {
            return isPoint(p) && isLine(l) ? this._add('midpoint', 'middle', [p.i, l.from.i, l.to.i], 0, [p, l]) : this._wrong('midpoint', p, l);
        }
        // Two points about a line, or about a point.
        symmetric(p, q, about) {
            if (isPoint(p) && isPoint(q) && isLine(about)) return this._add('symmetric', 'symmetric', [p.i, q.i, about.from.i, about.to.i], 0, [p, q, about]);
            return isPoint(p) && isPoint(q) && isPoint(about) ? this._add('symmetric', 'middle', [about.i, p.i, q.i], 0, [p, q, about]) : this._wrong('symmetric', p, q, about);
        }
        fix(p) {
            if (!isPoint(p)) return this._wrong('fix', p);
            this._held.add(p.i).add(p.i + 1);
            this._stale = true;
            return p;
        }

        // ---- solving ----

        // Whether two points are one, shared or held together.
        _one(p, q) {
            if (p === q) return true;
            const seen = new Set([p.i]), todo = [p.i];
            while (todo.length) {
                const at = todo.pop();
                for (const c of this.constraints) {
                    if (c.rule !== 'coincident') continue;
                    const to = c.at[0] === at ? c.at[1] : c.at[1] === at ? c.at[0] : -1;
                    if (to < 0 || seen.has(to)) continue;
                    if (to === q.i) return true;
                    seen.add(to);
                    todo.push(to);
                }
            }
            return false;
        }
        _tangent(a, b) {
            for (const p of b.ends)
                for (const q of a.ends)
                    if (this._one(p, q)) return isLine(a) ? ['tangentAt', [p.i, a.from.i, a.to.i, b.center.i]] : ['tangentArcs', [p.i, a.center.i, b.center.i]];
            return isLine(a) ? ['tangentLine', [a.from.i, a.to.i, b.center.i, b.r]] : ['tangentCircles', [a.center.i, a.r, b.center.i, b.r]];
        }
        /** Solves, and says what is free, said twice, or in conflict. */
        solve() {
            if (!this._stale) return this._report;
            const flat = [];
            for (const c of this.constraints) {
                const [rule, at] = c.rule === 'tangent' ? this._tangent(c.on[0], c.on[1]) : [c.rule, c.at];
                flat.push(RULE[rule], at.length, ...at, c.value);
            }
            const r = N.solve(new Float64Array(this._v), new Float64Array(this._v.map((_, i) => (this._held.has(i) ? 1 : 0))), new Float64Array(flat));
            const handles = (list) => [...new Set(Array.from(list, (i) => this.constraints[i]).filter((c) => !c.own).map((c) => c.handle))];
            const loose = new Set(Array.from(r.loose));
            if (r.ok) this._v = Array.from(r.values);
            this._stale = false;
            return this._report = {
                ok: r.ok, freedom: r.freedom, error: r.error,
                free: [...this.points.filter((p) => loose.has(p.i) || loose.has(p.i + 1)), ...this.curves.filter((c) => c.r !== undefined && loose.has(c.r))],
                conflicts: handles(r.conflict),
                redundant: Array.from(r.spare).filter((s) => !this.constraints[s.constraint].own).map((s) => ({ constraint: this.constraints[s.constraint].handle, with: handles(s.with) })),
            };
        }

        // ---- what it encloses ----

        /** The closed rings of all that is not construction. */
        outline() {
            const r = this.solve();
            if (!r.ok) {
                const names = r.conflicts.map((c) => `${c.name}${c.value ? ` ${+c.value.toFixed(4)}` : ''} (${c.on.map((k) => k.name || kindOf(k)).join(', ')})`);
                throw new Error(`CadSketch: the constraints do not hold together from where it was drawn: ${names.join('; ') || 'no smaller set was found'}`);
            }
            const rings = [], open = [];
            for (const c of this.curves) {
                if (c.construction) continue;
                if (c.kind === 'circle') {
                    const at = [c.center.x + c.radius, c.center.y];
                    rings.push([{ k: 1, a: at, b: at, c: c.center.at, sweep: 2 * Math.PI, name: c.name }]);
                } else if (c.kind === 'line') open.push({ k: 0, a: c.from.at, b: c.to.at, name: c.name });
                else if (c.kind === 'arc') open.push({ k: 1, a: c.from.at, b: c.to.at, c: c.center.at, sweep: c._sweep(), name: c.name });
                else open.push({ k: 2, p: c.points.map((p) => p.at), name: c.name });
            }
            const from = (s) => (s.k === 2 ? s.p[0] : s.a), to = (s) => (s.k === 2 ? s.p[s.p.length - 1] : s.b);
            const back = (s) => (s.k === 2 ? { ...s, p: s.p.slice().reverse() } : { ...s, a: s.b, b: s.a, sweep: -s.sweep });
            while (open.length) {
                const ring = [open.shift()];
                while (dist(to(ring[ring.length - 1]), from(ring[0])) > 1e-6) {
                    const at = to(ring[ring.length - 1]);
                    const i = open.findIndex((s) => dist(from(s), at) < 1e-6 || dist(to(s), at) < 1e-6);
                    if (i < 0) throw new Error(`CadSketch: the outline is open at ${at.map((v) => +v.toFixed(4)).join(', ')}; close it, or mark the line as construction`);
                    const s = open.splice(i, 1)[0];
                    ring.push(dist(from(s), at) < 1e-6 ? s : back(s));
                }
                rings.push(ring);
            }
            if (!rings.length) throw new Error('CadSketch: nothing is drawn');
            const o = new CadOutline(rings);
            o.plane = this.plane;
            return o;
        }
    }

    globalThis.bro.cad.sketch = (where) => new CadSketch(where);
    globalThis.bro.cad.CadSketch = CadSketch;
})();
