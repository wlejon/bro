// Frames written as a Lottie file. What was drawn at each frame (read by
// js/lottie_record.js) is followed from one to the next, and what changes gets
// the fewest keyframes with straight lines between that stay true to it.
//
// A frame is a list of items, the bottom one first:
//   { id, name, kind: 'shape' | 'text' | 'image', matrix: [a, b, c, d, e, f],
//     alpha, blend, clips: [{ contours, evenOdd }] in the animation's space,
//     contours: [{ closed, v, i, o }] with controls relative to their vertex,
//     fill, stroke: { color: [r, g, b, a] } or { gradient }, evenOdd,
//     strokeWidth, cap, join, miter, dash, dashOffset, strokeFirst,
//     text: { string, family, size, weight, italic, align, spacing },
//     image: { src, width, height } }
// `id` is the same for the same thing in every frame.
(function () {
    'use strict';

    const N = globalThis.__bro_lottie;
    const round = (v) => Math.round(v * 1000) / 1000 + 0;

    // --- Matrices --------------------------------------------------------------

    const times = (p, q) => [p[0] * q[0] + p[2] * q[1], p[1] * q[0] + p[3] * q[1],
        p[0] * q[2] + p[2] * q[3], p[1] * q[2] + p[3] * q[3],
        p[0] * q[4] + p[2] * q[5] + p[4], p[1] * q[4] + p[3] * q[5] + p[5]];
    const map = (m, x, y) => [m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]];
    function inverse(m) {
        const d = m[0] * m[3] - m[1] * m[2];
        if (!d || !Number.isFinite(d)) return null;
        return [m[3] / d, -m[1] / d, -m[2] / d, m[0] / d, (m[2] * m[5] - m[3] * m[4]) / d, (m[1] * m[4] - m[0] * m[5]) / d];
    }
    // A turn and two scales, or null for one that slants or flattens.
    function parts(m) {
        const w = Math.hypot(m[0], m[1]), h = Math.hypot(m[2], m[3]);
        if (w < 1e-6 || h < 1e-6 || Math.abs(m[0] * m[2] + m[1] * m[3]) > 1e-4 * w * h) return null;
        const flipped = m[0] * m[3] - m[1] * m[2] < 0;
        return { x: m[4], y: m[5], turn: Math.atan2(m[1], m[0]) * 180 / Math.PI, w: w * 100, h: (flipped ? -h : h) * 100 };
    }

    // --- Contours --------------------------------------------------------------

    // Of absolute M, L, C and Z, as getPathData({ normalize: true }) gives them.
    function contoursOf(segments) {
        const out = [];
        let c = null, start = [0, 0], at = [0, 0];
        const open = () => {
            if (!c) out.push(c = { closed: false, v: [at], i: [[0, 0]], o: [[0, 0]] });
        };
        for (const { type, values: n } of segments) {
            if (type === 'M') {
                c = null;
                start = at = [n[0], n[1]];
            } else if (type === 'L' || type === 'C') {
                open();
                const to = n.slice(-2);
                if (type === 'C') c.o[c.o.length - 1] = [n[0] - at[0], n[1] - at[1]];
                c.v.push(to);
                c.i.push(type === 'C' ? [n[2] - to[0], n[3] - to[1]] : [0, 0]);
                c.o.push([0, 0]);
                at = to;
            } else if (type === 'Z') {
                if (c) {
                    const last = c.v.length - 1;
                    if (last > 0 && Math.hypot(at[0] - start[0], at[1] - start[1]) < 1e-4) {
                        c.i[0] = c.i[last];
                        c.v.pop();
                        c.i.pop();
                        c.o.pop();
                    }
                    c.closed = true;
                }
                c = null;
                at = start;
            }
        }
        return out;
    }
    function moved(contours, m) {
        const way = ([x, y]) => [m[0] * x + m[2] * y, m[1] * x + m[3] * y];
        return contours.map((c) => ({ closed: c.closed, v: c.v.map(([x, y]) => map(m, x, y)), i: c.i.map(way), o: c.o.map(way) }));
    }
    const flat = (c) => [].concat(...c.v, ...c.i, ...c.o);
    function unflat(n, closed) {
        const count = n.length / 6;
        const pairs = (from) => Array.from({ length: count }, (_, k) => [round(n[(from + k) * 2]), round(n[(from + k) * 2 + 1])]);
        return { v: pairs(0), i: pairs(count), o: pairs(count * 2), c: closed };
    }

    // --- Values over time --------------------------------------------------------

    // The frames that have to be keys for lines between them to come within
    // `slack` of every one.
    function keysFor(values, slack) {
        const keys = [0];
        const last = values.length - 1;
        while (keys[keys.length - 1] < last) {
            const from = keys[keys.length - 1];
            let to = from + 1;
            const fits = (end) => {
                const a = values[from], b = values[end];
                for (let k = from + 1; k < end; k++) {
                    const t = (k - from) / (end - from);
                    for (let d = 0; d < a.length; d++) {
                        if (Math.abs(a[d] + (b[d] - a[d]) * t - values[k][d]) > slack) return false;
                    }
                }
                return true;
            };
            while (to < last && to - from < 120 && fits(to + 1)) to++;
            keys.push(to);
        }
        return keys;
    }
    // A Lottie property of what `values` has for each frame from `first` on.
    function property(values, first, slack, shown = (v) => (v.length === 1 ? round(v[0]) : v.map(round)), keyed = (v) => [].concat(shown(v))) {
        const still = values.every((v) => v.every((n, d) => Math.abs(n - values[0][d]) <= slack));
        if (still) return { a: 0, k: shown(values[0]) };
        const keys = keysFor(values, slack);
        return {
            a: 1,
            k: keys.map((at, i) => {
                const key = { t: first + at, s: keyed(values[at]) };
                if (i + 1 < keys.length) {
                    key.o = { x: [0], y: [0] };
                    key.i = { x: [1], y: [1] };
                }
                return key;
            }),
        };
    }
    const pathProperty = (list, first, slack) => property(list.map(flat), first, slack,
        (v) => unflat(v, list[0].closed), (v) => [unflat(v, list[0].closed)]);

    // --- Layers ------------------------------------------------------------------

    const BLENDS = ['normal', 'multiply', 'screen', 'overlay', 'darken', 'lighten', 'color-dodge', 'color-burn', 'hard-light',
        'soft-light', 'difference', 'exclusion', 'hue', 'saturation', 'color', 'luminosity', 'lighter'];
    const FIXED = (k) => ({ a: 0, k });

    const topology = (contours) => contours.map((c) => c.v.length + (c.closed ? 'c' : 'o')).join();
    const paintKind = (p) => (!p ? '-' : p.gradient ? p.gradient.kind + p.gradient.stops.length : 'c');
    // What has to stay the same for one layer to go on.
    function sameness(it) {
        return JSON.stringify([it.kind, it.blend, (it.clips || []).map((c) => [topology(c.contours), c.evenOdd]),
            it.kind === 'shape' ? [topology(it.contours), paintKind(it.fill), paintKind(it.stroke), it.evenOdd, it.cap, it.join,
                it.miter, (it.dash || []).length, it.strokeFirst, parts(it.matrix) !== null] : it.text || it.image]);
    }

    function transform(run, first) {
        const list = run.map((it) => parts(it.matrix));
        let turned = list[0].turn;
        for (const p of list) {    // the short way round
            p.turn += Math.round((turned - p.turn) / 360) * 360;
            turned = p.turn;
        }
        return {
            a: FIXED([0, 0]),
            p: property(list.map((p) => [p.x, p.y]), first, 0.02),
            s: property(list.map((p) => [p.w, p.h]), first, 0.02),
            r: property(list.map((p) => [p.turn]), first, 0.02),
        };
    }

    function paints(run, first, key, note) {
        const list = run.map((it) => it[key]);
        const one = list[0], stroked = key === 'stroke';
        const out = { ty: stroked ? 'st' : 'fl', nm: key };
        if (one.gradient) {
            out.ty = stroked ? 'gs' : 'gf';
            out.t = one.gradient.kind === 'radial' ? 2 : 1;
            const n = one.gradient.stops.length;
            const clear = list.some((p) => p.gradient.stops.some((s) => s.color[3] < 1));
            out.g = {
                p: n,
                k: property(list.map((p) => [].concat(...p.gradient.stops.map((s) => [s.at, ...s.color.slice(0, 3)]),
                    ...(clear ? p.gradient.stops.map((s) => [s.at, s.color[3]]) : []))), first, 0.003),
            };
            out.s = property(list.map((p) => p.gradient.from), first, 0.02);
            out.e = property(list.map((p) => p.gradient.to), first, 0.02);
            if (out.t === 2) {
                const focus = one.gradient.focus || [0, 0];    // how far off the centre, in hundredths, and which way
                out.h = FIXED(round(focus[0]));
                out.a = FIXED(round(focus[1]));
                if (list.some((p) => (p.gradient.focus || [0, 0]).join() !== focus.join())) note('the focus of a gradient that moves');
            }
            out.o = property(list.map((p) => [(p.alpha === undefined ? 1 : p.alpha) * 100]), first, 0.2);
        } else {
            out.c = property(list.map((p) => p.color.slice(0, 3)), first, 0.003, (v) => [...v.map(round), 1]);
            out.o = property(list.map((p) => [p.color[3] * 100]), first, 0.2);
        }
        if (!stroked) {
            out.r = run[0].evenOdd ? 2 : 1;
            return out;
        }
        out.w = property(run.map((it) => [it.strokeWidth]), first, 0.01);
        out.lc = { butt: 1, round: 2, square: 3 }[run[0].cap] || 1;
        out.lj = { miter: 1, round: 2, bevel: 3 }[run[0].join] || 1;
        out.ml = run[0].miter || 4;
        const dash = run[0].dash || [];
        if (dash.length) {
            out.d = dash.map((_, i) => ({ n: i % 2 ? 'g' : 'd', v: property(run.map((it) => [it.dash[i]]), first, 0.01) }));
            out.d.push({ n: 'o', v: property(run.map((it) => [it.dashOffset || 0]), first, 0.01) });
        }
        return out;
    }

    function shapes(given, first, note) {
        // What slants has its matrix worked into its points.
        const run = parts(given[0].matrix) ? given : given.map((it) => {
            const m = it.matrix, grown = Math.sqrt(Math.abs(m[0] * m[3] - m[1] * m[2]));
            const paint = (p) => (p && p.gradient
                ? { ...p, gradient: { ...p.gradient, from: map(m, ...p.gradient.from), to: map(m, ...p.gradient.to) } } : p);
            return {
                ...it, matrix: [1, 0, 0, 1, 0, 0], contours: moved(it.contours, m), fill: paint(it.fill), stroke: paint(it.stroke),
                strokeWidth: it.strokeWidth * grown, dash: (it.dash || []).map((v) => v * grown), dashOffset: (it.dashOffset || 0) * grown,
            };
        });
        const items = run[0].contours.map((c, i) => ({
            ty: 'sh', nm: 'path', ks: pathProperty(run.map((it) => it.contours[i]), first, 0.02),
        }));
        const own = [];
        if (run[0].stroke) own.push(paints(run, first, 'stroke', note));
        if (run[0].fill) own.push(paints(run, first, 'fill', note));
        if (run[0].strokeFirst) own.reverse();    // the first listed is on top
        const at = transform(run, first);
        return [{ ty: 'gr', nm: run[0].name || 'shape', it: [...items, ...own, { ty: 'tr', ...at, o: FIXED(100) }] }];
    }

    function masks(run, first, note) {
        const out = [];
        (run[0].clips || []).forEach((clip, n) => {
            if (n && clip.contours.length > 1) note('a clip of several parts within another');
            clip.contours.forEach((c, k) => {
                out.push({
                    inv: false, nm: 'clip', mode: n ? 'i' : k && clip.evenOdd ? 'f' : 'a', cl: c.closed,
                    pt: pathProperty(run.map((it) => it.clips[n].contours[k]).map((x) => ({ ...x, closed: true })), first, 0.02),
                    o: FIXED(100), x: FIXED(0),
                });
            });
        });
        return out;
    }

    function write(frames, { width, height, frameRate, name, note }) {
        // Everything that was drawn, in an order all frames agree with.
        const order = [], seen = new Map();
        frames.forEach((items, f) => {
            let after = -1;
            for (const it of items) {
                let list = seen.get(it.id);
                if (!list) {
                    seen.set(it.id, list = []);
                    order.splice(after + 1, 0, it.id);
                }
                list[f] = it;
                after = Math.max(after, order.indexOf(it.id));
            }
        });

        const layers = [], assets = [], fonts = new Map();
        const layer = (run, first) => {
            const it = run[0];
            const l = {
                ddd: 0, ind: 0, nm: it.name || it.kind, sr: 1, st: 0, ip: first, op: first + run.length, bm: Math.max(0, BLENDS.indexOf(it.blend || 'normal')),
                ks: { a: FIXED([0, 0, 0]), p: FIXED([0, 0, 0]), s: FIXED([100, 100, 100]), r: FIXED(0) },
            };
            if (it.kind === 'shape') {
                l.ty = 4;
                l.shapes = shapes(run, first, note);
            } else {
                if (run.some((x) => !parts(x.matrix))) {
                    note(it.kind === 'text' ? 'text that slants' : 'an image that slants');
                    return;
                }
                l.ks = transform(run, first);
            }
            if (it.kind === 'text') {
                const t = it.text, style = [t.weight >= 600 ? 'Bold' : t.weight <= 300 ? 'Light' : '', t.italic ? 'Italic' : ''].join(' ').trim() || 'Regular';
                const font = t.family.replace(/\s+/g, '') + '-' + t.weight + (t.italic ? 'i' : '');
                fonts.set(font, { fName: font, fFamily: t.family, fStyle: style, fWeight: String(t.weight), ascent: 75 });
                const docs = [];
                let was = '';
                run.forEach((x, i) => {
                    const c = (x.fill && x.fill.color) || [0, 0, 0, 1];
                    const now = c.map((v) => v.toFixed(2)).join();
                    if (now === was) return;
                    was = now;
                    docs.push({
                        t: first + i,
                        s: { t: t.string, f: font, s: round(t.size), j: { left: 0, right: 1, center: 2 }[t.align] || 0, tr: round((t.spacing || 0) / t.size * 1000),
                            lh: round(t.size * 1.2), ls: 0, fc: c.slice(0, 3).map(round) },
                    });
                });
                l.ty = 5;
                l.t = { d: { k: docs }, p: {}, m: { g: 1, a: FIXED([0, 0]) }, a: [] };
            } else if (it.kind === 'image') {
                let asset = assets.find((a) => a.p === it.image.src);
                if (!asset) {
                    asset = { id: 'image_' + assets.length, w: it.image.width, h: it.image.height, u: '', p: it.image.src, e: it.image.src.startsWith('data:') ? 1 : 0 };
                    assets.push(asset);
                }
                l.ty = 2;
                l.refId = asset.id;
            }
            const alphaOf = (x) => (x.alpha === undefined ? 1 : x.alpha) * (x.kind === 'text' && x.fill && x.fill.color ? x.fill.color[3] : 1) * 100;
            l.ks.o = property(run.map((x) => [alphaOf(x)]), first, 0.2);
            const clips = masks(run, first, note);
            if (clips.length) {
                l.hasMask = true;
                // A mask lies in its layer's space.
                if (it.kind !== 'shape') note('a clip on text or an image');
                else l.masksProperties = clips;
            }
            layers.push(l);
        };
        for (const id of order) {
            const list = seen.get(id);
            let run = [], kind = '';
            for (let f = 0; f <= frames.length; f++) {
                const it = list[f];
                const now = it ? sameness(it) : '';
                if (run.length && now !== kind) {
                    layer(run, f - run.length);
                    run = [];
                }
                kind = now;
                if (it) run.push(it);
            }
        }
        layers.reverse();    // the first listed is on top
        layers.forEach((l, i) => { l.ind = i + 1; });

        const data = {
            v: '5.9.0', nm: name || 'bro', fr: frameRate, ip: 0, op: Math.max(1, frames.length), w: Math.round(width), h: Math.round(height),
            ddd: 0, assets, layers, markers: [],
        };
        if (fonts.size) data.fonts = { list: [...fonts.values()] };
        return data;
    }

    N._write = { write, times, map, inverse, parts, contoursOf, moved, BLENDS };
})();
