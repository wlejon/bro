// bro.cad.drawing (docs/cad-api.js): a sheet with views of a solid, their hidden
// lines, sections, centre lines, dimensions and a title block, as SVG in
// millimetres, and as PDF through bro.pdf.

(function () {
    const { N, num, isNum, dot, sub, add, len, plane, frame, direction, oneOf, someOf, pickEdges, known, solidOf, escapeXml, dist } = globalThis.__bro_cad_js;
    const SHEETS = { A4: [297, 210], A3: [420, 297], A2: [594, 420], A1: [841, 594], A0: [1189, 841], letter: [279.4, 215.9], tabloid: [431.8, 279.4] };
    const SCALES = [50, 20, 10, 5, 2, 1, 0.5, 0.2, 0.1, 0.05, 0.02, 0.01, 0.005, 0.002, 0.001];
    const VIEWS = {
        front: { normal: [0, -1, 0], x: [1, 0, 0] }, back: { normal: [0, 1, 0], x: [-1, 0, 0] },
        right: { normal: [1, 0, 0], x: [0, 1, 0] }, left: { normal: [-1, 0, 0], x: [0, -1, 0] },
        top: { normal: [0, 0, 1], x: [1, 0, 0] }, bottom: { normal: [0, 0, -1], x: [1, 0, 0] },
        iso: { normal: [1, -1, 1], x: [1, 1, 0] },
    };
    const pen = (width, dash) => `fill="none" stroke="#000" stroke-linecap="round" stroke-linejoin="round" stroke-width="${width}"${dash ? ` stroke-dasharray="${dash}"` : ''}`;
    const PENS = { solid: pen(0.5), hidden: pen(0.25, '2 1.2'), thin: pen(0.18), center: pen(0.18, '6 1.2 1 1.2') };
    const r3 = (v) => String(Math.round(v * 1000) / 1000 || 0);
    const pt = (p) => `${r3(p[0])} ${r3(p[1])}`;
    const unit2 = (v) => {
        const l = Math.hypot(v[0], v[1]) || 1;
        return [v[0] / l, v[1] / l];
    };
    const mix = (p, d, k) => [p[0] + d[0] * k, p[1] + d[1] * k];

    // From where to where a stretch is within a circle, of 0 to 1; or null.
    function within(a, b, c, r) {
        const d = [b[0] - a[0], b[1] - a[1]], w = [a[0] - c[0], a[1] - c[1]], dd = d[0] * d[0] + d[1] * d[1];
        const m = w[0] * d[0] + w[1] * d[1], k = w[0] * w[0] + w[1] * w[1] - r * r;
        if (dd < 1e-18) return k <= 0 ? [0, 1] : null;
        const q = m * m - dd * k;
        if (q <= 0) return null;
        const t0 = Math.max((-m - Math.sqrt(q)) / dd, 0), t1 = Math.min((-m + Math.sqrt(q)) / dd, 1);
        return t0 < t1 ? [t0, t1] : null;
    }
    // The stretches of a line [x, y, x, y, ...] within a circle.
    function clipped(p, c, r) {
        const out = [];
        let now = null;
        for (let i = 0; i + 3 < p.length; i += 2) {
            const a = [p[i], p[i + 1]], b = [p[i + 2], p[i + 3]], t = within(a, b, c, r);
            if (!t) {
                now = null;
                continue;
            }
            const d = [b[0] - a[0], b[1] - a[1]];
            if (!now || t[0] > 0) out.push(now = mix(a, d, t[0]));
            now.push(...mix(a, d, t[1]));
            if (t[1] < 1) now = null;
        }
        return out;
    }
    const ring = (c, r) => `M${pt([c[0] + r, c[1]])} A${r3(r)} ${r3(r)} 0 1 0 ${pt([c[0] - r, c[1]])} A${r3(r)} ${r3(r)} 0 1 0 ${pt([c[0] + r, c[1]])}`;

    // The signs of geometric tolerances (ISO 1101), in a square of one, y down.
    const round = (r) => `M${0.5 + r} 0.5 a${r} ${r} 0 1 0 ${-2 * r} 0 a${r} ${r} 0 1 0 ${2 * r} 0`;
    const RUN = 'M0.1 0.95 L0.75 0.2 M0.75 0.2 L0.42 0.36 M0.75 0.2 L0.68 0.55';
    const SIGNS = {
        straightness: 'M0 0.5 H1',
        flatness: 'M0 0.8 L0.3 0.2 H1 L0.7 0.8 Z',
        roundness: round(0.42),
        cylindricity: `${round(0.28)} M0.05 0.95 L0.4 0.05 M0.6 0.95 L0.95 0.05`,
        'line profile': 'M0.05 0.75 A0.45 0.45 0 0 1 0.95 0.75',
        'surface profile': 'M0.05 0.75 A0.45 0.45 0 0 1 0.95 0.75 Z',
        parallelism: 'M0.1 0.95 L0.5 0.05 M0.5 0.95 L0.9 0.05',
        perpendicularity: 'M0.05 0.92 H0.95 M0.5 0.92 V0.08',
        angularity: 'M0.95 0.9 H0.05 L0.85 0.2',
        position: `${round(0.3)} M0.5 0 V1 M0 0.5 H1`,
        concentricity: `${round(0.42)} ${round(0.22)}`,
        symmetry: 'M0.2 0.25 H0.8 M0 0.5 H1 M0.2 0.75 H0.8',
        runout: RUN,
        'total runout': 'M0 0.95 L0.5 0.2 M0.5 0.2 L0.24 0.36 M0.5 0.2 L0.45 0.55 M0.45 0.95 L0.95 0.2 M0.95 0.2 L0.69 0.36 M0.95 0.2 L0.9 0.55 M0 0.95 H0.45',
    };

    // A view: the solid from a side, at a place on the sheet.
    class CadView {
        constructor(drawing, name, solid, p, o) {
            Object.assign(this, { drawing, name, solid, plane: p, scale: o.scale, at: o.at, label: o.label });
            this.strokes = Array.from(N.project(solid, frame(p), o.hidden !== false, o.smooth === true), (s) => ({ ...s, points: Array.from(s.points) }));
            let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
            for (const s of this.strokes)
                for (let i = 0; i < s.points.length; i += 2) x0 = Math.min(x0, s.points[i]), x1 = Math.max(x1, s.points[i]), y0 = Math.min(y0, s.points[i + 1]), y1 = Math.max(y1, s.points[i + 1]);
            if (!(x0 <= x1)) throw new Error(`CadDrawing: the view '${name}' has nothing in it`);
            this.box = [x0, y0, x1, y1];
            this.middle = [(x0 + x1) / 2, (y0 + y1) / 2];
        }
        get size() { return [(this.box[2] - this.box[0]) * this.scale, (this.box[3] - this.box[1]) * this.scale]; }
        _flat(q) {
            const w = sub(q, this.plane.origin);
            return [dot(w, this.plane.x), dot(w, this.plane.y)];
        }
        // From the view's own plane, or from space, to the sheet.
        _sheet(p) { return [this.at[0] + (p[0] - this.middle[0]) * this.scale, this.at[1] - (p[1] - this.middle[1]) * this.scale]; }
        /** Where a place of the solid is on the sheet. */
        place(q) { return this._sheet(this._flat(q)); }
        // [x, y, z], or an edge that is picked, by its end, middle or centre.
        _point(v) {
            if (Array.isArray(v) && isNum(v[0])) return v;
            const e = oneOf(this.solid, v && v.edge !== undefined ? v.edge : v, pickEdges, 'edge');
            return e[(v && v.at) || (e.center ? 'center' : 'mid')];
        }
    }

    class CadDrawing {
        constructor(solid, options) {
            const o = options || {};
            this.solid = solidOf(solid);
            this.size = Array.isArray(o.sheet) ? o.sheet.slice() : (SHEETS[o.sheet || 'A3'] || (() => { throw new RangeError(`bro.cad.drawing: '${o.sheet}' is not a sheet: ${Object.keys(SHEETS).join(', ')} or [width, height]`); })()).slice();
            if (o.portrait) this.size.reverse();
            this.title = o.title || {};
            this.third = o.projection === 'third';
            this.margin = num(o.margin, 10);
            this.textHeight = num(o.textHeight, 3.5);
            this.digits = num(o.digits, 2);
            this.views = [];
            this._marks = [];
            this.scale = o.scale || null;
        }

        // ---- views ----

        _scale() {
            if (this.scale) return this.scale;
            const b = this.solid.bounds.size, w = this.size[0] - 2 * this.margin, h = this.size[1] - 2 * this.margin - 30;
            // Front, side and top beside each other, with room for dimensions.
            return this.scale = SCALES.find((s) => (b[0] + b[1]) * s + 90 < w * 0.95 && (b[1] + b[2]) * s + 70 < h) || SCALES[SCALES.length - 1];
        }
        view(name, options) {
            const o = options || {}, from = VIEWS[o.from || name];
            if (!from && !o.normal) throw new RangeError(`CadDrawing.view: '${name}' is not one of ${Object.keys(VIEWS).join(', ')}; give a normal and x, or from`);
            const v = new CadView(this, name, this.solid, plane(from || { normal: o.normal, x: o.x }), { ...o, scale: o.scale || this._scale(), at: o.at || [this.size[0] / 2, this.size[1] / 2] });
            this.views.push(v);
            return v;
        }
        /** Front, top, right and a slanted view, laid out by the projection. */
        standard(options) {
            const o = options || {}, s = this._scale(), b = this.solid.bounds.size.map((v) => v * s), gap = num(o.gap, 35);
            const wide = b[0] + gap + b[1], high = b[2] + gap + b[1], left = this.margin + 25, bottom = this.size[1] - this.margin - 45;
            const x = left + Math.max((this.size[0] * 0.7 - left - wide) / 2, 0) + b[0] / 2, side = x + b[0] / 2 + gap + b[1] / 2;
            const top = Math.max(this.margin + 15, bottom - high - Math.max((bottom - high - this.margin - 15) / 2, 0));
            const upper = this.third ? b[1] : b[2];
            const y0 = top + upper / 2, y1 = top + upper + gap + (this.third ? b[2] : b[1]) / 2;
            const front = this.view('front', { ...o, at: [x, this.third ? y1 : y0] });
            const out = { front, top: this.view('top', { ...o, at: [x, this.third ? y0 : y1] }) };
            // From the right it is drawn on the right in third angle, and from the left in first.
            out[this.third ? 'right' : 'left'] = this.view(this.third ? 'right' : 'left', { ...o, at: [side, front.at[1]] });
            if (o.iso !== false) {
                // The slanted view where there is most room for it: right of the side view, or right of the top one; smaller where it has to be.
                const v = out.iso = this.view('iso', { ...o, hidden: false, scale: s * num(o.isoScale, 0.7) }), [w, h] = v.size, right = this.size[0] - this.margin - 5, low = this.size[1] - this.margin - 45, room = 20;
                const middle = this.third ? y1 - b[2] / 2 - room : y0 + b[2] / 2 + room;
                const fits = [[side + b[1] / 2 + room, this.margin + 5, right, low], [x + b[0] / 2 + room, this.third ? this.margin + 5 : middle, right, this.third ? middle : low]].map((r) => ({ r, k: Math.min(1, (r[2] - r[0]) / w, (r[3] - r[1]) / h) }));
                const { r, k } = fits[1].k > fits[0].k ? fits[1] : fits[0];
                if (k > 0) v.scale *= k;
                v.at = [(r[0] + r[2]) / 2, (r[1] + r[3]) / 2];
            }
            return out;
        }
        /** Cut by a plane and seen square on, the cut hatched. */
        section(label, options) {
            const o = options || {}, p = plane(o.plane, o.offset), cut = this.solid.section(p);
            if (!cut.solid || !cut.outlines.length) throw new RangeError(`CadDrawing.section: the plane of '${label}' does not cut the solid`);
            const v = new CadView(this, label, cut.solid, p, { hidden: o.hidden === true, scale: o.scale || this._scale(), at: o.at || [this.size[0] / 2, this.size[1] / 2], label: `${label}-${label}` });
            v.cut = cut.outlines;
            v.hatch = num(o.hatch, 2.5);
            this.views.push(v);
            if (o.on) this._marks.push({ kind: 'cutting', view: o.on, plane: p, label });
            return v;
        }

        /** What is in a circle on another view, larger. */
        detail(label, options) {
            const o = options || {}, of = o.of;
            if (!(of instanceof CadView)) throw new TypeError('CadDrawing.detail: `of` is the view it is a part of');
            if (!(o.radius > 0)) throw new RangeError('CadDrawing.detail: the radius, in millimetres of the part, must be above nothing');
            const c = of._flat(of._point(o.center)), r = o.radius, v = Object.create(CadView.prototype);
            Object.assign(v, {
                drawing: this, name: label, solid: of.solid, plane: of.plane, label, scale: o.scale || SCALES[Math.max(SCALES.findIndex((s) => s <= of.scale * 2.5 + 1e-9), 0)],
                at: o.at || [this.size[0] / 2, this.size[1] / 2], cut: of.cut, hatch: of.hatch, circle: { c, r },
                strokes: of.strokes.flatMap((s) => clipped(s.points, c, r).map((points) => ({ ...s, points }))),
                box: [c[0] - r, c[1] - r, c[0] + r, c[1] + r], middle: c,
            });
            if (!v.strokes.length) throw new RangeError(`CadDrawing.detail: there is nothing within the circle of '${label}'`);
            this.views.push(v);
            this._marks.push({ kind: 'detail', view: of, c, r, label });
            return v;
        }

        // ---- dimensions and notes ----

        format(v) { return String(+v.toFixed(this.digits)); }
        _text(value, o, before) {
            const t = o.tolerance;
            let s = o.text !== undefined ? String(o.text).replace('<>', this.format(value)) : `${before || ''}${this.format(value)}`;
            if (o.count) s = `${o.count}\u00d7 ${s}`;
            if (isNum(t)) return { main: `${s} \u00b1${t}` };
            if (Array.isArray(t)) return { main: s, up: (t[0] >= 0 ? '+' : '') + t[0], low: (t[1] >= 0 ? '+' : '') + t[1] };
            return { main: t ? `${s} ${t}` : s };
        }
        /** Between two places: along x or y of the view, or straight between them. */
        dimension(view, a, b, options) {
            const o = options || {}, p = view._point(a), q = view._point(b), u = view._flat(p), v = view._flat(q);
            const way = o.along || (Math.abs(u[0] - v[0]) < 1e-6 ? 'y' : Math.abs(u[1] - v[1]) < 1e-6 ? 'x' : 'aligned');
            const value = way === 'x' ? Math.abs(u[0] - v[0]) : way === 'y' ? Math.abs(u[1] - v[1]) : dist(u, v);
            if (value < 1e-9) throw new RangeError('CadDrawing.dimension: the two places are one in this view');
            this._marks.push({ kind: 'linear', view, u, v, way, offset: num(o.offset, 10), text: this._text(value, o), value });
            return value;
        }
        /** The length of a straight edge. */
        length(view, edge, options) {
            const e = oneOf(view.solid, edge, pickEdges, 'edge');
            return this.dimension(view, e.start, e.end, options);
        }
        _round(view, edge, options, name, sign, k) {
            const o = options || {}, e = someOf(view.solid, edge, pickEdges, 'edge').find((r) => r.type === 'circle');
            if (!e) throw new TypeError(`CadDrawing.${name}: no round edge is picked`);
            const c = view._flat(e.center), free = o.angle === undefined;
            this._marks.push({ kind: 'round', view, c, r: e.radius, a: free ? null : num(o.angle, 45) * (Math.PI / 180), out: free && o.offset === undefined ? null : num(o.offset, 8), text: this._text(e.radius * k, o, sign), whole: k === 2 });
            return e.radius * k;
        }
        diameter(view, edge, options) { return this._round(view, edge, options, 'diameter', '\u2300', 2); }
        radius(view, edge, options) { return this._round(view, edge, options, 'radius', 'R', 1); }
        /** Between two straight edges, in degrees. */
        angle(view, a, b, options) {
            const o = options || {}, l = [a, b].map((q) => oneOf(view.solid, q, pickEdges, 'edge')).map((e) => [view._flat(e.start), view._flat(e.end)]);
            const d = l.map((k) => unit2([k[1][0] - k[0][0], k[1][1] - k[0][1]])), det = d[0][0] * d[1][1] - d[0][1] * d[1][0];
            if (Math.abs(det) < 1e-9) throw new RangeError('CadDrawing.angle: the edges are parallel in this view');
            const w = [l[1][0][0] - l[0][0][0], l[1][0][1] - l[0][0][1]], c = mix(l[0][0], d[0], (w[0] * d[1][1] - w[1] * d[1][0]) / det);
            // Each from the corner toward the edge's further end.
            const ways = l.map((k) => unit2(dist(k[0], c) > dist(k[1], c) ? [k[0][0] - c[0], k[0][1] - c[1]] : [k[1][0] - c[0], k[1][1] - c[1]]));
            const value = Math.acos(Math.min(Math.max(ways[0][0] * ways[1][0] + ways[0][1] * ways[1][1], -1), 1)) * (180 / Math.PI);
            const text = this._text(value, o);
            text.main = text.main.replace(this.format(value), `${this.format(value)}\u00b0`);
            this._marks.push({ kind: 'angle', view, c, ways, r: num(o.offset, 15), text });
            return value;
        }
        /** Words with a line to a place of the solid. */
        leader(view, at, text, options) {
            const p = view.place(view._point(at)), o = options || {};
            this._marks.push({ kind: 'leader', p, q: o.to || [p[0] + 12, p[1] - 12], text: String(text) });
            return this;
        }
        // Where a frame goes that is given no place: away from the view's middle.
        _beside(view, p, to) {
            if (to) return to;
            const d = unit2([p[0] - view.at[0] || 1e-6, p[1] - view.at[1] || -1e-6]);
            return mix(p, d, 14);
        }
        /** A face or an edge that others are measured from, named by a letter. */
        datum(view, at, label, options) {
            const p = view.place(view._point(at));
            this._marks.push({ kind: 'datum', p, q: this._beside(view, p, options && options.to), label: String(label) });
            return this;
        }
        /** A frame that says how far a form or a place may be off. */
        tolerance(view, at, sign, value, options) {
            const o = options || {}, p = view.place(view._point(at));
            if (!SIGNS[sign]) throw new RangeError(`CadDrawing.tolerance: '${sign}' is not one of ${Object.keys(SIGNS).join(', ')}`);
            if (!(value > 0)) throw new RangeError('CadDrawing.tolerance: the value must be above nothing');
            if (o.material !== undefined && o.material !== 'M' && o.material !== 'L') throw new RangeError("CadDrawing.tolerance: the material is 'M' (most) or 'L' (least)");
            this._marks.push({ kind: 'tolerance', p, q: this._beside(view, p, o.to), sign, value: `${o.diameter ? '\u2300' : ''}${value}`, material: o.material, datums: [].concat(o.datums || []).map(String) });
            return this;
        }
        note(text, at) {
            this._marks.push({ kind: 'note', p: at || [this.margin + 5, this.size[1] - this.margin - 5], text: String(text) });
            return this;
        }

        // ---- where things lie on the sheet ----

        // The line of a linear dimension: its ends, which way it runs, and from where its two thin lines come.
        _linear(m) {
            const a = m.view._sheet(m.u), b = m.view._sheet(m.v);
            const d = m.way === 'x' ? [1, 0] : m.way === 'y' ? [0, 1] : unit2([b[0] - a[0], b[1] - a[1]]);
            // Beyond the further of the two: below or to the right with a positive offset.
            let n = [-d[1], d[0]];
            if (m.way === 'y') n = [1, 0];
            if (m.way === 'aligned' && n[1] < 0) n = [-n[0], -n[1]];
            const side = m.offset < 0 ? -1 : 1, at = (p) => p[0] * n[0] + p[1] * n[1], level = side * Math.max(side * at(a), side * at(b)) + m.offset;
            const ends = [a, b].map((p) => mix(p, n, level - at(p)));
            return { a, b, n, side, ends, run: unit2([ends[1][0] - ends[0][0], ends[1][1] - ends[0][1]]) };
        }
        // The line of a round one at an angle: its circle's middle and edge, and the bend where its words begin.
        _bent(m, a, out) {
            const d = [Math.cos(a), -Math.sin(a)], c = m.view._sheet(m.c), r = m.r * m.view.scale, edge = mix(c, d, r);
            return { d, c, r, edge, q: mix(edge, d, out), right: d[0] >= 0 };
        }
        // What is said of a circle without an angle goes where the paper is free, as near to it as that is.
        _settle() {
            if (!this._marks.some((m) => m.kind === 'round' && m.a === null)) return;
            // The sheet in squares of a millimetre: 1 where there is a line, 2 where there are words, 4 where another size has its line.
            const h = this.textHeight, wide = Math.ceil(this.size[0]), tall = Math.ceil(this.size[1]), squares = new Uint8Array(wide * tall);
            const at = (x, y) => (x < 7 || y < 7 || x >= wide - 7 || y >= tall - 7 ? 8 : squares[Math.floor(y) * wide + Math.floor(x)]);
            const put = (x, y, what) => { if (x >= 0 && y >= 0 && x < wide && y < tall) squares[Math.floor(y) * wide + Math.floor(x)] |= what; };
            const along = (a, b, each) => { const n = Math.max(1, Math.ceil(dist(a, b) / 0.5)); for (let i = 0; i <= n; i++) each(a[0] + ((b[0] - a[0]) * i) / n, a[1] + ((b[1] - a[1]) * i) / n); };
            const box = ([x0, y0, x1, y1], each) => { for (let y = y0; y < y1 + 1; y++) for (let x = x0; x < x1 + 1; x++) each(Math.min(x, x1), Math.min(y, y1)); };
            const length = (t) => (t.main.length + (t.up === undefined ? 0 : 3)) * h * 0.6;
            const said = (g, m) => { const x = g.q[0] + (g.right ? 3.4 : -3.4 - length(m.text)); return [x, g.q[1] - h * 0.75, x + length(m.text) + 0.6, g.q[1] + h * 0.75]; };
            const from = (g, m) => (m.whole && g.r > 8 ? mix(g.c, g.d, -g.r) : g.edge);
            const enter = (m) => { const g = this._bent(m, m.a, m.out); along(from(g, m), g.q, (x, y) => put(x, y, 4)); box(said(g, m), (x, y) => put(x, y, 2)); };
            for (const v of this.views)
                for (const s of v.strokes) for (let i = 2; i < s.points.length; i += 2) along(v._sheet([s.points[i - 2], s.points[i - 1]]), v._sheet([s.points[i], s.points[i + 1]]), (x, y) => put(x, y, 1));
            for (const m of this._marks) {
                if (m.kind === 'linear') {
                    const { a, b, ends, run } = this._linear(m), mid = [(ends[0][0] + ends[1][0]) / 2, (ends[0][1] + ends[1][1]) / 2], up = Math.abs(run[1]) > 0.7, half = length(m.text) / 2, w = up ? h : half, t = up ? half : h;
                    for (const [p, q] of [[a, ends[0]], [b, ends[1]], ends]) along(p, q, (x, y) => put(x, y, 1));
                    box([mid[0] - w, mid[1] - t, mid[0] + (up ? 0 : w), mid[1] + (up ? t : 0)], (x, y) => put(x, y, 2));
                } else if (m.kind === 'leader') along(m.p, m.q, (x, y) => put(x, y, 1));
                else if (m.kind === 'round' && m.a !== null) enter(m);
            }
            for (const m of this._marks) {
                if (m.kind !== 'round' || m.a !== null) continue;
                let least = Infinity, best = null;
                // Never along a centre line; up to the right first, and near.
                for (let i = 0; i < 36; i++) {
                    const turned = 45 + (i % 2 ? -10 : 10) * Math.ceil(i / 2), a = turned * (Math.PI / 180);
                    for (const out of m.out === null ? [8, 14, 20, 28, 36, 46, 58, 72] : [m.out]) {
                        let cost = out * 0.08 + i * 0.03;
                        if (cost >= least) break;
                        const g = this._bent(m, a, out);
                        box(said(g, m), (x, y) => { const k = at(x, y); cost += k & 8 ? 100 : k & 2 ? 20 : k ? 1 : 0; });
                        if (cost < least) along(from(g, m), g.q, (x, y) => { const k = at(x, y); cost += k & 8 ? 100 : k & 2 ? 10 : k & 4 ? 0.3 : 0; });
                        if (cost < least) least = cost, best = [a, out];
                    }
                }
                [m.a, m.out] = best;
                enter(m);
            }
        }

        // ---- the sheet ----

        svg() {
            const out = [], h = this.textHeight, [w, tall] = this.size;
            const path = (d, cls) => out.push(`<path ${PENS[cls]} d="${d}"/>`);
            const line = (a, b, cls) => path(`M${pt(a)} L${pt(b)}`, cls);
            const text = (p, s, o) => {
                const k = o || {}, turnBy = k.turn ? ` transform="rotate(${r3(k.turn)} ${pt(p)})"` : '';
                out.push(`<text x="${r3(p[0])}" y="${r3(p[1])}" font-family="sans-serif" fill="#000" font-size="${r3(k.size || h)}" text-anchor="${k.anchor || 'middle'}"${turnBy}>${escapeXml(s)}</text>`);
            };
            // A dimension's words, its limits one over the other behind them.
            const words = (p, t, o) => {
                const k = o || {};
                text(p, t.main, k);
                if (t.up === undefined) return;
                const wide = t.main.length * h * 0.6, a = ((k.turn || 0) * Math.PI) / 180, from = k.anchor === 'start' ? wide : k.anchor === 'end' ? 0 : wide / 2;
                for (const [s, up] of [[t.up, h * 0.55], [t.low, -h * 0.2]]) text([p[0] + Math.cos(a) * (from + 1) + Math.sin(a) * up, p[1] + Math.sin(a) * (from + 1) - Math.cos(a) * up], s, { ...k, anchor: 'start', size: h * 0.65 });
            };
            const arrow = (p, d) => {
                const n = [-d[1], d[0]], back = mix(p, d, -2.6);
                out.push(`<path fill="#000" d="M${pt(p)} L${pt(mix(back, n, 0.45))} L${pt(mix(back, n, -0.45))} Z"/>`);
            };

            this._settle();
            for (const v of this.views) this._view(v, { path, line, text, out });
            for (const m of this._marks) {
                if (m.kind === 'note') m.text.split('\n').forEach((s, i, all) => text([m.p[0], m.p[1] - (all.length - 1 - i) * h * 1.5], s, { anchor: 'start' }));
                if (m.kind === 'leader') {
                    line(m.p, m.q, 'thin');
                    arrow(m.p, unit2([m.p[0] - m.q[0], m.p[1] - m.q[1]]));
                    const right = m.q[0] >= m.p[0];
                    line(m.q, [m.q[0] + (right ? 3 : -3), m.q[1]], 'thin');
                    m.text.split('\n').forEach((s, i) => text([m.q[0] + (right ? 4 : -4), m.q[1] + h * 0.35 + i * h * 1.4], s, { anchor: right ? 'start' : 'end' }));
                }
                if (m.kind === 'linear') {
                    const { a, b, n, side, ends, run } = this._linear(m), tight = dist(ends[0], ends[1]) < 7;
                    [a, b].forEach((p, i) => line(mix(p, n, side), mix(ends[i], n, side * 1.5), 'thin'));
                    if (tight) line(mix(ends[0], run, -6), mix(ends[1], run, 6), 'thin');
                    else line(ends[0], ends[1], 'thin');
                    arrow(ends[0], tight ? run : [-run[0], -run[1]]);
                    arrow(ends[1], tight ? [-run[0], -run[1]] : run);
                    let turnBy = (Math.atan2(run[1], run[0]) * 180) / Math.PI;
                    if (turnBy > 90 - 1e-6) turnBy -= 180;
                    if (turnBy < -90 - 1e-6) turnBy += 180;
                    if (Math.abs(Math.abs(turnBy) - 90) < 1e-6) turnBy = -90;
                    const a0 = (turnBy * Math.PI) / 180, mid = [(ends[0][0] + ends[1][0]) / 2, (ends[0][1] + ends[1][1]) / 2];
                    words([mid[0] + Math.sin(a0) * 1, mid[1] - Math.cos(a0) * 1], m.text, { turn: turnBy });
                }
                if (m.kind === 'round') {
                    const { d, c, r, edge, q, right } = this._bent(m, m.a, m.out);
                    // Across a large one, and from outside to a small one.
                    if (m.whole && r > 8) {
                        line(mix(c, d, -r), q, 'thin');
                        arrow(mix(c, d, -r), [-d[0], -d[1]]);
                        arrow(edge, d);
                    } else {
                        line(q, edge, 'thin');
                        arrow(edge, [-d[0], -d[1]]);
                    }
                    line(q, [q[0] + (right ? 3 : -3), q[1]], 'thin');
                    words([q[0] + (right ? 4 : -4), q[1] + h * 0.35], m.text, { anchor: right ? 'start' : 'end' });
                }
                if (m.kind === 'angle') {
                    const c = m.view._sheet(m.c), e = m.ways.map((k) => mix(c, [k[0], -k[1]], m.r)), sweep = m.ways[0][0] * m.ways[1][1] - m.ways[0][1] * m.ways[1][0] > 0 ? 0 : 1;
                    path(`M${pt(e[0])} A${r3(m.r)} ${r3(m.r)} 0 0 ${sweep} ${pt(e[1])}`, 'thin');
                    const mid = unit2([m.ways[0][0] + m.ways[1][0], m.ways[0][1] + m.ways[1][1]]);
                    m.ways.forEach((k, i) => {
                        line(c, mix(c, [k[0], -k[1]], m.r + 1.5), 'thin');
                        const o = m.ways[1 - i], along = k[0] * o[0] + k[1] * o[1];
                        const t = unit2([o[0] - k[0] * along, o[1] - k[1] * along]);
                        arrow(e[i], [-t[0], t[1]]);
                    });
                    words(mix(c, [mid[0], -mid[1]], m.r + h * 1.3), m.text);
                }
                if (m.kind === 'detail') {
                    const c = m.view._sheet(m.c), r = m.r * m.view.scale, k = Math.SQRT1_2;
                    path(ring(c, r), 'thin');
                    text([c[0] + r * k + h, c[1] - r * k - h * 0.3], m.label, { size: h * 1.3 });
                }
                if (m.kind === 'datum') {
                    // A filled triangle that stands on the place, a line, and the letter in a box.
                    const d = unit2([m.q[0] - m.p[0], m.q[1] - m.p[1]]), n = [-d[1], d[0]], top = mix(m.p, d, h * 0.8), half = h * 0.95;
                    out.push(`<path fill="#000" d="M${pt(mix(m.p, n, h * 0.45))} L${pt(mix(m.p, n, -h * 0.45))} L${pt(top)} Z"/>`);
                    line(top, mix(m.q, d, -half / Math.max(Math.abs(d[0]), Math.abs(d[1]))), 'thin');
                    path(`M${pt([m.q[0] - half, m.q[1] - half])} h${r3(2 * half)} v${r3(2 * half)} h${r3(-2 * half)} Z`, 'thin');
                    text([m.q[0], m.q[1] + h * 0.35], m.label);
                }
                if (m.kind === 'tolerance') {
                    const right = m.q[0] >= m.p[0], high = 2 * h, wide = (s) => s.length * h * 0.6 + h;
                    const cells = [high, wide(m.value) + (m.material ? h * 1.5 : 0), ...m.datums.map((s) => Math.max(wide(s), high))], all = cells.reduce((a, b) => a + b, 0);
                    const top = m.q[1] - h;
                    let x = right ? m.q[0] : m.q[0] - all;
                    line(m.p, m.q, 'thin');
                    arrow(m.p, unit2([m.p[0] - m.q[0], m.p[1] - m.q[1]]));
                    cells.forEach((w, i) => {
                        path(`M${pt([x, top])} h${r3(w)} v${r3(high)} h${r3(-w)} Z`, 'thin');
                        const base = m.q[1] + h * 0.35;
                        if (i === 0) out.push(`<path transform="translate(${r3(x + h * 0.4)} ${r3(top + h * 0.4)}) scale(${r3(h * 1.2)})" fill="none" stroke="#000" stroke-width="${r3(0.25 / (h * 1.2))}" d="${SIGNS[m.sign]}"/>`);
                        else if (i > 1 || !m.material) text([x + w / 2, base], i > 1 ? m.datums[i - 2] : m.value);
                        else {
                            text([x + h * 0.5, base], m.value, { anchor: 'start' });
                            const c = [x + w - h, m.q[1]];
                            path(ring(c, h * 0.65), 'thin');
                            text([c[0], c[1] + h * 0.3], m.material, { size: h * 0.85 });
                        }
                        x += w;
                    });
                }
                if (m.kind === 'cutting') {
                    // Where the plane crosses the view, seen on edge.
                    const v = m.view, n = [dot(m.plane.normal, v.plane.x), dot(m.plane.normal, v.plane.y)];
                    if (Math.hypot(n[0], n[1]) < 0.99) throw new RangeError(`CadDrawing.section: the plane of '${m.label}' is not on edge in the view it is marked on`);
                    const o = v._flat(m.plane.origin), d = [-n[1], n[0]], reach = [[0, 1], [2, 1], [0, 3], [2, 3]].map(([i, j]) => (v.box[i] - o[0]) * d[0] + (v.box[j] - o[1]) * d[1]);
                    const more = 6 / v.scale, a = v._sheet(mix(o, d, Math.min(...reach) - more)), b = v._sheet(mix(o, d, Math.max(...reach) + more));
                    line(a, b, 'center');
                    // The arrows show the way it is looked.
                    const look = [-n[0], n[1]];
                    for (const p of [a, b]) {
                        const tail = mix(p, look, -7);
                        line(tail, p, 'thin');
                        arrow(p, look);
                        text([mix(tail, look, -3)[0], mix(tail, look, -3)[1] + h * 0.35], m.label, { size: h * 1.3 });
                    }
                }
            }
            this._frame({ line, text, out });
            return `<svg xmlns="http://www.w3.org/2000/svg" width="${r3(w)}mm" height="${r3(tall)}mm" viewBox="0 0 ${r3(w)} ${r3(tall)}">\n<rect width="${r3(w)}" height="${r3(tall)}" fill="#fff"/>\n${out.join('\n')}\n</svg>\n`;
        }

        _view(v, { path, line: whole, text }) {
            // A detail ends at its circle.
            const edge = v.circle && { c: v.at, r: v.circle.r * v.scale };
            const line = !edge ? whole : (a, b, cls) => {
                const t = within(a, b, edge.c, edge.r), d = [b[0] - a[0], b[1] - a[1]];
                if (t) whole(mix(a, d, t[0]), mix(a, d, t[1]), cls);
            };
            if (edge) path(ring(edge.c, edge.r), 'thin');
            const poly = (p) => {
                let d = '';
                for (let i = 0; i < p.length; i += 2) d += `${i ? ' L' : 'M'}${pt(v._sheet([p[i], p[i + 1]]))}`;
                return d;
            };
            const order = { hidden: 0, thin: 1, solid: 2 };
            const all = v.strokes.map((s) => [s.hidden ? 'hidden' : s.kind === 'smooth' ? 'thin' : 'solid', s]).sort((a, b) => order[a[0]] - order[b[0]]);
            if (v.cut) this._hatch(v, line);
            for (const [cls, s] of all) path(poly(s.points), cls);

            // Centre lines: a cross on round edges seen square on, a line along round
            // faces seen from the side.
            const marked = new Set(), once = (k) => !marked.has(k) && marked.add(k), n = v.plane.normal;
            const { faces, edges } = known(v.solid);
            for (const e of edges) {
                if (e.type !== 'circle' || !e.closed || Math.abs(dot(e.axis, n)) < 1 - 1e-6) continue;
                const c = v._flat(e.center), big = Math.max(...edges.filter((k) => k.type === 'circle' && k.closed && Math.abs(dot(k.axis, n)) > 1 - 1e-6 && dist(v._flat(k.center), c) < 1e-6).map((k) => k.radius));
                if (!once(c.map(r3).join())) continue;
                const p = v._sheet(c), r = big * v.scale + 2;
                line([p[0] - r, p[1]], [p[0] + r, p[1]], 'center');
                line([p[0], p[1] - r], [p[0], p[1] + r], 'center');
            }
            for (const f of faces) {
                if (f.type !== 'cylinder' && f.type !== 'cone') continue;
                const d = [dot(f.axis, v.plane.x), dot(f.axis, v.plane.y)];
                if (Math.hypot(d[0], d[1]) < 1 - 1e-6) continue;
                const round = edges.filter((e) => e.closed && e.faces.includes(f.id));
                if (!round.length) continue;
                const o = v._flat(f.origin), at = round.map((e) => dot(sub(e.mid, f.origin), f.axis)), more = 2 / v.scale;
                const a = mix(o, d, Math.min(...at) - more), b = mix(o, d, Math.max(...at) + more);
                if (once([a, b].flat().map(r3).join())) line(v._sheet(a), v._sheet(b), 'center');
            }
            // Threads that are said: the other diameter, as a thin line.
            for (const t of v.solid.threads) {
                const r = (t.internal ? t.major : t.minor) / 2, facing = dot(t.axis, n);
                if (Math.abs(facing) > 1 - 1e-6) {
                    if (facing > 0 && t.internal) continue; // seen from behind
                    const c = v._sheet(v._flat(t.origin)), k = r * v.scale, a = 0.1, b = a - 1.5 * Math.PI;
                    if (edge && dist(c, edge.c) + k > edge.r) continue;
                    path(`M${pt([c[0] + k * Math.cos(a), c[1] + k * Math.sin(a)])} A${r3(k)} ${r3(k)} 0 1 0 ${pt([c[0] + k * Math.cos(b), c[1] + k * Math.sin(b)])}`, 'thin');
                } else if (Math.abs(facing) < 1e-6) {
                    const d = unit2([dot(t.axis, v.plane.x), dot(t.axis, v.plane.y)]), o = v._flat(t.origin), s = [-d[1], d[0]], cls = t.internal && !v.cut ? 'hidden' : 'thin';
                    for (const k of [r, -r]) line(v._sheet(mix(o, s, k)), v._sheet(mix(mix(o, s, k), d, t.length)), cls);
                    line(v._sheet(mix(mix(o, s, t.major / 2), d, t.length)), v._sheet(mix(mix(o, s, -t.major / 2), d, t.length)), cls);
                }
            }
            if (v.label) text([v.at[0], v.at[1] + v.size[1] / 2 + 9], v.scale === this.scale ? v.label : `${v.label} (${this._ratio(v.scale)})`, { size: this.textHeight * 1.3 });
        }
        _hatch(v, line) {
            // Lines at 45 degrees on the paper, inside by the crossings rule.
            const s2 = Math.SQRT1_2, gap = v.hatch, segs = [];
            for (const o of v.cut)
                for (const ring of o.rings)
                    for (const s of ring) {
                        const p = [];
                        if (s.k === 0) p.push(s.a, s.b);
                        else if (s.k === 2) p.push(...s.p);
                        else {
                            const a = Math.atan2(s.a[1] - s.c[1], s.a[0] - s.c[0]), r = dist(s.a, s.c), n = Math.max(2, Math.ceil(Math.abs(s.sweep) / 0.05));
                            for (let i = 0; i <= n; i++) p.push([s.c[0] + r * Math.cos(a + (s.sweep * i) / n), s.c[1] + r * Math.sin(a + (s.sweep * i) / n)]);
                        }
                        const q = p.map((k) => v._sheet(k)).map((k) => [(k[0] + k[1]) * s2, (k[1] - k[0]) * s2]);
                        for (let i = 0; i + 1 < q.length; i++) segs.push([q[i], q[i + 1]]);
                    }
            const lo = Math.min(...segs.map((k) => Math.min(k[0][0], k[1][0]))), hi = Math.max(...segs.map((k) => Math.max(k[0][0], k[1][0])));
            for (let i = Math.ceil(lo / gap); i * gap < hi; i++) {
                const u = i * gap + 1e-7, at = [];
                for (const [a, b] of segs) if (a[0] > u !== b[0] > u) at.push(a[1] + ((b[1] - a[1]) * (u - a[0])) / (b[0] - a[0]));
                at.sort((a, b) => a - b);
                for (let k = 0; k + 1 < at.length; k += 2) line([(u - at[k]) * s2, (u + at[k]) * s2], [(u - at[k + 1]) * s2, (u + at[k + 1]) * s2], 'thin');
            }
        }
        _ratio(s) { return s >= 1 ? `${+s.toFixed(3)}:1` : `1:${+(1 / s).toFixed(3)}`; }
        _frame({ line, text, out }) {
            const [w, tall] = this.size, m = this.margin, h = this.textHeight;
            out.push(`<rect x="${m}" y="${m}" width="${r3(w - 2 * m)}" height="${r3(tall - 2 * m)}" fill="none" stroke="#000" stroke-width="0.7"/>`);
            const t = this.title, rows = [
                [['Title', t.name || 'Part'], ['Drawing no.', t.number || '']],
                [['Material', t.material || ''], ['Finish', t.finish || '']],
                [['General tolerance', t.tolerance || 'ISO 2768-m'], ['Scale', this.scale ? this._ratio(this.scale) : '']],
                [['Drawn by', t.author || ''], ['Date', t.date || '']],
                [['Units', 'mm'], ['Sheet', t.sheet || `${this.third ? 'Third' : 'First'} angle`]],
            ];
            const bw = Math.min(150, w - 2 * m), rh = 8, x = w - m - bw, y = tall - m - rows.length * rh;
            out.push(`<rect x="${r3(x)}" y="${r3(y)}" width="${r3(bw)}" height="${r3(rows.length * rh)}" fill="#fff" stroke="#000" stroke-width="0.5"/>`);
            rows.forEach((row, i) => {
                if (i) line([x, y + i * rh], [x + bw, y + i * rh], 'thin');
                row.forEach(([k, v], j) => {
                    const cx = x + j * bw * 0.6;
                    text([cx + 1.2, y + i * rh + 2.6], k, { anchor: 'start', size: 2 });
                    text([cx + 1.2, y + i * rh + 6.8], v, { anchor: 'start', size: i ? h * 0.9 : h * 1.1 });
                });
            });
            line([x + bw * 0.6, y], [x + bw * 0.6, y + rows.length * rh], 'thin');
        }

        /** Through bro.pdf.print: bytes, or with a path where they were written. */
        pdf(path) {
            const doc = globalThis.document;
            if (!doc || !doc.body) throw new Error('CadDrawing.pdf: there is no document to print from; use svg()');
            const holder = doc.createElement('div');
            holder.style.width = `${this.size[0]}mm`;
            holder.style.height = `${this.size[1]}mm`;
            holder.innerHTML = this.svg();
            doc.body.appendChild(holder);
            try {
                return globalThis.bro.pdf.print(holder, { size: `${this.size[0]}mm ${this.size[1]}mm`, margins: 0, title: this.title.name || 'Part', ...(path ? { path } : {}) });
            } finally {
                holder.remove();
            }
        }
        /** An .svg or a .pdf. */
        write(path) {
            if (/\.pdf$/i.test(path)) return this.pdf(path);
            N.writeFile(path, this.svg());
            return path;
        }
    }

    globalThis.bro.cad.drawing = (solid, options) => new CadDrawing(solid, options);
    globalThis.bro.cad.CadDrawing = CadDrawing;
    globalThis.bro.cad.CadView = CadView;
})();
