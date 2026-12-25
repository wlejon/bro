// What stands about the notes of an engraved line (score_engrave.js): dynamics,
// words, lyrics, chord symbols, pedals, endings, bar lines, braces. Then the
// finished pages as SVG or on a canvas, and a cursor that follows the playing.
(function () {
'use strict';
const K = globalThis.__bro_score;
const { textWidth, GLYPHS, DYNAMIC_LETTERS } = K;
const f2 = (v) => Math.round(v * 100) / 100;

/** Where a time is in a line: a place in a bar of it, or the line's ends. */
function placeIn(sys, b, at) {
    if (b < sys.from) return sys.music - 0.8;
    if (b >= sys.to) return sys.width;
    const bar = sys.bars[b - sys.from], t = at.valueOf(), c = bar.cols;
    let i = 0;
    while (i + 1 < c.length && c[i + 1].t <= t + 1e-9) i++;
    const next = i + 1 < c.length ? c[i + 1] : { t: c[i].t + c[i].next, x: bar.x1 };
    return c[i].x + (next.x - c[i].x) * Math.max(0, Math.min(1, (t - c[i].t) / (next.t - c[i].t || 1)));
}

function engraveMarks(en, d, sys, s, stacks) {
    const { score } = en, { part, si } = s, sung = stacks.some((k) => k.heads.length && k.e.lyrics && k.e.lyrics.length);
    const inside = (b) => b >= sys.from && b < sys.to;
    const every = (kind, f) => part.bars.forEach((bar, b) => { for (const m of bar.marks) if (m.kind === kind && (m.staff || 0) === si) f(m, b); });
    // A mark that runs from one place to another, as far as it is in this line.
    const run = (m, b) => {
        const e = m.end || { bar: b, at: score.bars[b].length };
        if (b >= sys.to || e.bar < sys.from || e.bar === sys.from && e.at.n === 0 && b < sys.from) return null;
        return { x0: placeIn(sys, b, m.at), x1: e.bar === sys.to && e.at.n === 0 ? sys.width - 0.5 : placeIn(sys, e.bar, e.at), opens: inside(b), closes: e.bar < sys.to || e.bar === sys.to && e.at.n === 0 };
    };

    // ---- octave lines
    every('octave', (m, b) => {
        const r = run(m, b);
        if (!r) return;
        const up = m.shift > 0, x1 = Math.max(r.x0 + 2, r.x1 - 0.4), y = up ? Math.min(-1, d.sky.above(r.x0, x1) - 0.8) : Math.max(5, d.sky.below(r.x0, x1) + 1.6);
        const label = Math.abs(m.shift) === 2 ? '15ma' : up ? '8va' : '8vb', w = textWidth(label, 1.9) + 0.4;
        d.text(r.opens ? label : `(${label})`, r.x0 - 0.2, y + 0.4, 1.9, 'bi');
        for (let x = r.x0 + w + (r.opens ? 0 : 0.8); x < x1; x += 1.1) d.line(x, y, Math.min(x1, x + 0.6), y, 0.12);
        if (r.closes) d.line(x1, y, x1, y + (up ? 1 : -1), 0.12);
        d.sky.add(r.x0, x1, y - 1.1, y + 0.5);
    });

    // ---- loudness, on one line where it can be
    const loud = [];
    every('dynamic', (m, b) => { if (inside(b)) loud.push({ x: placeIn(sys, b, m.at), m }); });
    every('wedge', (m, b) => { const r = run(m, b); if (r) loud.push(Object.assign({ m, wedge: true, x: r.x0 }, r)); });
    if (loud.length) {
        const width = (v) => v.split('').reduce((w, c) => w + (DYNAMIC_LETTERS[c] || ['', 0.9])[1], 0);
        for (const q of loud) if (!q.wedge) { const w = width(q.m.value); q.x0 = q.x - 0.4; q.x1 = q.x0 + w; }
        for (const q of loud) if (q.wedge) for (const o of loud) if (!o.wedge) {
            // A hairpin makes room for the letters at its ends.
            if (o.x0 <= q.x0 + 0.6 && o.x1 > q.x0) q.x0 = o.x1 + 0.4;
            if (o.x0 < q.x1 + 0.5 && o.x1 >= q.x1 - 0.5 && o.x0 > q.x0) q.x1 = o.x0 - 0.4;
        }
        const up = sung;
        const level = loud.map((q) => (up ? Math.min(-1.2, d.sky.above(q.x0, q.x1) - 1.3) : Math.max(6.2, d.sky.below(q.x0, q.x1) + 1.7)));
        // Near neighbours share a height.
        const order = loud.map((q, i) => i).sort((a, b) => loud[a].x0 - loud[b].x0);
        for (let pass = 0; pass < 2; pass++) for (let i = 1; i < order.length; i++) {
            const a = order[i - 1], b = order[i];
            if (loud[b].x0 - loud[a].x1 < 3) level[a] = level[b] = up ? Math.min(level[a], level[b]) : Math.max(level[a], level[b]);
        }
        loud.forEach((q, i) => {
            const y = level[i];
            if (q.wedge) {
                const x1 = Math.max(q.x0 + 1.2, q.x1), grow = q.m.type === 'crescendo', a = grow ? (q.opens ? 0 : 0.25) : 0.6, b = grow ? 0.6 : q.closes ? 0 : 0.25;
                d.line(q.x0, y - 0.4 - a, x1, y - 0.4 - b, 0.13);
                d.line(q.x0, y - 0.4 + a, x1, y - 0.4 + b, 0.13);
                d.sky.add(q.x0, x1, y - 1.1, y + 0.3);
                return;
            }
            let x = q.x0 + 0.1;
            for (const c of q.m.value) { const g = DYNAMIC_LETTERS[c]; if (!g) continue; d.g(g[0], x, y, 1); x += g[1]; }
            d.sky.add(q.x0, q.x1, y - 1.7, y + 0.7);
        });
    }

    if (sung) lyrics(en, d, sys, s, stacks);

    every('pedal', (m, b) => {
        const r = run(m, b);
        if (!r) return;
        const y = Math.max(7, d.sky.below(r.x0, r.x1) + 2.2), x1 = r.x1 - 0.3;
        let x = r.x0 - 0.3;
        if (r.opens) { d.g('keyboardPedalPed', x, y, 0.85); x += 3; }
        if (x1 > x) d.line(x, y, x1, y, 0.12);
        if (r.closes) d.line(Math.max(x, x1), y, Math.max(x, x1), y - 0.8, 0.12);
        d.sky.add(r.x0 - 0.3, x1, y - 1.8, y + 0.2);
    });

    const over = (x0, w, size, draw, gap) => { const y = Math.min(-1, d.sky.above(x0, x0 + w) - (gap === undefined ? 0.6 : gap)); draw(y); d.sky.add(x0, x0 + w, y - size * 0.8, y + size * 0.22); };
    every('words', (m, b) => { if (inside(b)) { const x = placeIn(sys, b, m.at) - 0.3; over(x, textWidth(m.text, 2), 2, (y) => d.text(m.text, x, y, 2, 'i')); } });

    if (si === 0) {
        // Chord symbols stand on one line.
        const list = [];
        for (let b = sys.from; b < sys.to; b++) for (const c of part.bars[b].chords) { const shown = s.back ? moved(c, s.back) : c.text; list.push({ x: placeIn(sys, b, c.at) - 0.1, text: shown.replace(/(?<=^|\/)([A-G])b/g, '$1\u266d').replace(/#/g, '\u266f').replace(/b(?=\d)/g, '\u266d') }); }
        if (list.length) {
            const y = Math.min(-1.6, ...list.map((c) => d.sky.above(c.x, c.x + textWidth(c.text, 2)) - 0.8));
            for (const c of list) { d.text(c.text, c.x, y, 2.05, 'b'); d.sky.add(c.x, c.x + textWidth(c.text, 2.05), y - 1.8, y + 0.4); }
        }
    }
    if (s.index === 0) above(en, d, sys, over);
}
function moved(c, by) {
    const n = (v) => { const x = K.shiftNote(Object.assign({ octave: 4 }, v), by); return x.step + K.accidentalText(x.alter); };
    return `${n(c.root)}${c.kind}${c.bass ? `/${n(c.bass)}` : ''}`;
}

// What is said once for the whole line, over its first staff.
function above(en, d, sys, over) {
    const { score, o } = en;
    // Endings: bars that follow with the same numbers are one bracket.
    for (let b = sys.from; b < sys.to; b++) {
        const e = score.bars[b].ending, same = (x) => score.bars[x] && score.bars[x].ending && score.bars[x].ending.join() === (e || []).join();
        if (!e || b > sys.from && same(b - 1)) continue;
        let z = b;
        while (z + 1 < sys.to && same(z + 1)) z++;
        const x0 = sys.bars[b - sys.from].x0 + 0.3, x1 = sys.bars[z - sys.from].x1 - 0.3, y = Math.min(-2.4, d.sky.above(x0, x1) - 2.2);
        d.line(x0, y, x1, y, 0.14);
        if (!same(b - 1)) { d.line(x0, y, x0, y + 1.8, 0.14); d.text(`${e.join(', ')}.`, x0 + 0.5, y + 1.7, 1.8, 'b'); }
        if (!same(z + 1) && score.bars[z].repeatEnd) d.line(x1, y, x1, y + 1.8, 0.14);
        d.sky.add(x0, x1, y, y + 1.9);
    }
    for (let b = sys.from; b < sys.to; b++) for (const m of score.bars[b].marks) {
        const x = placeIn(sys, b, m.at) - 0.6, bar = sys.bars[b - sys.from];
        if (m.kind === 'segno' || m.kind === 'coda') over(x, 2, 2.8, (y) => d.g(m.kind, x + 1, y, 0.9));
        else if (m.kind === 'rehearsal') {
            const w = textWidth(m.text, 2.3, true) + 0.8;
            over(bar.x0, w, 2.8, (y) => { d.text(m.text, bar.x0 + w / 2, y - 0.3, 2.3, 'b', 'middle'); for (const [p, q, r, t] of [[0, -2.4, w, -2.4], [0, 0.3, w, 0.3], [0, -2.4, 0, 0.3], [w, -2.4, w, 0.3]]) d.line(bar.x0 + p, y + q, bar.x0 + r, y + t, 0.13); }, 0.9);
        } else {
            const text = m.text || { dc: 'D.C.', ds: 'D.S.', fine: 'Fine', tocoda: 'To Coda' }[m.kind] || m.kind, w = textWidth(text, 2.1, true);
            over(bar.x1 - w, w, 2.1, (y) => d.text(text, bar.x1, y, 2.1, 'bi', 'end'));
        }
    }
    for (let b = sys.from; b < sys.to; b++) for (const t of score.bars[b].tempos) {
        const x = b === sys.from && t.at.n === 0 ? sys.x0 + 0.4 : placeIn(sys, b, t.at) - 0.4, name = t.text ? `${t.text} ` : '', w = textWidth(name, 2.2, true);
        over(x, w + 7, 2.8, (y) => {
            if (name) d.text(name, x, y, 2.2, 'b');
            if (t.hidden) return;
            const u = K.writtenAs(t.unit) || { base: 4, dots: 0 }, z = 0.68, h = x + w + (name ? 0.7 : 0), head = u.base >= 4 ? 'noteheadBlack' : u.base === 2 ? 'noteheadHalf' : 'noteheadWhole';
            d.g(head, h, y - 0.35, z);
            const stem = h + en.m.width(head) * z - 0.05;
            if (u.base >= 2) d.line(stem, y - 0.45, stem, y - 2.6, 0.1);
            if (u.base >= 8) d.g('flag8thUp', stem, y - 2.6, z);
            for (let i = 0; i < u.dots; i++) d.g('augmentationDot', h + 1.05 + i * 0.4 + (u.base >= 8 ? 0.4 : 0), y - 0.35, z);
            d.text(`= ${Math.round(t.bpm * 10) / 10}`, h + 1.5 + u.dots * 0.4 + (u.base >= 8 ? 0.4 : 0), y, 2, '');
        }, 1);
    }
    if (o.barNumbers && score.bars[sys.from].number > 1) d.text(score.bars[sys.from].number, sys.x0, Math.min(-1, d.sky.above(sys.x0, sys.x0 + 1.5) - 0.4), 1.5, 'i');
}

function lyrics(en, d, sys, s, stacks) {
    const list = stacks.filter((k) => k.heads.length && k.e.lyrics && k.e.lyrics.length);
    const verses = Math.max(...list.flatMap((k) => k.e.lyrics.map((l) => l.verse)));
    const base = Math.max(6.6, d.sky.below(sys.music, sys.width) + 2.1);
    for (let v = 1; v <= verses; v++) {
        const y = base + (v - 1) * 2.2, words = [];
        for (const k of list) for (const l of k.e.lyrics) if (l.verse === v) { const w = textWidth(l.text, 1.9), mid = k.x + en.m.width(k.heads[0].glyph) / 2; words.push({ k, l, x0: mid - w / 2, x1: mid + w / 2, mid }); }
        words.sort((a, b) => a.k.time - b.k.time);
        words.forEach((q, i) => {
            d.text(q.l.text, q.mid, y, 1.9, '', 'middle', q.k.id);
            const next = words[i + 1], to = next ? next.x0 : sys.width;
            if (q.l.hyphen && to - q.x1 > 0.5) {
                const count = Math.max(1, Math.floor((to - q.x1) / 9));
                for (let j = 0; j < count; j++) { const x = q.x1 + (to - q.x1) * (j + 0.5) / count; d.line(x - 0.3, y - 0.5, x + 0.3, y - 0.5, 0.14); }
            }
            if (q.l.extend) {
                // As far as the last note it is held over.
                const held = stacks.filter((k) => k.v === q.k.v && k.heads.length && k.time > q.k.time && (!next || k.time < next.k.time)), end = held.length ? held[held.length - 1] : null;
                if (end && end.x + 1.2 > q.x1 + 0.4) d.line(q.x1 + 0.2, y, end.x + 1.2, y, 0.12);
            }
        });
    }
    d.sky.add(sys.music, sys.width, base - 1.5, base + (verses - 1) * 2.2 + 0.5);
}

/** Bar lines, names, braces: what joins the staves of a line. */
function engraveFrame(en, sys) {
    const out = [], { score } = en;
    const box = (x0, y0, x1, y1) => out.push({ k: 'p', pts: [x0, y0, x1, y0, x1, y1, x0, y1] });
    const groups = [];
    sys.staves.forEach((d) => { const g = groups[groups.length - 1]; if (g && g.pi === d.s.pi) g.y1 = d.y + 4; else groups.push({ pi: d.s.pi, part: d.s.part, y0: d.y, y1: d.y + 4 }); });
    // Instruments of one family share their bar lines.
    const family = (g) => { const i = K.INSTRUMENTS[g.part.instrument]; return i && i.family !== 'voice' && i.family !== 'keyboard' ? i.family : null; };
    const joined = [];
    for (const g of groups) { const last = joined[joined.length - 1]; if (last && last.family && last.family === family(g)) { last.y1 = g.y1; last.count++; } else joined.push({ family: family(g), y0: g.y0, y1: g.y1, count: 1 }); }
    const whole = [groups[0].y0, groups[groups.length - 1].y1];
    if (sys.staves.length > 1) box(sys.x0 - 0.06, whole[0], sys.x0 + 0.1, whole[1]);
    const rule = (x, w) => { for (const g of joined) box(x, g.y0 - 0.06, x + w, g.y1 + 0.06); };
    const dots = (x) => { for (const d of sys.staves) for (const y of [1.5, 2.5]) out.push({ k: 'g', name: 'augmentationDot', x, y: d.y + y, scale: 1 }); };
    sys.bars.forEach((bar, i) => {
        const b = score.bars[bar.b], x = bar.x1, next = score.bars[bar.b + 1];
        if (b.repeatStart) { const a = bar.x0 + (i ? 0 : 0.1); rule(a, 0.5); rule(a + 0.9, 0.16); dots(a + 1.22); }
        if (b.repeatEnd) { rule(x - 0.5, 0.5); rule(x - 1.06, 0.16); dots(x - 1.62); }
        else if (b.barline === 'final' || !next && b.barline !== 'none') { rule(x - 0.5, 0.5); rule(x - 1.06, 0.16); }
        else if (b.barline === 'double' || next && !K.sameKey(next.key, b.key)) { rule(x - 0.16, 0.16); rule(x - 0.72, 0.16); }
        else if (!(next && next.repeatStart && i < sys.bars.length - 1)) rule(x - 0.16, 0.16);
    });
    for (const g of groups) {
        const mid = (g.y0 + g.y1) / 2;
        if (g.y1 - g.y0 > 4) out.push({ k: 'brace', x: sys.x0 - 0.35, y0: g.y0, y1: g.y1 });
        const name = sys.number === 0 ? g.part.name : g.part.abbreviation;
        if (en.o.partNames && (groups.length > 1 || score.parts.length > 1) && name) out.push({ k: 't', text: name, x: sys.x0 - (g.y1 - g.y0 > 4 ? 2 : 1), y: mid + 0.6, size: 1.9, style: '', anchor: 'end' });
    }
    for (const g of joined) if (g.count > 1) { box(sys.x0 - 0.75, g.y0 - 0.5, sys.x0 - 0.35, g.y1 + 0.5); box(sys.x0 - 0.75, g.y0 - 0.62, sys.x0 + 0.4, g.y0 - 0.46); box(sys.x0 - 0.75, g.y1 + 0.46, sys.x0 + 0.4, g.y1 + 0.62); }
    return out.map((i) => (i.k === 'brace' ? brace(i) : i));
}
// A brace as one outline of points, thick between its ends and its middle.
function brace({ x, y0, y1 }) {
    const pts = [], back = [], n = 24, mid = (y0 + y1) / 2, half = (y1 - y0) / 2;
    for (let i = 0; i <= n; i++) {
        const t = i / n * 2 - 1, u = Math.abs(t);
        // From the point in the middle, out, and in again to the tips.
        const bend = 1.1 * (u < 0.5 ? 1 - 0.5 * (1 - Math.cos(Math.PI * u * 2)) : 0.5 * (1 - Math.cos(Math.PI * (u - 0.5) * 2)) * -0.35), w = 0.08 + 0.3 * Math.sin(Math.PI * u) ** 1.2;
        const cx = x - 0.35 - bend * 0.85, y = mid + t * half;
        pts.push(cx - w / 2, y);
        back.unshift(cx + w / 2, y);
    }
    return { k: 'p', pts: pts.concat(back) };
}

// ---- the finished pages -----------------------------------------------------------------------

const escape = (t) => String(t).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
// There along the inner edge and back along the outer, thick in the middle.
const curvePoints = (i) => { const [x0, y0, x1, y1, x2, y2, x3, y3] = i.p, t = i.thick * 1.3; return [x0, y0, x1, y1, x2, y2, x3, y3, x2, y2 + t, x1, y1 + t, x0, y0]; };

class Engraving {
    constructor(score, options) {
        const en = new K.Engraver(score, options), made = en.layout();
        this.score = score;
        this.options = en.o;
        this.pages = made.pages;
        this.bars = made.pages.flatMap((p) => p.bars);
        this.lines = made.systems.length;
        this.ids = en.ids;
        this.notes = en.stacks.map((k) => ({ part: k.s.pi, bar: k.b, voice: k.v, index: k.i, at: k.at, event: k.e }));
        this.staves = made.pages.flatMap((p) => p.staves);
        this.engraver = en;
        this.byBar = new Map(this.bars.map((b) => [b.bar, b]));
        this.font = en.m.font;
    }

    /** A page as SVG text. Signs of a note carry data-note, a number into `notes`. */
    svg(page, options) {
        const p = this.pages[page || 0], o = Object.assign({ color: '#000', background: null, textFont: 'Georgia, "Times New Roman", serif' }, options);
        if (!p) throw new RangeError(`bro.score: there is no page ${page}; there are ${this.pages.length}`);
        const out = [`<svg xmlns="http://www.w3.org/2000/svg" width="${p.width}" height="${p.height}" viewBox="0 0 ${p.width} ${p.height}" fill="${escape(o.color)}">`];
        if (o.background) out.push(`<rect width="${p.width}" height="${p.height}" fill="${escape(o.background)}"/>`);
        // Lines and bars without a note go into one path.
        let plain = '';
        for (const i of p.items) {
            const note = i.ref === undefined ? '' : ` data-note="${i.ref}"${i.head === undefined ? '' : ` data-head="${i.head}"`}`;
            if (i.k === 'p') {
                let s = `M${f2(i.pts[0])} ${f2(i.pts[1])}`;
                for (let j = 2; j < i.pts.length; j += 2) s += `L${f2(i.pts[j])} ${f2(i.pts[j + 1])}`;
                if (note) out.push(`<path${note} d="${s}Z"/>`); else plain += `${s}Z`;
            } else if (i.k === 'g') {
                if (this.font) out.push(`<text${note} x="${f2(i.x)}" y="${f2(i.y)}" font-family="${escape(this.font)}" font-size="${f2(i.size * 4)}">&#x${K.SMUFL[i.name].toString(16)};</text>`);
                else out.push(`<path${note} d="${K.glyphPath(i.name, i.x, i.y, i.size)}"/>`);
            } else if (i.k === 'c') {
                const c = curvePoints(i).map(f2);
                out.push(`<path${note} d="M${c[0]} ${c[1]}C${c.slice(2, 8).join(' ')}C${c.slice(8, 14).join(' ')}Z"/>`);
            } else {
                const st = i.style;
                out.push(`<text${note} x="${f2(i.x)}" y="${f2(i.y)}" font-family="${escape(o.textFont)}" font-size="${f2(i.size)}"${st.includes('b') ? ' font-weight="bold"' : ''}${st.includes('i') ? ' font-style="italic"' : ''}${i.anchor !== 'start' ? ` text-anchor="${i.anchor}"` : ''}>${escape(i.text)}</text>`);
            }
        }
        if (plain) out.splice(o.background ? 2 : 1, 0, `<path d="${plain}"/>`);
        out.push('</svg>');
        return out.join('\n');
    }

    /** A page on a canvas's 2D context, at (x, y) and a scale. */
    draw(ctx, page, options) {
        const p = this.pages[page || 0], o = Object.assign({ x: 0, y: 0, scale: 1, color: '#000', textFont: 'Georgia, "Times New Roman", serif', highlight: null, highlightColor: '#c33' }, options);
        if (!p) throw new RangeError(`bro.score: there is no page ${page}; there are ${this.pages.length}`);
        const lit = o.highlight ? new Set(o.highlight) : null;
        ctx.save();
        ctx.translate(o.x, o.y);
        ctx.scale(o.scale, o.scale);
        for (const i of p.items) {
            ctx.fillStyle = lit && lit.has(i.ref) ? o.highlightColor : o.color;
            if (i.k === 't' || i.k === 'g' && this.font) {
                ctx.font = i.k === 'g' ? `${i.size * 4}px ${this.font}` : `${i.style.includes('i') ? 'italic ' : ''}${i.style.includes('b') ? 'bold ' : ''}${i.size}px ${o.textFont}`;
                ctx.textAlign = i.k === 'g' || i.anchor === 'start' ? 'left' : i.anchor === 'middle' ? 'center' : 'right';
                ctx.textBaseline = 'alphabetic';
                ctx.fillText(i.k === 'g' ? String.fromCodePoint(K.SMUFL[i.name]) : i.text, i.x, i.y);
                continue;
            }
            ctx.beginPath();
            if (i.k === 'p') { ctx.moveTo(i.pts[0], i.pts[1]); for (let j = 2; j < i.pts.length; j += 2) ctx.lineTo(i.pts[j], i.pts[j + 1]); ctx.closePath(); }
            else if (i.k === 'c') { const c = curvePoints(i); ctx.moveTo(c[0], c[1]); ctx.bezierCurveTo(...c.slice(2, 8)); ctx.bezierCurveTo(...c.slice(8, 14)); ctx.closePath(); }
            else for (const c of GLYPHS[i.name].d) {
                const X = (v) => i.x + v * i.size, Y = (v) => i.y - v * i.size;
                if (c[0] === 'M') ctx.moveTo(X(c[1]), Y(c[2]));
                else if (c[0] === 'L') ctx.lineTo(X(c[1]), Y(c[2]));
                else if (c[0] === 'C') ctx.bezierCurveTo(X(c[1]), Y(c[2]), X(c[3]), Y(c[4]), X(c[5]), Y(c[6]));
                else ctx.closePath();
            }
            ctx.fill();
        }
        ctx.restore();
        return this;
    }

    /** Where a place in a bar (in quarters) is: {page, x, y, height}. */
    locate(bar, quarter) {
        const b = this.byBar.get(bar);
        if (!b) return null;
        const q = quarter || 0, l = b.places;
        let i = 0;
        while (i + 2 < l.length && l[i + 1][0] <= q + 1e-9) i++;
        const [q0, x0] = l[i], [q1, x1] = l[i + 1];
        return { page: b.page, x: x0 + (x1 - x0) * Math.max(0, Math.min(1, (q - q0) / (q1 - q0 || 1))), y: b.y, height: b.height };
    }
    /** Where a performance is at a time in seconds. */
    at(performance, time) {
        const l = performance.bars;
        if (!l.length) return null;
        let i = 0;
        while (i + 1 < l.length && l[i + 1].time <= time) i++;
        const from = l[i], next = l[i + 1], length = this.score.bars[from.bar].length.valueOf() * 4;
        const end = next ? next.time : performance.timeAt(performance.quarters);
        const place = this.locate(from.bar, length * Math.max(0, Math.min(1, (time - from.time) / (end - from.time || 1))));
        return place && Object.assign(place, { bar: from.bar, order: from.order });
    }
    /** The bar and place in quarters under a point of a page, or null. */
    hit(page, x, y) {
        const b = this.pages[page || 0].bars.find((c) => x >= c.x && x < c.x + c.width && y >= c.y - 30 && y <= c.y + c.height + 30);
        if (!b) return null;
        let i = 0;
        while (i + 2 < b.places.length && b.places[i + 1][1] <= x) i++;
        const at = { bar: b.bar, quarter: b.places[i][0] };
        // The staff nearest, and what a note there would sound.
        let near = null, far = Infinity;
        for (const s of this.pages[page || 0].staves) if (s.system === b.system) { const d = Math.max(s.y - y, y - s.y - s.height, 0); if (d < far) { far = d; near = s; } }
        const en = this.engraver, s = en.staves.find((q) => q.pi === near.part && q.si === near.staff);
        const time = this.score.bars[b.bar].start.valueOf() + at.quarter / 4, clef = en.clefAt(s, time), drums = s.part.percussion;
        let line = Math.round((near.y + near.height - y) / (near.height / 8)) + (drums ? 30 : clef.at - 2 * clef.line);
        for (const o of s.octaves) if (time >= o.from - 1e-9 && time < o.to - 1e-9) line += 7 * o.shift;
        const written = { step: K.STEPS[K.mod(line, 7)], alter: 0, octave: Math.floor(line / 7) };
        if (!drums) written.alter = K.keyAlter(en.keyOf(s, b.bar), written.step) + 0;
        const pitch = drums ? K.drumFromPlace(written) : s.back ? K.shiftNote(written, { steps: -s.back.steps, semitones: -s.back.semitones }) : written;
        return Object.assign(at, { part: near.part, staff: near.staff, pitch: { step: pitch.step, alter: pitch.alter, octave: pitch.octave } });
    }
    /** The note or rest whose sign is under a point, or null: its number in `notes`, and which of a chord's. */
    noteAt(page, x, y) {
        let best = null, far = 1;
        for (const i of this.pages[page || 0].items) {
            if (i.k !== 'g' || i.ref === undefined || !/^(notehead|rest)/.test(i.name)) continue;
            const b = this.engraver.m.box(i.name), cx = i.x + (b[0] + b[2]) / 2 * i.size, cy = i.y - (b[1] + b[3]) / 2 * i.size;
            const d = Math.max(Math.abs(x - cx) / ((b[2] - b[0]) / 2 * i.size + 2), Math.abs(y - cy) / ((b[3] - b[1]) / 2 * i.size + 1));
            if (d < far) { far = d; best = { id: i.ref, note: i.head === undefined ? -1 : i.head }; }
        }
        return best;
    }
    /** Which notes have a sign in a box of a page, as numbers into `notes`. */
    notesIn(page, x0, y0, x1, y1) {
        const out = new Set();
        for (const i of this.pages[page || 0].items) if (i.k === 'g' && i.ref !== undefined && /^(notehead|rest)/.test(i.name)) { const x = i.x + 0.5 * i.size; if (x >= Math.min(x0, x1) && x <= Math.max(x0, x1) && i.y >= Math.min(y0, y1) && i.y <= Math.max(y0, y1)) out.add(i.ref); }
        return [...out];
    }
    /** The numbers in `notes` of what sounds in a performance at a time. */
    sounding(performance, time) {
        const out = [];
        for (const n of performance.notes) { if (n.time > time) break; if (n.time + n.duration > time) { const id = this.ids.get(n.event); if (id !== undefined && !out.includes(id)) out.push(id); } }
        return out;
    }
}

/**
 * The score in an element of the page, with a cursor that goes with a playback:
 * the bar line of the moment, the notes that sound coloured, the line in view,
 * and a click on a bar plays from there.
 */
class ScoreView {
    constructor(element, score, options) {
        const o = this.options = Object.assign({ cursorColor: 'rgba(40, 110, 220, 0.35)', noteColor: '#1c5fd0', color: '#000', background: '#fff', follow: true, seek: true }, options);
        const doc = element.ownerDocument || globalThis.document;
        this.element = element;
        this.engraving = score instanceof Engraving ? score : new Engraving(score, Object.assign({ width: Math.max(300, Math.floor(element.clientWidth || 900)) }, o));
        this.playback = null;
        this.lit = [];
        element.textContent = '';
        this.pages = this.engraving.pages.map((p, i) => {
            const box = doc.createElement('div');
            box.style.cssText = `position:relative;width:${p.width}px;height:${p.height}px`;
            box.innerHTML = this.engraving.svg(i, { color: o.color, background: o.background });
            element.appendChild(box);
            box.addEventListener('click', (e) => this.clicked(i, box, e));
            return box;
        });
        this.cursor = doc.createElement('div');
        this.cursor.style.cssText = `position:absolute;display:none;pointer-events:none;width:3px;border-radius:2px;background:${o.cursorColor}`;
        this.marks = new Map();
        for (const box of this.pages) for (const e of box.querySelectorAll('[data-note]')) { const id = Number(e.getAttribute('data-note')); if (!this.marks.has(id)) this.marks.set(id, []); this.marks.get(id).push(e); }
        if (o.playback) this.follow(o.playback);
    }
    clicked(page, box, e) {
        const r = box.getBoundingClientRect(), at = this.engraving.hit(page, e.clientX - r.left, e.clientY - r.top);
        if (!at) return;
        if (this.options.onclick) this.options.onclick(at);
        if (this.options.seek && this.playback && !this.playback.stopped) {
            const b = this.playback.performance.bars.find((x) => x.bar === at.bar);
            if (b) this.playback.seek(this.playback.performance.timeAt(b.quarter + at.quarter));
        }
    }
    /** Goes with a playback until it stops, or another is followed. */
    follow(playback) {
        this.playback = playback;
        const step = () => {
            if (this.playback !== playback) return;
            if (playback.stopped) { this.show(null); return; }
            this.show(playback.performance, playback.position);
            globalThis.requestAnimationFrame(step);
        };
        step();
        return this;
    }
    /** The cursor at a time of a performance; null puts it away. */
    show(performance, time) {
        const place = performance ? this.engraving.at(performance, time) : null;
        const now = performance ? this.engraving.sounding(performance, time) : [];
        for (const id of this.lit) if (!now.includes(id)) for (const e of this.marks.get(id) || []) e.removeAttribute('fill');
        for (const id of now) if (!this.lit.includes(id)) for (const e of this.marks.get(id) || []) e.setAttribute('fill', this.options.noteColor);
        this.lit = now;
        if (!place) { this.cursor.style.display = 'none'; return; }
        const box = this.pages[place.page], line = `${place.page}/${place.y}`;
        if (this.cursor.parentNode !== box) box.appendChild(this.cursor);
        Object.assign(this.cursor.style, { display: 'block', left: `${f2(place.x)}px`, top: `${f2(place.y - 8)}px`, height: `${f2(place.height + 16)}px` });
        if (line !== this.line && this.options.follow) { this.line = line; if (this.cursor.scrollIntoView) this.cursor.scrollIntoView({ block: 'nearest', behavior: 'smooth' }); }
    }
    remove() { this.playback = null; this.element.textContent = ''; }
}

Object.assign(K, { engraveMarks, engraveFrame, Engraving, ScoreView });
})();
