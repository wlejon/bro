// bro.score's engraver: where everything on the page goes. Bars are measured
// (heads, accidentals, dots, words), spaced by duration, broken into lines that
// are filled evenly, and drawn staff by staff into a display list in staff
// spaces, each thing over or under what is there already. score_view.js turns
// the list into SVG or draws it.
(function () {
'use strict';
const K = globalThis.__bro_score;
const { Fraction, ZERO, midiOf, diatonicOf, CLEFS, beatsOf } = K;
const clamp = (v, a, b) => Math.max(a, Math.min(b, v));

// Georgia's letters, in hundredths of its size: a page is laid out the same wherever it is made, whatever fonts are there.
const WIDTHS = Object.fromEntries(('a50 b56 c45 d57 e48 f33 g51 h58 i29 j29 k54 l29 m88 n59 o54 p57 q56 r41 s43 t35 u58 v50 w74 x50 y49 z44 A67 B65 C64 D75 E65 F60 G73 H81 I39 J52 K69 '
    + 'L60 M93 N77 O74 P61 Q74 R70 S56 T62 U76 V67 W98 X71 Y62 Z60 061 143 256 355 456 553 657 750 860 957 .27 ,27 ;31 :31 !33 \'22 |38 (38 )38 [38 ]38 -37 =64 %82 &71 /47 ?48 "41').split(' ').map((s) => [s[0], s.slice(1) / 100]));
WIDTHS[' '] = 0.24;
/** About how wide a text is in a serif face, in the unit of its size. */
function textWidth(text, size, bold) {
    let w = 0;
    for (const c of String(text).normalize('NFD')) w += WIDTHS[c] ?? (c >= '\u0300' && c <= '\u036f' ? 0 : c > '\u2e80' ? 1 : 0.55);
    return w * size * (bold ? 1.16 : 1);
}

const ACCIDENTAL = { '-2': 'accidentalDoubleFlat', '-1': 'accidentalFlat', 0: 'accidentalNatural', 1: 'accidentalSharp', 2: 'accidentalDoubleSharp' };
const HEADS = { x: 'noteheadXBlack', 'circle-x': 'noteheadCircleX', diamond: 'noteheadDiamondBlack', triangle: 'noteheadTriangleUpBlack' };
// How far above its middle a head's stem begins, going up and going down; 0.168 out for the round ones.
const STEM_AT = { noteheadXBlack: [0.44, -0.44], noteheadCircleX: [0, 0], noteheadDiamondBlack: [0, 0], noteheadTriangleUpBlack: [-0.48, -0.48] };
const RESTS = { 0.5: 'restDoubleWhole', 1: 'restWhole', 2: 'restHalf', 4: 'restQuarter', 8: 'rest8th', 16: 'rest16th', 32: 'rest32nd', 64: 'rest64th', 128: 'rest128th', 256: 'rest128th' };
const TOUCHES = { staccato: 'articStaccatoAbove', tenuto: 'articTenutoAbove', accent: 'articAccentAbove', marcato: 'articMarcatoAbove', staccatissimo: 'articStaccatissimoAbove' };
const ORNAMENTS = { trill: 'ornamentTrill', prall: 'ornamentShortTrill', mordent: 'ornamentMordent', turn: 'ornamentTurn', invertedturn: 'ornamentTurnInverted', upbow: 'stringsUpBow', downbow: 'stringsDownBow', harmonic: 'stringsHarmonic' };
const SHARPS = [8, 5, 9, 6, 3, 7, 4], FLATS = [4, 7, 3, 6, 2, 5, 1];   // places on a treble staff, from its bottom line
const FLAGS = { 8: '8th', 16: '16th', 32: '32nd', 64: '64th', 128: '128th', 256: '128th' };
const levelsOf = (base) => Math.max(0, Math.log2(base) - 2);
/** The room a length asks for. */
const ideal = (whole) => 3.5 * (Math.max(whole, 1 / 128) * 4) ** 0.48;

/** What is taken above and below a staff, along a line. y runs down; the staff is 0 to 4. */
class Skyline {
    constructor(width) { this.n = Math.ceil(width * 2) + 4; this.top = new Float64Array(this.n); this.low = new Float64Array(this.n).fill(4); }
    span(x0, x1) { return [clamp(Math.floor(x0 * 2), 0, this.n - 1), clamp(Math.ceil(x1 * 2), 0, this.n - 1)]; }
    add(x0, x1, y0, y1) { const [a, b] = this.span(x0, x1); for (let i = a; i <= b; i++) { if (y0 < this.top[i]) this.top[i] = y0; if (y1 > this.low[i]) this.low[i] = y1; } }
    above(x0, x1) { const [a, b] = this.span(x0, x1); let v = 0; for (let i = a; i <= b; i++) v = Math.min(v, this.top[i]); return v; }
    below(x0, x1) { const [a, b] = this.span(x0, x1); let v = 4; for (let i = a; i <= b; i++) v = Math.max(v, this.low[i]); return v; }
}

class Engraver {
    constructor(score, options) {
        this.score = score;
        const o = this.o = Object.assign({ width: 900, height: 0, space: 7, margin: 40, concert: false, barNumbers: true, justifyLast: false, partNames: true }, options);
        this.m = K.glyphMetrics(o);
        this.sp = o.space;
        this.margin = o.margin / o.space;
        this.width = o.width / o.space - 2 * this.margin;
        if (!(this.width > 20)) throw new RangeError('bro.score: the page is narrower than a bar; give a greater width or a smaller space');
        if (!score.bars.length) throw new RangeError('bro.score: the score has no bars to draw');
        const only = o.parts;
        this.staves = [];
        score.parts.forEach((part, pi) => { if (!only || only.includes(pi) || only.includes(part.name)) for (let si = 0; si < part.staves; si++) this.staves.push({ part, pi, si, index: this.staves.length }); });
        if (!this.staves.length) throw new RangeError('bro.score: the score has no parts to draw');
        this.ids = new Map();
        this.stacks = [];
        this.ties = [];
        this.slurs = [];
        for (const s of this.staves) this.prepare(s);
        this.bars = score.bars.map((_, b) => this.measure(b));
        this.join();
    }

    // Clefs and octave lines of a staff, in the order of time.
    prepare(s) {
        const { score } = this, { part, si } = s;
        s.clefs = [{ time: -1, clef: part.clefs[si] }];
        s.octaves = [];
        s.back = !this.o.concert && part.transpose ? { steps: -part.transpose.steps, semitones: -part.transpose.semitones } : null;
        part.bars.forEach((bar, b) => {
            const start = score.bars[b].start.valueOf();
            for (const c of bar.clefs) if (c.staff === si) s.clefs.push({ time: start + c.at.valueOf(), clef: c.clef });
            for (const m of bar.marks) if (m.kind === 'octave' && (m.staff || 0) === si && m.end) s.octaves.push({ from: start + m.at.valueOf(), to: score.bars[m.end.bar].start.valueOf() + m.end.at.valueOf(), shift: m.shift, mark: m });
        });
        s.clefs.sort((x, y) => x.time - y.time);
    }
    clefAt(s, time) { let c = s.clefs[0].clef; for (const x of s.clefs) if (x.time <= time + 1e-9) c = x.clef; return CLEFS[c]; }
    keyOf(s, b) { const f = this.score.bars[b].key.fifths; return s.part.percussion ? 0 : s.back ? K.shiftFifths(f, s.back) : f; }

    // ---- measuring ---------------------------------------------------------------------

    stack(s, v, b, i, e, at, up) {
        const time = this.score.bars[b].start.add(at).valueOf(), clef = this.clefAt(s, time);
        let shift = 0;
        for (const o of s.octaves) if (time >= o.from - 1e-9 && time < o.to - 1e-9) shift = o.shift;
        const k = { id: this.stacks.length, e, s, v, b, i, at, time, heads: [], up, graces: [], beam: null, x: 0, dx: 0, shiftX: 0, scale: e.grace ? 0.62 : 1, dots: e.wholeBar ? 0 : e.dots };
        const drums = s.part.percussion;
        for (const n of e.notes) {
            const w = drums ? K.drumPlace(midiOf(n)) : s.back ? K.shiftNote(n, s.back) : n;
            const p = diatonicOf(w) - 7 * shift - (drums ? 30 : clef.at - 2 * clef.line);
            k.heads.push({ n, w, p, dx: 0, acc: null, ax: 0, glyph: drums && w.head && e.base >= 4 ? HEADS[w.head] : e.base >= 4 ? 'noteheadBlack' : e.base === 2 ? 'noteheadHalf' : e.base === 1 ? 'noteheadWhole' : 'noteheadDoubleWhole' });
        }
        k.heads.sort((x, y) => x.p - y.p);
        this.stacks.push(k);
        this.ids.set(e, k.id);
        return k;
    }

    measure(b) {
        const { score } = this, bar = score.bars[b], out = { b, cols: [], whole: [], prefix: 0 };
        const cols = new Map();
        const col = (at) => { const id = at.toString(); let c = cols.get(id); if (!c) cols.set(id, c = { at, t: at.valueOf(), left: 0, right: 0.8, stacks: [], clefs: [], x: 0, words: 0 }); return c; };
        for (const s of this.staves) {
            const pb = s.part.bars[b], voices = [];
            for (let v = s.si * 4; v < Math.min(pb.voices.length, s.si * 4 + 4); v++) if (pb.voices[v].some((e) => !e.hidden && (e.notes.length || !e.wholeBar || v % 4 === 0))) voices.push(v);
            const many = voices.length > 1 && voices.some((v) => v % 4 && pb.voices[v].some((e) => e.notes.length));
            for (const v of voices) {
                let at = ZERO, graces = [];
                const line = [];
                pb.voices[v].forEach((e, i) => {
                    const k = this.stack(s, v, b, i, e, at, many ? v % 2 === 0 : undefined);
                    k.many = many;
                    if (e.grace) { k.up = !many || v % 2 === 0; graces.push(k); return; }
                    if (e.wholeBar && !e.notes.length) { if (!e.hidden) out.whole.push(k); col(ZERO); }
                    else { k.graces = graces; graces = []; const c = col(at); c.stacks.push(k); k.col = c; line.push(k); }
                    at = at.add(e.length);
                });
                this.beams(line, bar);
                for (const { graces: g } of line) if (g.length > 1 && g.every((x) => x.e.base >= 8)) this.group(g).up = g[0].up;
                for (const k of line) if (k.up === undefined && k.heads.length) k.up = this.stemUp([k]);
            }
            for (const c of pb.clefs) if (c.staff === s.si && (b || c.at.n)) col(c.at).clefs.push({ s, clef: CLEFS[c.clef] });
            for (const c of s.si === 0 ? pb.chords : []) { const k = col(c.at); k.words = Math.max(k.words, textWidth(c.text, 2) + 0.6); }
        }
        if (!cols.size) col(ZERO);
        out.cols = [...cols.values()].sort((x, y) => x.at.cmp(y.at));
        for (const s of this.staves) this.accidentals(s, b, out);
        const length = bar.length.valueOf();
        out.cols.forEach((c, i) => {
            for (const s of this.staves) this.arrange(c, c.stacks.filter((k) => k.s === s));
            if (c.clefs.length) c.left += 2.6;
            c.next = (i + 1 < out.cols.length ? out.cols[i + 1].t : length) - c.t;
        });
        // Chord symbols and syllables keep off the next of their kind.
        for (let i = 0; i < out.cols.length; i++) if (out.cols[i].words) {
            let j = i + 1;
            while (j < out.cols.length && !out.cols[j].words) j++;
            out.cols[i].wordTo = [j, out.cols[i].words];
        }
        const before = score.bars[b - 1];
        out.newKey = !!before && before.key.fifths !== bar.key.fifths;
        out.newTime = !!before && !K.sameTime(before.time, bar.time);
        return out;
    }

    stemUp(list) {
        // By the note farthest from the middle line; down when even.
        let far = 0;
        for (const k of list) for (const h of k.heads) { const d = h.p - 4; if (Math.abs(d) > Math.abs(far) || Math.abs(d) === Math.abs(far) && d > far) far = d; }
        return far < 0;
    }
    group(list) { const g = { list, up: true }; for (const k of list) k.beam = g; return g; }

    beams(line, bar) {
        const { starts, groups } = beatsOf(bar.time), unit = bar.time.unit;
        const simple = unit === 4 && groups.every((x) => x === 1);
        const beatOf = (at) => { let i = 0; while (i + 1 < starts.length && starts[i + 1].cmp(at) <= 0) i++; return i; };
        let run = [];
        const runs = [];
        const close = () => { if (run.length > 1) runs.push(run); run = []; };
        for (const k of line) {
            // A short rest inside a beat does not break its beam.
            if (k.e.base < 8 || !k.heads.length) { if (!(run.length && !k.heads.length && k.e.base >= 8 && beatOf(k.at) === run.beat)) close(); continue; }
            const beat = beatOf(k.at);
            if (run.length && run.beat !== beat) close();
            if (!run.length) run.beat = beat;
            run.push(k);
        }
        close();
        // Four eighths of half a bar go under one beam.
        for (let i = 0; i + 1 < runs.length && simple && starts.length % 2 === 0; i++) {
            const a = runs[i], c = runs[i + 1], eighths = (r) => r.length === 2 && r.every((k) => k.e.base === 8 && !k.e.dots && !k.e.tuplet);
            if (a.beat % 2 === 0 && c.beat === a.beat + 1 && eighths(a) && eighths(c)) { a.push(...c); runs.splice(i + 1, 1); }
        }
        for (const r of runs) { const g = this.group(r); g.up = r[0].up === undefined ? this.stemUp(r) : r[0].up; for (const k of r) k.up = g.up; }
    }

    accidentals(s, b, out) {
        const key = this.keyOf(s, b), state = new Map();
        const held = s.held || (s.held = new Map());
        const see = (k) => {
            const tied = held.get(k.v) || new Set(), next = new Set();
            for (const h of k.heads) {
                if (h.n.tie) next.add(midiOf(h.n));
                if (s.part.percussion) continue;
                const place = diatonicOf(h.w), now = state.has(place) ? state.get(place) : K.keyAlter(key, h.w.step) + 0;
                if (now !== h.w.alter && !tied.has(midiOf(h.n)) || h.n.showAccidental) { h.acc = ACCIDENTAL[clamp(h.w.alter, -2, 2)]; state.set(place, h.w.alter); }
            }
            if (!k.e.grace) held.set(k.v, next);
        };
        for (const c of out.cols) for (const k of c.stacks) if (k.s === s) { k.graces.forEach(see); see(k); }
    }

    // One staff's share of a column: heads side by side, accidentals before them,
    // dots after, and how far it all reaches.
    arrange(c, list) {
        if (!list.length) return;
        const wide = (h) => this.m.width(h.glyph);
        for (const k of list) {
            const order = k.up ? k.heads : k.heads.slice().reverse();
            let before = null;
            for (const h of order) { h.dx = before && Math.abs(before.p - h.p) === 1 && !before.moved ? (k.up ? 1 : -1) * (wide(h) - 0.1) : 0; h.moved = h.dx !== 0; before = h; }
        }
        const sounding = list.filter((k) => k.heads.length);
        const ups = sounding.filter((k) => k.up), downs = sounding.filter((k) => !k.up);
        if (ups.length && downs.length) {
            const low = Math.min(...ups.flatMap((k) => k.heads.map((h) => h.p))), high = Math.max(...downs.flatMap((k) => k.heads.map((h) => h.p)));
            const same = low === high && ups[0].e.base === downs[0].e.base && ups[0].e.dots === downs[0].e.dots;
            if (low - high < 2 && !same) for (const k of low > high ? downs : ups.length === 1 && low < high ? ups : downs) k.shiftX = wide(k.heads[0]) + (low === high || low < high ? 0.25 : -0.08);
        }
        // Accidentals from the top down, each as near as it can be.
        const all = sounding.flatMap((k) => k.heads.filter((h) => h.acc).map((h) => ({ h, y: h.p / 2 })));
        all.sort((x, y) => y.y - x.y);
        const nearest = Math.min(0, ...sounding.flatMap((k) => k.heads.map((h) => h.dx + k.shiftX)));
        const order = [];
        while (all.length) { order.push(all.shift()); if (all.length) order.push(all.pop()); }
        const placed = [];
        for (const a of order) {
            const box = this.m.box(a.h.acc);
            let x = nearest - 0.22 - box[2];
            for (let moved = true; moved;) {
                moved = false;
                for (const q of placed) if (a.y + box[3] > q.y0 - 0.05 && a.y + box[1] < q.y1 + 0.05 && x + box[2] > q.x0 - 0.1 && x + box[0] < q.x1 + 0.1) { x = q.x0 - 0.12 - box[2]; moved = true; }
            }
            placed.push({ x0: x + box[0], x1: x + box[2], y0: a.y + box[1], y1: a.y + box[3] });
            a.h.ax = x;
        }
        let left = Math.max(0, -nearest, ...placed.map((q) => -q.x0)), right = 0;
        for (const k of list) {
            k.accLeft = left;
            if (k.e.arpeggio) left += 0.9;
            const head = k.heads.length ? Math.max(...k.heads.map((h) => h.dx + wide(h))) : this.m.width(RESTS[k.e.base] || 'restQuarter');
            k.reach = head;
            right = Math.max(right, k.shiftX + head + (k.dots ? 0.25 + 0.55 * k.dots : 0) + (k.up && k.heads.length && !k.beam && k.e.base >= 8 ? 0.75 : 0));
            if (k.graces.length) {
                k.graceLeft = left;
                left += k.graces.reduce((w, g) => w + 1.15 + (g.heads.some((h) => h.acc) ? 0.7 : 0), 0.25);
            }
            const words = (k.e.lyrics || []).map((l) => textWidth(l.text, 1.9));
            if (words.length) { const w = Math.max(...words) / 2; left = Math.max(left, w - head / 2); right = Math.max(right, w + head / 2 + 0.35); }
        }
        c.left = Math.max(c.left, left);
        c.right = Math.max(c.right, right);
    }

    // Ties and slurs find the stacks they join.
    join() {
        const open = new Map(), slurs = new Map();
        for (const k of this.stacks) {
            const voice = `${k.s.index}/${k.v}`, part = k.s.pi;
            for (const id of k.e.slurEnd || []) { const from = slurs.get(`${part}/${k.v}/${id}`) || slurs.get(`${part}/${id}`); if (from) this.slurs.push({ from, to: k }); }
            for (const id of k.e.slurStart || []) { slurs.set(`${part}/${k.v}/${id}`, k); slurs.set(`${part}/${id}`, k); }
            if (k.e.grace || !k.heads.length) continue;
            for (const t of open.get(voice) || []) {
                const h = k.heads.find((x) => midiOf(x.n) === midiOf(t.h.n));
                if (h) this.ties.push({ from: t.k, h: t.h, to: k, g: h });
            }
            open.set(voice, k.heads.filter((h) => h.n.tie).map((h) => ({ k, h })));
        }
    }

    // ---- lines ---------------------------------------------------------------------------------

    prefixOf(bar, first) {
        const b = this.score.bars[bar.b];
        let w = 0;
        if (first) return b.repeatStart ? 1.9 : 0;
        if (b.repeatStart) w += 1.6;
        if (bar.newKey) w += this.keyWidth(bar.b) + 0.6;
        if (bar.newTime) w += this.timeWidth(b.time) + 0.6;
        return w;
    }
    keyWidth(b) {
        const before = this.score.bars[b - 1];
        return Math.max(...this.staves.map((s) => { const f = Math.abs(this.keyOf(s, b)), was = b ? Math.abs(this.keyOf(s, b - 1)) : 0; return (f || (before ? was : 0)) * 1.02; }));
    }
    timeWidth(time) { return time.symbol ? 1.8 : Math.max(time.beats.join('').length + (time.beats.length - 1) * 0.8, String(time.unit).length) * 1.7; }
    headWidth(b, first) {
        let w = 0.5 + 2.7 + 0.6;
        const f = Math.max(...this.staves.map((s) => Math.abs(this.keyOf(s, b))));
        if (f) w += f * 1.02 + 0.6;
        if (first || this.bars[b].newTime) w += this.timeWidth(this.score.bars[b].time) + 0.6;
        return w;
    }
    // The gaps of a bar at a stretch: each its room by duration, or what it must have.
    gaps(bar, f) {
        const c = bar.cols, out = [];
        for (let i = 0; i < c.length; i++) out.push(Math.max(c[i].right + (i + 1 < c.length ? c[i + 1].left : 0.2) + 0.35, ideal(c[i].next) * f));
        // Room for a heavy bar line, and the dots before it.
        if (this.score.bars[bar.b].repeatEnd) out[c.length - 1] += 1.9;
        else if (bar.b === this.score.bars.length - 1) out[c.length - 1] += 1.1;
        for (let i = 0; i < c.length; i++) if (c[i].wordTo) {
            const [j, need] = c[i].wordTo;
            let have = 0;
            for (let k = i; k < Math.min(j, c.length); k++) have += out[k];
            if (have < need) out[Math.min(j, c.length) - 1] += need - have;
        }
        return out;
    }
    widthOf(bar, f, first) { return this.prefixOf(bar, first) + 0.8 + bar.cols[0].left + this.gaps(bar, f).reduce((a, g) => a + g, 0); }

    nameWidth(first) {
        if (!this.o.partNames || this.score.parts.length === 1) return this.braced() ? 1.6 : 0;
        return Math.max(...this.staves.map((s) => textWidth(first ? s.part.name : s.part.abbreviation, 1.9))) + 1 + (this.braced() ? 1.2 : 0);
    }
    braced() { return this.staves.some((s) => s.part.staves > 1); }

    /** Which bars go on which line: the breaks that leave the lines, taken together, nearest their natural width. */
    linesOfBars() {
        const n = this.bars.length, { score } = this;
        const natural = this.bars.map((x) => [this.widthOf(x, 1, false), this.widthOf(x, 1, true)]), least = this.bars.map((x) => [this.widthOf(x, 0, false), this.widthOf(x, 0, true)]);
        const best = new Array(n + 1).fill(Infinity), from = new Array(n + 1).fill(0);
        best[0] = 0;
        for (let i = 0; i < n; i++) {
            if (best[i] === Infinity) continue;
            const room = this.width - this.nameWidth(i === 0) - this.headWidth(i, i === 0);
            let w = 0, m = 0;
            for (let j = i; j < n; j++) {
                const k = j === i ? 1 : 0;
                w += natural[j][k];
                m += least[j][k];
                if (m > room && j > i) break;
                const stretch = room / w;
                let cost = stretch >= 1 ? (stretch - 1) ** 2 : ((1 / stretch - 1) * 2.2) ** 2;
                if (j === n - 1 && stretch > 1) cost *= 0.1;
                if (this.o.barsPerLine) cost = Math.abs(j - i + 1 - this.o.barsPerLine);
                if (best[i] + cost + 0.02 < best[j + 1]) { best[j + 1] = best[i] + cost + 0.02; from[j + 1] = i; }
                if (j + 1 < n && score.bars[j + 1].break) break;
            }
        }
        const lines = [];
        for (let j = n; j > 0; j = from[j]) lines.unshift([from[j], j]);
        return lines;
    }

    // ---- a line of music --------------------------------------------------------------------------

    system(from, to, number) {
        const { score } = this, first = number === 0, names = this.nameWidth(first), head = this.headWidth(from, first);
        const sys = { from, to, number, x0: names, width: this.width, staves: [], bars: [], music: names + head };
        const bars = this.bars.slice(from, to), room = this.width - names - head;
        const total = (f) => bars.reduce((a, x, i) => a + this.widthOf(x, f, i === 0), 0);
        let f = 1;
        const natural = total(1);
        if (to === score.bars.length && !this.o.justifyLast && natural < room * 0.72) { sys.width = names + head + natural * 1.12; f = 1.12; }
        else {
            let a = 0, z = 8;
            for (let i = 0; i < 40; i++) { f = (a + z) / 2; if (total(f) > room) z = f; else a = f; }
            f = a;
        }
        let x = names + head;
        bars.forEach((bar, i) => {
            const pre = this.prefixOf(bar, i === 0), g = this.gaps(bar, f), start = x;
            x += pre + 0.8 + bar.cols[0].left;
            bar.cols.forEach((c, j) => { c.x = x; x += g[j]; for (const k of c.stacks) k.x = x - g[j] + k.shiftX; });
            // What the search left over goes to the last bar line.
            if (i === bars.length - 1 && f < 7.9 && sys.width === this.width) x = Math.max(x, this.width);
            Object.assign(bar, { x0: start, x1: x, pre, sys: number });
            for (const k of bar.whole) k.x = (start + pre + x) / 2 - this.m.width('restWhole') / 2;
            sys.bars.push(bar);
        });
        sys.width = Math.max(x, names + head);
        for (const s of this.staves) sys.staves.push(this.staff(sys, s));
        this.stackUp(sys);
        return sys;
    }

    staff(sys, s) {
        const d = { s, items: [], sky: new Skyline(sys.width + 4), y: 0 };
        const g = (name, x, y, scale, ref, head) => { const b = this.m.box(name), z = scale || 1, [mx, my] = this.m.shift(name); d.items.push({ k: 'g', name, x: x + mx * z, y: y - my * z, scale: z, ref, head }); d.sky.add(x + b[0] * z, x + b[2] * z, y - b[3] * z, y - b[1] * z); };
        const poly = (pts, ref) => d.items.push({ k: 'p', pts, ref });
        const line = (x0, y0, x1, y1, w) => { if (x0 === x1) poly([x0 - w / 2, y0, x0 + w / 2, y0, x0 + w / 2, y1, x0 - w / 2, y1]); else { const l = Math.hypot(x1 - x0, y1 - y0) || 1, nx = -(y1 - y0) / l * w / 2, ny = (x1 - x0) / l * w / 2; poly([x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny]); } };
        const text = (t, x, y, size, style, anchor, ref) => d.items.push({ k: 't', text: String(t), x, y, size, style: style || '', anchor: anchor || 'start', ref });
        Object.assign(d, { g, poly, line, text });

        for (let i = 0; i < 5; i++) line(sys.x0, i, sys.width, i, 0.13);
        let x = sys.x0 + 0.5;
        const time0 = this.score.bars[sys.from].start.valueOf(), clef = this.clefAt(s, time0);
        this.drawClef(d, clef, x, 1);
        x += 3.3;
        const key = this.keyOf(s, sys.from), widest = Math.max(...this.staves.map((q) => Math.abs(this.keyOf(q, sys.from))));
        if (key) this.drawKey(d, clef, key, x);
        if (widest) x += widest * 1.02 + 0.6;
        const bar0 = this.score.bars[sys.from];
        if (sys.number === 0 || this.bars[sys.from].newTime) this.drawTime(d, bar0.time, x);

        const stacks = [];
        sys.bars.forEach((bar, i) => {
            const sb = this.score.bars[bar.b];
            let at = bar.x0 + (sb.repeatStart ? (i ? 1.6 : 1.9) : 0) + 0.4;
            if (i && bar.newKey) { this.drawKey(d, this.clefAt(s, sb.start.valueOf()), this.keyOf(s, bar.b), at, this.keyOf(s, bar.b - 1)); at += this.keyWidth(bar.b) + 0.6; }
            if (i && bar.newTime) this.drawTime(d, sb.time, at);
            for (const c of bar.cols) {
                for (const q of c.clefs) if (q.s === s && (i || c.t)) this.drawClef(d, q.clef, c.x - c.left + 0.1, 0.78);
                for (const k of c.stacks) if (k.s === s) stacks.push(k);
            }
            for (const k of bar.whole) if (k.s === s) { g('restWhole', k.x, k.many ? (k.v % 2 ? 4 : 0) : 2, 1, k.id); k.sys = sys.number; }
        });
        for (const k of stacks) { k.sys = sys.number; for (const q of k.graces) q.sys = sys.number; }
        const groups = new Set();
        for (const k of stacks) this.drawStack(d, k, groups);
        for (const q of groups) this.drawBeam(d, q);
        for (const k of stacks) this.drawTouches(d, k);
        this.drawTies(d, sys, s);
        this.drawTuplets(d, stacks);
        this.drawSlurs(d, sys, s);
        K.engraveMarks(this, d, sys, s, stacks);
        return d;
    }

    drawClef(d, clef, x, scale) {
        d.g(clef.glyph, x, 4 - clef.line, scale);
        const box = this.m.box(clef.glyph);
        if (clef.below) d.text(clef.below, x + 1.1 * scale, 4 - clef.line - (box[1] - 1.1) * scale, 1.7 * scale, 'i', 'middle');
        if (clef.above) d.text(clef.above, x + 1.4 * scale, 4 - clef.line - (box[3] + 0.3) * scale, 1.7 * scale, 'i', 'middle');
    }
    drawKey(d, clef, fifths, x, was) {
        // Down or up from where the treble clef has them, kept on the staff.
        const off = ((clef.at - 2 * clef.line - 30) % 7 + 7) % 7;
        const place = (p, sharp) => { let q = p - off; while (q < (sharp ? 1 : 0)) q += 7; while (q > (sharp ? 9 : 8)) q -= 7; return q; };
        const list = fifths > 0 ? SHARPS.slice(0, fifths) : FLATS.slice(0, -fifths);
        let glyph = fifths > 0 ? 'accidentalSharp' : 'accidentalFlat', all = list, sharp = fifths > 0;
        if (!fifths && was) { glyph = 'accidentalNatural'; sharp = was > 0; all = was > 0 ? SHARPS.slice(0, was) : FLATS.slice(0, -was); }
        all.forEach((p, i) => d.g(glyph, x + i * 1.02, 4 - place(p, sharp) / 2, 1));
    }
    drawTime(d, time, x) {
        if (time.symbol) { d.g(time.symbol === 'cut' ? 'timeSigCutCommon' : 'timeSigCommon', x, 2, 1); return; }
        const w = this.timeWidth(time);
        const row = (parts, y) => {
            const glyphs = parts.flatMap((p, i) => (i ? ['timeSigPlus'] : []).concat(String(p).split('').map((c) => `timeSig${c}`)));
            const total = glyphs.reduce((a, n) => a + this.m.width(n) + 0.12, -0.12);
            let at = x + (w - total) / 2;
            for (const n of glyphs) { d.g(n, at, y, 1); at += this.m.width(n) + 0.12; }
        };
        row(time.beats, 1);
        row([time.unit], 3);
    }

    // ---- notes ------------------------------------------------------------------------------------------

    drawStack(d, k, groups) {
        const e = k.e;
        if (k.graces.length) {
            let x = k.x - k.shiftX - k.graceLeft;
            for (const q of k.graces.slice().reverse()) { x -= 1.15; q.x = x; if (q.heads.some((h) => h.acc)) x -= 0.7; }
            k.graces[0].slash = k.graces[0].e.grace === 'acciaccatura';
            for (const q of k.graces) {
                for (const h of q.heads) if (h.acc) h.ax = (-0.18 - this.m.box(h.acc)[2] * 0.62) / 0.62;
                this.drawStack(d, q, groups);
            }
        }
        if (!k.heads.length) {
            if (e.hidden) return;
            const name = RESTS[e.base] || 'restQuarter', y = k.many ? (k.v % 2 ? 4 : 0) : 2;
            d.g(name, k.x, y, 1, k.id);
            for (let i = 0; i < k.dots; i++) d.g('augmentationDot', k.x + this.m.width(name) + 0.25 + i * 0.55, y - 0.5, 1, k.id);
            k.y0 = k.y1 = y;
            return;
        }
        const z = k.scale, low = k.heads[0], high = k.heads[k.heads.length - 1];
        // Ledger lines, a little wider than the head.
        const w = this.m.width(low.glyph) * z;
        for (let p = 10; p <= high.p; p += 2) { const reach = k.heads.filter((h) => h.p >= p); const x0 = Math.min(...reach.map((h) => h.dx)), x1 = Math.max(...reach.map((h) => h.dx)); d.line(k.x + x0 * z - 0.4 * z, 4 - p / 2, k.x + x1 * z + w + 0.4 * z, 4 - p / 2, 0.16); }
        for (let p = -2; p >= low.p; p -= 2) { const reach = k.heads.filter((h) => h.p <= p); const x0 = Math.min(...reach.map((h) => h.dx)), x1 = Math.max(...reach.map((h) => h.dx)); d.line(k.x + x0 * z - 0.4 * z, 4 - p / 2, k.x + x1 * z + w + 0.4 * z, 4 - p / 2, 0.16); }
        const dotted = new Set();
        for (const h of k.heads) {
            const y = 4 - h.p / 2;
            d.g(h.glyph, k.x + h.dx * z, y, z, k.id, e.notes.indexOf(h.n));
            if (h.acc) d.g(h.acc, k.x - k.shiftX + h.ax * z, y, z, k.id);
            if (k.dots) {
                // In a space, and not two in the same one.
                let p = h.p % 2 ? h.p : k.many && k.v % 2 ? h.p - 1 : h.p + 1;
                if (dotted.has(p)) p -= 2;
                dotted.add(p);
                for (let i = 0; i < k.dots; i++) d.g('augmentationDot', k.x + (k.reach || w) + 0.25 + i * 0.55, 4 - p / 2, z, k.id);
            }
        }
        if (e.arpeggio) {
            const x = k.x - k.shiftX - k.accLeft - 0.55, y0 = 4 - high.p / 2 - 0.5, y1 = 4 - low.p / 2 + 0.5, n = Math.max(2, Math.round((y1 - y0) / 0.5));
            for (let i = 0; i < n; i++) { const a = y0 + (y1 - y0) * i / n, b = y0 + (y1 - y0) * (i + 1) / n; d.line(x + (i % 2 ? 0.16 : -0.16), a, x + (i % 2 ? -0.16 : 0.16), b, 0.17); }
        }
        k.y0 = 4 - high.p / 2;
        k.y1 = 4 - low.p / 2;
        if (e.base < 2) return;
        k.stemX = k.up ? k.x + (w - 0.06) : k.x + 0.06;
        const reach = 3.5 * (k.scale < 1 ? 0.72 : 1) + Math.max(0, levelsOf(e.base) - 2) * 0.75;
        k.tip = k.up ? k.y0 - reach : k.y1 + reach;
        if (!k.beam && k.scale === 1) k.tip = k.up ? Math.min(k.tip, 2) : Math.max(k.tip, 2);
        if (k.beam) { groups.add(k.beam); return; }
        this.drawStem(d, k);
        if (e.base >= 8) d.g(`flag${FLAGS[e.base]}${k.up ? 'Up' : 'Down'}`, k.stemX, k.tip, z, k.id);
    }
    drawStem(d, k) {
        const meets = STEM_AT[k.heads[k.up ? 0 : k.heads.length - 1].glyph], z = k.scale;
        const from = k.up ? k.y1 - (meets ? meets[0] : 0.168) * z : k.y0 - (meets ? meets[1] : -0.168) * z;
        d.line(k.stemX, from, k.stemX, k.tip, 0.12);
        d.sky.add(k.stemX - 0.1, k.stemX + 0.1, Math.min(from, k.tip), Math.max(from, k.tip));
        if (k.slash) d.line(k.stemX - 0.7, k.tip + 1.55, k.stemX + 0.9, k.tip + 0.55, 0.12);
        if (k.e.tremolo) {
            const y = k.up ? (k.tip + k.y0) / 2 + 0.2 : (k.tip + k.y1) / 2 - 0.2;
            for (let i = 0; i < k.e.tremolo; i++) { const c = y + (i - (k.e.tremolo - 1) / 2) * 0.75; d.poly([k.stemX - 0.6, c + 0.4, k.stemX + 0.6, c, k.stemX + 0.6, c - 0.42, k.stemX - 0.6, c - 0.02]); }
        }
    }
    drawBeam(d, group) {
        const list = group.list, up = group.up, z = list[0].scale, a = list[0], b = list[list.length - 1];
        for (const k of list) { k.up = up; k.stemX = up ? k.x + (this.m.width(k.heads[0].glyph) * z - 0.06) : k.x + 0.06; }
        const s = up ? -1 : 1, near = (k) => (up ? k.y0 : k.y1), most = Math.max(...list.map((k) => levelsOf(k.e.base)));
        const w = b.stemX - a.stemX || 1;
        // The slope follows the line, gently, and is flat when the middle goes beyond the ends.
        let rise = clamp((near(b) - near(a)) * 0.4, -Math.min(1.25, w * 0.18), Math.min(1.25, w * 0.18));
        const outer = up ? Math.min(near(a), near(b)) : Math.max(near(a), near(b));
        if (list.length > 2 && list.slice(1, -1).some((k) => (up ? near(k) < outer : near(k) > outer))) rise = 0;
        const slope = rise / w, thick = 0.5 * z, step = 0.75 * z;
        const least = (2.6 + (most - 1) * 0.75) * (z < 1 ? 0.8 : 1);
        let y = near(a) + s * 3.4 * (z < 1 ? 0.75 : 1);
        for (const k of list) { const have = s * (y + slope * (k.stemX - a.stemX) - near(k)); if (have < least) y += s * (least - have); }
        // Notes far off the staff reach its middle.
        if (z === 1 && s * (y - 2) < 0 && s * (y + rise - 2) < 0) y = 2 - Math.min(0, s * rise) * s;
        const at = (x) => y + slope * (x - a.stemX);
        for (const k of list) { k.tip = at(k.stemX); this.drawStem(d, k); }
        const bar = (x0, x1, level) => { const o = -s * level * step; d.poly([x0, at(x0) + o, x1, at(x1) + o, x1, at(x1) + o - s * thick, x0, at(x0) + o - s * thick]); };
        bar(a.stemX - 0.06, b.stemX + 0.06, 0);
        for (let level = 1; level < most; level++) for (let i = 0; i < list.length; i++) {
            if (levelsOf(list[i].e.base) <= level) continue;
            let j = i;
            while (j + 1 < list.length && levelsOf(list[j + 1].e.base) > level) j++;
            if (j > i) bar(list[i].stemX - 0.06, list[j].stemX + 0.06, level);
            else {
                // Alone: a stub towards the note it makes up a beat with.
                const back = i === list.length - 1 || i > 0 && list[i].at.mul(new Fraction(list[i].e.base, 2)).d !== 1;
                bar(list[i].stemX - (back ? 1.1 * z : 0.06), list[i].stemX + (back ? 0.06 : 1.1 * z), level);
            }
            i = j;
        }
        d.sky.add(a.stemX, b.stemX, Math.min(at(a.stemX), at(b.stemX)) - 0.1, Math.max(at(a.stemX), at(b.stemX)) + 0.1);
    }

    drawTouches(d, k) {
        if (!k.heads.length) { if (k.e.fermata && !k.e.hidden) this.over(d, 'fermataAbove', k.x + 0.6, k.id); return; }
        const e = k.e, mid = k.x + this.m.width(k.heads[0].glyph) / 2;
        // On the side of the head; with two voices, outside.
        const above = k.many ? k.up : !k.up || e.base < 2;
        let close = 0.85;
        for (const a of ['staccato', 'staccatissimo', 'tenuto', 'accent', 'marcato']) {
            if (!(e.articulations || []).includes(a)) continue;
            const name = TOUCHES[a], box = this.m.box(name), side = a === 'marcato' ? true : above, h = box[3];
            const width = (box[2] - box[0]) / 2;
            let y = side ? d.sky.above(mid - width * 0.6, mid + width * 0.6) : d.sky.below(mid - width * 0.6, mid + width * 0.6);
            if (a === 'staccato' || a === 'tenuto') {
                // Close to the head, in a space of the staff.
                const head = side ? k.y0 : k.y1;
                const free = side ? (k.up && e.base >= 2 ? k.tip : head) : (!k.up && e.base >= 2 ? k.tip : head);
                y = side ? free - close : free + close;
                close += 0.8;
                if (y > 0 && y < 4 && Math.abs(y - Math.round(y)) < 0.3) y = side ? Math.round(y) - 0.5 : Math.round(y) + 0.5;
                const foot = y + (box[3] + box[1]) / 2;
                d.g(name, mid, foot, 1, k.id);
                continue;
            }
            // Those that point are drawn upright on both sides, but for the wedge.
            d.g(name, mid, side ? Math.min(y, 0) - 0.3 : Math.max(y, 4) + 0.3 + h, 1, k.id);
        }
        if (e.fermata) this.over(d, 'fermataAbove', mid, k.id);
        for (const o of e.ornaments || []) {
            if (ORNAMENTS[o]) this.over(d, ORNAMENTS[o], mid, k.id);
            else if (o === 'breath') d.g('breathMarkComma', k.x + (k.reach || 1.2) + 0.9, -0.5, 1, k.id);
        }
        for (const f of e.fingering || []) { const y = Math.min(0, d.sky.above(mid - 0.4, mid + 0.4)) - 0.35; d.text(f, mid, y, 1.5, '', 'middle', k.id); d.sky.add(mid - 0.4, mid + 0.4, y - 1.1, y); }
    }
    over(d, name, x, ref) { const b = this.m.box(name); d.g(name, x, Math.min(0, d.sky.above(x + b[0], x + b[2])) - 0.4 + b[1], 1, ref); }

    // ---- curves --------------------------------------------------------------------------------------------

    // A tie or slur from (x0, y0) to (x1, y1), bulging up (s -1) or down by h.
    curve(d, x0, y0, x1, y1, s, h, thick, ref) {
        const w = x1 - x0, i = Math.min(w * 0.3, 0.6 + w * 0.12);
        d.items.push({ k: 'c', p: [x0, y0, x0 + i, y0 + s * h * 4 / 3, x1 - i, y1 + s * h * 4 / 3, x1, y1], s, thick, ref });
        for (let j = 0; j < 8; j++) { const t = (j + 0.5) / 8, y = y0 + (y1 - y0) * t + s * h * 4 * t * (1 - t); d.sky.add(x0 + w * j / 8, x0 + w * (j + 1) / 8, y - 0.1, y + 0.1); }
    }
    drawTies(d, sys, s) {
        for (const t of this.ties) {
            if (t.from.s !== s || t.from.sys !== sys.number && t.to.sys !== sys.number) continue;
            const k = t.from.sys === sys.number ? t.from : t.to, h = k === t.from ? t.h : t.g, alone = k.heads.length === 1;
            // Outside the chord above and below, away from the stem when alone.
            const i = k.heads.indexOf(h), up = k.many ? k.up : alone ? !k.up : i >= k.heads.length / 2;
            const y = 4 - h.p / 2 + (up ? -0.35 : 0.35);
            const x0 = t.from.sys === sys.number ? t.from.x + t.h.dx + this.m.width(t.h.glyph) + (t.from.dots ? 0.15 + t.from.dots * 0.5 : 0.08) : sys.music - 1, x1 = t.to.sys === sys.number ? t.to.x + t.g.dx - 0.12 : sys.width - 0.2;
            if (x1 - x0 < 0.4) continue;
            this.curve(d, x0, y, x1, y, up ? -1 : 1, clamp(0.3 + (x1 - x0) * 0.05, 0.35, 0.95), 0.2, k.id);
        }
    }
    drawSlurs(d, sys, s) {
        for (const q of this.slurs) {
            const { from, to } = q, now = sys.number;
            const a = from.sys, b = to.sys;
            if (from.s !== s || a > now || a === undefined || b !== undefined && b < now) continue;
            const inside = this.stacks.filter((k) => k.s === s && k.v === from.v && k.heads.length && !k.e.grace && k.time >= from.time - 1e-9 && k.time <= to.time + 1e-9);
            const up = from.many ? from.up : inside.some((k) => !k.up);
            const end = (k) => {
                const w = this.m.width(k.heads.length ? k.heads[0].glyph : 'restQuarter') * k.scale, x = k.x + w / 2;
                const stem = k.up === up && k.tip !== undefined && k.e.base >= 2;
                return [stem ? k.stemX : x, up ? (stem ? k.tip - 0.3 : k.y0 - 0.75) : stem ? k.tip + 0.3 : k.y1 + 0.75];
            };
            const p0 = a === now ? end(from) : [sys.music - 0.8, null], p1 = b === now ? end(to) : [sys.width - 0.2, null];
            if (p0[1] === null) p0[1] = p1[1] === null ? (up ? -1 : 5) : p1[1];
            if (p1[1] === null) p1[1] = p0[1];
            const sign = up ? -1 : 1, w = p1[0] - p0[0];
            if (w < 0.6) continue;
            let h = clamp(0.5 + w * 0.06, 0.7, 2.4);
            // Higher where a note under it is in the way.
            for (const k of inside) {
                if (k.sys !== now || k === from || k === to || k.y0 === undefined) continue;
                const t = (k.x + 0.6 - p0[0]) / w;
                if (t < 0.04 || t > 0.96) continue;
                const other = k.up === up && k.tip !== undefined ? k.tip : up ? k.y0 - 0.5 : k.y1 + 0.5, y = p0[1] + (p1[1] - p0[1]) * t;
                h = Math.max(h, Math.min(5.5, (sign * (other - y) + 0.4) / (4 * t * (1 - t))));
            }
            this.curve(d, p0[0], p0[1], p1[0], p1[1], sign, h, 0.24, from.id);
        }
    }
    drawTuplets(d, stacks) {
        const open = new Map();
        for (const k of stacks) {
            const t = k.e.tuplet;
            if (!t) continue;
            if (t.start || !open.has(k.v)) open.set(k.v, []);
            const list = open.get(k.v);
            list.push(k);
            if (!t.stop) continue;
            open.delete(k.v);
            const a = list[0], b = list[list.length - 1], beamed = a.beam && a.beam === b.beam && a.beam.list.length === list.length;
            const up = a.many ? a.up : list.filter((q) => q.heads.length && q.up).length * 2 >= list.length;
            const x0 = a.x - 0.1, x1 = b.x + (b.reach || 1.2) + 0.1, mid = (x0 + x1) / 2, w = 0.75 * String(t.n).length;
            const y = up ? Math.min(-0.4, d.sky.above(x0, x1) - 0.5) : Math.max(4.4, d.sky.below(x0, x1) + 0.5), foot = up ? y : y + 1;
            d.text(t.n, mid, foot + (up ? 0 : 0.1), 1.6, 'bi', 'middle');
            if (!beamed) for (const [p, q, e] of [[x0, mid - w, x0], [mid + w, x1, x1]]) { const l = foot - 0.5; d.line(p, l, q, l, 0.12); d.line(e, l, e, l + (up ? 0.6 : -0.6), 0.12); }
            d.sky.add(x0, x1, foot - 1.2, foot + 0.1);
        }
    }

    // ---- the page ----------------------------------------------------------------------------------------------

    // Staves apart by what hangs between them.
    stackUp(sys) {
        const n = Math.ceil(sys.width * 2) + 4;
        let y = 0;
        sys.staves.forEach((d, i) => {
            if (i) {
                const up = sys.staves[i - 1], same = up.s.pi === d.s.pi;
                let need = same ? 6 : 5;
                for (let j = 0; j < n; j++) if (up.sky.low[j] !== undefined && d.sky.top[j] !== undefined) need = Math.max(need, up.sky.low[j] - 4 - d.sky.top[j] + (same ? 1 : 1.4));
                y += 4 + need;
            }
            d.y = y;
        });
        const first = sys.staves[0], last = sys.staves[sys.staves.length - 1];
        sys.top = first.sky.above(0, sys.width);
        sys.bottom = last.y + last.sky.below(0, sys.width);
        sys.height = last.y + 4;
    }

    layout() {
        const lines = this.linesOfBars(), { score, o, sp } = this;
        const systems = lines.map(([a, b], i) => this.system(a, b, i));
        const pageHeight = o.height ? o.height / sp : Infinity, bottom = pageHeight - this.margin;
        const pages = [];
        let page = null, y = 0;
        const open = () => { page = { systems: [], title: [], height: 0 }; pages.push(page); y = this.margin; };
        open();
        const centre = this.width / 2;
        const words = (t, x, size, style, anchor, gap) => { if (!t) return; y += size * 0.8; page.title.push({ k: 't', text: t, x, y, size, style, anchor }); y += gap; };
        if (o.title !== false) {
            words(score.title, centre, 4, 'b', 'middle', 1.2);
            words(score.subtitle, centre, 2.4, '', 'middle', 1);
            if (score.composer || score.lyricist) {
                y += 1.6;
                if (score.lyricist) page.title.push({ k: 't', text: score.lyricist, x: 0, y, size: 2, style: '', anchor: 'start' });
                if (score.composer) page.title.push({ k: 't', text: score.composer, x: this.width, y, size: 2, style: '', anchor: 'end' });
                y += 1;
            }
            if (page.title.length) y += 1;
        }
        systems.forEach((sys) => {
            const tall = sys.bottom - sys.top;
            if (page.systems.length && (y + tall > bottom || score.bars[sys.from].break === 'page')) open();
            sys.y = y - sys.top;
            y += tall + 3;
            page.systems.push(sys);
        });
        // Full pages are filled to the foot.
        pages.forEach((p, i) => {
            const last = p.systems[p.systems.length - 1], end = last.y + last.bottom;
            if (o.height && i < pages.length - 1 && p.systems.length > 1) { const spare = Math.min((bottom - end) / (p.systems.length - 1), 6); p.systems.forEach((s, j) => { s.y += spare * j; }); }
            p.height = o.height ? pageHeight : end + this.margin;
        });
        return { pages: pages.map((p, i) => this.finish(p, i)), systems };
    }

    finish(page, index) {
        const out = { index, width: this.o.width, height: this.o.height || Math.ceil(page.height * this.sp), items: [], bars: [], staves: [] }, sp = this.sp, mx = this.margin;
        const put = (item, dy) => {
            const i = { k: item.k, ref: item.ref };
            const X = (x) => (x + mx) * sp, Y = (y) => (y + dy) * sp;
            if (item.k === 'g') { Object.assign(i, { name: item.name, x: X(item.x), y: Y(item.y), size: item.scale * sp }); if (item.head !== undefined) i.head = item.head; }
            else if (item.k === 'p') i.pts = item.pts.map((v, j) => (j % 2 ? Y(v) : X(v)));
            else if (item.k === 'c') Object.assign(i, { p: item.p.map((v, j) => (j % 2 ? Y(v) : X(v))), thick: item.thick * sp * item.s });
            else Object.assign(i, { text: item.text, x: X(item.x), y: Y(item.y), size: item.size * sp, style: item.style, anchor: item.anchor });
            out.items.push(i);
        };
        for (const t of page.title) put(t, 0);
        for (const sys of page.systems) {
            for (const d of sys.staves) for (const item of d.items) put(item, sys.y + d.y);
            for (const d of sys.staves) out.staves.push({ page: index, system: sys.number, part: d.s.pi, staff: d.s.si, x: (sys.x0 + mx) * sp, width: (sys.width - sys.x0) * sp, y: (sys.y + d.y) * sp, height: 4 * sp });
            for (const item of K.engraveFrame(this, sys)) put(item, sys.y);
            for (const bar of sys.bars) {
                out.bars.push({ bar: bar.b, page: index, system: sys.number, x: (bar.x0 + mx) * sp, width: (bar.x1 - bar.x0) * sp, y: sys.y * sp, height: sys.height * sp,
                    places: bar.cols.map((c) => [c.t * 4, (c.x + mx) * sp]).concat([[this.score.bars[bar.b].length.valueOf() * 4, (bar.x1 + mx) * sp]]) });
            }
        }
        return out;
    }
}

Object.assign(K, { Engraver, textWidth });
})();
