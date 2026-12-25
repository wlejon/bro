// bro.score's player: a score as timed notes, the way a musician would take it.
// Repeats are played out, tempo marks and their words followed, dynamics and
// hairpins turned into loudness, phrases shaped, ornaments written out, and
// small unevennesses added that a seed fixes.
(function () {
'use strict';
const K = globalThis.__bro_score;
const { ZERO, midiOf, diatonicOf, STEPS, mod } = K;

const LOUD = { pppp: 14, ppp: 22, pp: 34, p: 48, mp: 62, mf: 76, f: 92, ff: 108, fff: 120, ffff: 126, n: 6 };
const STABS = { fp: [96, 48], sf: [100, null], sfz: [106, null], sffz: [116, null], fz: [104, null], rf: [96, null], rfz: [98, null] };
const WORDS = [
    [/larghissimo/i, 24], [/grave/i, 40], [/larghetto/i, 63], [/largo/i, 50], [/lento/i, 52], [/adagietto/i, 70], [/adagio/i, 66], [/andantino/i, 88], [/andante/i, 80],
    [/moderato/i, 108], [/allegretto/i, 114], [/allegro (vivace|assai|molto)|molto allegro/i, 152], [/allegro/i, 132], [/vivacissimo/i, 176], [/vivace/i, 160], [/prestissimo/i, 204], [/presto/i, 184],
];
const tempoOfWord = (text) => { const w = WORDS.find((x) => x[0].test(text)); return w ? w[1] : 100; };

/** The bars in the order they are played: repeats, endings, D.C., D.S., Fine and Coda. */
function playOrder(score) {
    const order = [], bars = score.bars, n = bars.length;
    const has = (b, kind) => bars[b].marks.some((m) => m.kind === kind);
    const times = new Map();
    let start = 0, jumped = false, i = 0, pass = 1;
    while (i < n && order.length < 100000) {
        const b = bars[i];
        if (b.repeatStart && start !== i) { start = i; pass = 1; }
        if (b.ending && !(jumped ? isLastEnding(bars, i) : b.ending.includes(pass))) { i++; continue; }
        order.push(i);
        if (jumped && has(i, 'fine')) break;
        if (jumped && has(i, 'tocoda')) {
            const coda = bars.findIndex((_, k) => k > i && has(k, 'coda'));
            if (coda >= 0) { i = coda; start = coda; pass = 1; continue; }
        }
        // Repeats are not taken again after a jump back.
        if (b.repeatEnd && !jumped) {
            const done = (times.get(i) || 0) + 1;
            const wanted = b.ending ? Math.max(b.repeatEnd - 1, b.ending.length) : b.repeatEnd - 1;
            if (done <= wanted) { times.set(i, done); pass++; i = start; continue; }
        }
        if (!jumped && (has(i, 'dc') || has(i, 'ds'))) {
            const segno = has(i, 'ds') ? bars.findIndex((_, k) => has(k, 'segno')) : 0;
            jumped = true;
            i = start = Math.max(0, segno);
            pass = 1;
            continue;
        }
        const next = bars[i + 1];
        // Out of the last ending the passes begin again.
        if (b.ending && next && !next.ending) { pass = 1; start = i + 1; } else if (b.repeatEnd && !(next && next.ending)) { pass = 1; start = i + 1; }
        i++;
    }
    return order;
}
function isLastEnding(bars, i) {
    let k = i;
    while (k < bars.length && bars[k].ending && bars[k].ending.join() === bars[i].ending.join()) k++;
    return !(k < bars.length && bars[k].ending);
}

/** A generator of evenly spread numbers in [0, 1), the same for the same seed. */
function dice(seed) {
    let a = (seed * 2654435761 + 1013904223) >>> 0;
    return () => {
        a = (a + 0x6d2b79f5) >>> 0;
        let t = Math.imul(a ^ (a >>> 15), 1 | a);
        t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
        return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
}

/** Time against place: quarters to seconds through the marks, ritardandos and fermatas. */
class TempoMap {
    constructor(points, holds) {
        // points: {quarter, bpm, to?} where `to` is the tempo a change arrives at by the next point
        this.points = points;
        let t = 0;
        points.forEach((p, i) => {
            p.time = t;
            const next = points[i + 1];
            if (next) t += this.span(p, next.quarter - p.quarter, next.quarter - p.quarter);
        });
        this.holds = holds.sort((a, b) => a.quarter - b.quarter);
    }
    span(p, q, whole) {
        if (p.to === undefined || !whole || Math.abs(p.to - p.bpm) < 1e-6) return q * 60 / p.bpm;
        // The tempo moves evenly with the beats.
        const slope = (p.to - p.bpm) / whole;
        return 60 / slope * Math.log((p.bpm + slope * q) / p.bpm);
    }
    at(quarter) {
        const list = this.points;
        let lo = 0, hi = list.length - 1;
        while (lo < hi) { const m = (lo + hi + 1) >> 1; if (list[m].quarter <= quarter + 1e-9) lo = m; else hi = m - 1; }
        const p = list[lo], next = list[lo + 1];
        let t = p.time + this.span(p, quarter - p.quarter, next ? next.quarter - p.quarter : 0);
        for (const h of this.holds) { if (h.quarter > quarter - 1e-9) break; t += h.extra; }
        return t;
    }
    bpmAt(quarter) { let p = this.points[0]; for (const x of this.points) { if (x.quarter > quarter + 1e-9) break; p = x; } return p.bpm; }
}

/**
 * The score as it is played: {duration, notes, controls, tempos, bars}. A note
 * is {time, duration, part, midi, velocity, quarter, quarters, bar, event, touch}.
 */
function perform(score, options) {
    const o = Object.assign({ seed: 1, human: 1, phrasing: 1, tempo: 1, pedal: 'auto', repeats: true }, options);
    const swing = o.swing === undefined ? score.swing : o.swing;
    const order = o.repeats === false ? score.bars.map((_, i) => i) : playOrder(score);
    const bars = [];
    let q = 0;
    for (const b of order) { bars.push({ bar: b, quarter: q }); q += score.bars[b].length.valueOf() * 4; }
    const total = q;

    // ---- tempo
    const points = [], holds = [], words = [];
    let bpm = 100, before = 100;
    const say = (quarter, v, to) => { const last = points[points.length - 1]; if (last && Math.abs(last.quarter - quarter) < 1e-9) { last.bpm = v; last.to = to; } else points.push({ quarter, bpm: v, to }); };
    say(0, bpm * o.tempo);
    bars.forEach((x) => {
        const list = score.bars[x.bar].tempos.map((t) => ({ at: t.at.valueOf() * 4, bpm: t.bpm * t.unit.valueOf() * 4 }));
        for (const t of list) words.push({ quarter: x.quarter + t.at, bpm: t.bpm });
        score.parts.forEach((p) => { for (const m of p.bars[x.bar].marks) if (m.kind === 'words') words.push({ quarter: x.quarter + m.at.valueOf() * 4, text: m.text }); });
    });
    words.sort((a, b) => a.quarter - b.quarter);
    words.forEach((w, i) => {
        if (w.bpm) { before = bpm; bpm = w.bpm; say(w.quarter, bpm * o.tempo); return; }
        const slow = /\b(rit|ritard|ritardando|rall|rallentando|allarg|allargando|smorz|morendo|calando)/i.test(w.text), fast = /\b(accel|accelerando|stringendo)/i.test(w.text);
        if (/a tempo|tempo primo|tempo i\b/i.test(w.text)) { bpm = before = Math.max(bpm, before); say(w.quarter, bpm * o.tempo); return; }
        if (!slow && !fast) return;
        // Until the next word about tempo, or four bars at most.
        const next = words.slice(i + 1).find((x) => x.bpm || /a tempo|tempo primo/i.test(x.text));
        const end = Math.min(total, next ? next.quarter : total, w.quarter + 16), to = bpm * (slow ? 0.68 : 1.35);
        say(w.quarter, bpm * o.tempo, to * o.tempo);
        before = bpm;
        if (end < total) say(end, to * o.tempo);
    });
    const last = bars.length ? score.bars[bars[bars.length - 1].bar] : null;
    // The end is eased into when nothing says how.
    if (o.phrasing && last && total > 16 && !words.some((w) => w.quarter > total - 12 && !w.bpm)) {
        const from = total - Math.min(last.length.valueOf() * 4, 4), at = points[points.length - 1];
        if (at.quarter < from) say(from, at.bpm, at.bpm * (1 - 0.14 * o.phrasing));
    }
    points.sort((a, b) => a.quarter - b.quarter);
    // A change that goes on to the end arrives there.
    const closing = points[points.length - 1];
    if (closing.to !== undefined) points.push({ quarter: total, bpm: closing.to });

    const fermatas = new Map();
    bars.forEach((x) => score.parts.forEach((p) => p.bars[x.bar].voices.forEach((v) => {
        let at = ZERO;
        for (const e of v) {
            if (e.grace) continue;
            const end = at.add(e.length);
            if (e.fermata) { const id = x.quarter + end.valueOf() * 4 - 1e-4; const k = Math.round(id * 1000), extra = Math.max(0.5, e.length.valueOf() * 4 * 0.7) * 60 / (points[0].bpm); if (!(fermatas.get(k) && fermatas.get(k).extra >= extra)) fermatas.set(k, { quarter: id, extra: Math.min(3, extra) }); }
            at = end;
        }
    })));
    for (const h of fermatas.values()) holds.push(h);
    const map = new TempoMap(points, holds);

    // ---- the swing of offbeat eighths
    const swung = (quarter) => {
        if (!swing || swing <= 0.5) return quarter;
        const beat = Math.floor(quarter + 1e-9), f = quarter - beat;
        // Triplets are where they are already.
        if (Math.abs(f * 4 - Math.round(f * 4)) > 1e-3) return quarter;
        return beat + (f < 0.5 ? f * 2 * swing : swing + (f - 0.5) * 2 * (1 - swing));
    };
    const timeAt = (quarter) => map.at(swung(quarter));

    // ---- notes
    const notes = [], controls = [], lyrics = [];
    const random = dice(o.seed);
    const gauss = () => { let s = 0; for (let i = 0; i < 6; i++) s += random(); return (s - 3) / 1.22; };

    score.parts.forEach((part, pi) => {
        const family = (K.INSTRUMENTS[part.instrument] || {}).family || 'keyboard';
        const levels = levelsOf(score, part, bars);
        const voices = part.bars.reduce((m, b) => Math.max(m, b.voices.length), 0);
        // One player's slow drift against the others.
        let drift = 0;
        const offsets = new Map();
        for (let v = 0; v < voices; v++) {
            const line = [];
            let graces = [];
            const held = new Map();
            bars.forEach((x, xi) => {
                const voice = part.bars[x.bar].voices[v] || [];
                let at = ZERO;
                for (const e of voice) {
                    if (e.grace) { graces.push(e); continue; }
                    const quarter = x.quarter + at.valueOf() * 4, quarters = e.length.valueOf() * 4;
                    if (e.notes.length) {
                        const sound = { e, quarter, quarters, bar: x.bar, at, order: xi, notes: [], graces, staff: e.staff || 0 };
                        for (const n of e.notes) {
                            const m = midiOf(n), was = held.get(m);
                            if (was && Math.abs(was.end - quarter) < 1e-6) { was.quarters += quarters; was.end = quarter + quarters; if (!n.tie) held.delete(m); continue; }
                            const s = { n, midi: m, quarter, quarters, end: quarter + quarters };
                            sound.notes.push(s);
                            if (n.tie) held.set(m, s); else held.delete(m);
                        }
                        if (sound.notes.length) { line.push(sound); for (const l of e.lyrics || []) if (l.verse === 1) lyrics.push({ part: pi, quarter, time: timeAt(quarter), text: l.text + (l.hyphen ? '-' : ' ') }); }
                        graces = [];
                    }
                    at = at.add(e.length);
                }
            });
            line.voice = v;
            shape(line);
            line.forEach((s, i) => {
                const next = line[i + 1], joins = next && Math.abs(next.quarter - s.quarter - s.quarters) < 1e-6;
                const e = s.e, touches = e.articulations || [];
                const id = Math.round(s.quarter * 96);
                // Everything a part strikes at once is moved together.
                if (!offsets.has(id)) { drift = drift * 0.82 + gauss() * 0.0035; offsets.set(id, drift + gauss() * 0.0025); }
                const loose = family === 'drums' ? 0.45 : family === 'voice' || family === 'strings' ? 1.3 : 1;
                const late = o.human * loose * offsets.get(id);
                const start = Math.max(0, timeAt(s.quarter) + late);
                const beat = beatWeight(score.bars[s.bar], s.at);
                let velocity = levels(s.quarter, s.staff) + s.lift * o.phrasing + beat * 5 * o.phrasing + gauss() * 2.4 * o.human;
                if (touches.includes('accent')) velocity += 14;
                if (touches.includes('marcato')) velocity += 20;
                if (touches.includes('tenuto')) velocity += 3;
                if (e.ornaments && e.ornaments.includes('harmonic')) velocity -= 10;

                // How much of its length a note sounds.
                let share = s.slurred ? 1.02 : family === 'keyboard' || family === 'plucked' ? 0.94 : 0.92;
                if (touches.includes('tenuto')) share = 1;
                if (touches.includes('marcato')) share = Math.min(share, 0.8);
                if (touches.includes('staccato')) share = s.slurred ? 0.72 : 0.5;
                if (touches.includes('staccatissimo')) share = 0.3;
                if (s.phraseEnd && !touches.length) share = Math.min(share, 0.86);
                const lengthOf = (n) => {
                    const end = timeAt(n.quarter + n.quarters), full = end - timeAt(n.quarter);
                    // Between separate notes a small gap; a long one loses no more than a tenth of a second.
                    const d = share >= 1 ? full * share : Math.max(full * share, share > 0.9 ? full - 0.09 : 0);
                    return Math.max(0.03, d);
                };
                // What an ornament adds has its place in quarters from its time.
                const quarterLength = (timeAt(s.quarter + s.quarters) - timeAt(s.quarter)) / s.quarters;
                const put = (n, time, duration, v, more) => notes.push(Object.assign({
                    time, duration, part: pi, midi: n.midi === undefined ? midiOf(n) : n.midi, velocity: Math.max(1, Math.min(127, v)),
                    quarter: more && more.quarters ? s.quarter : Math.max(0, s.quarter + (time - start) / quarterLength), quarters: duration / quarterLength, bar: s.bar, order: s.order, at: s.at,
                    event: e, voice: line.voice, legato: !!(s.slurred && joins), touch: touches[0] || '',
                }, more));

                let from = start;
                if (s.graces.length) {
                    const beatLength = timeAt(s.quarter + s.quarters) - timeAt(s.quarter);
                    const slash = s.graces[0].grace === 'acciaccatura';
                    // Crushed before the beat, or leaning on it for half the note.
                    const each = slash ? Math.min(0.07, beatLength * 0.2) : s.graces.length === 1 ? beatLength / 2 : Math.min(0.11, beatLength / 2 / s.graces.length);
                    const first = slash ? Math.max(0, start - each * s.graces.length) : start;
                    s.graces.forEach((g, k) => g.notes.forEach((n) => put(Object.assign({}, n, { midi: midiOf(n) }), first + k * each, each * 1.03, velocity - (slash ? 10 : -2), { grace: true })));
                    if (!slash) from = start + each * s.graces.length;
                }
                const taken = from - start;
                const chord = s.notes.slice().sort((a, b) => a.midi - b.midi), top = chord[chord.length - 1];
                const ornament = (e.ornaments || []).find((x) => ['trill', 'mordent', 'prall', 'turn', 'invertedturn', 'gliss'].includes(x));
                chord.forEach((n, k) => {
                    let duration = Math.max(0.03, lengthOf(n) - taken), time = from;
                    // A chord is rolled when marked, and never quite together.
                    if (e.arpeggio) { const step = Math.min(0.045, duration / 3 / chord.length); time += step * k; duration = Math.max(0.03, duration - step * k); }
                    else if (chord.length > 1 && o.human && family !== 'drums') time = Math.max(0, time + (n === top ? -0.006 : random() * 0.008) * o.human);
                    // The melody stands over its chord.
                    const vel = velocity + (chord.length > 1 ? (n === top ? 3 : -5) * o.phrasing : 0) - (v % 4 ? 4 * o.phrasing : 0);
                    if (e.tremolo && e.tremolo > 0 && family !== 'strings' || e.tremolo && family === 'strings') {
                        const step = 1 / 2 ** e.tremolo, count = Math.max(1, Math.round(n.quarters / step));
                        for (let j = 0; j < count; j++) { const a = timeAt(n.quarter + j * step) + late, b = timeAt(n.quarter + (j + 1) * step) + late; put(n, Math.max(0, a), Math.max(0.02, (b - a) * 0.95), vel - (j % 2 ? 6 : 0) + gauss() * 2 * o.human, { quarter: n.quarter + j * step, quarters: step }); }
                    } else if (ornament && n === top) ornamented(ornament, n, time, duration, vel, s, score, next, put);
                    else put(n, time, duration, vel, { quarters: n.quarters });
                });
            });
        }
        pedals(score, part, pi, bars, timeAt, o, controls, family);
        if (part.bars.some((b) => b.marks.some((m) => m.kind === 'wedge')) && ['strings', 'brass', 'woodwind', 'voice', 'synth'].includes(family)) swells(part, pi, bars, timeAt, controls);
    });

    notes.sort((a, b) => a.time - b.time || a.part - b.part || a.midi - b.midi);
    controls.sort((a, b) => a.time - b.time);
    // The same key again before it is let go: the first is cut.
    const down = new Map();
    for (const n of notes) {
        const id = n.part * 128 + n.midi, was = down.get(id);
        if (was && was.time + was.duration > n.time - 0.004 && was.voice === n.voice) was.duration = Math.max(0.02, n.time - was.time - 0.004);
        down.set(id, n);
    }
    const end = notes.reduce((m, n) => Math.max(m, n.time + n.duration), timeAt(total));
    return {
        duration: end, notes, controls, lyrics,
        tempos: map.points.map((p) => ({ quarter: p.quarter, time: map.at(p.quarter), bpm: p.bpm })),
        bars: bars.map((b, i) => ({ bar: b.bar, order: i, quarter: b.quarter, time: timeAt(b.quarter) })),
        quarters: total,
        /** Seconds at a place in quarters of what is played. */
        timeAt,
    };
}

// How strong a place in a bar is: 1 the downbeat, less the finer it lies.
function beatWeight(bar, at) {
    if (at.n === 0) return 1;
    const { starts } = K.beatsOf(bar.time), i = starts.findIndex((s) => s.eq(at));
    if (i < 0) return -0.6;
    return starts.length === 4 && i === 2 ? 0.5 : -0.1;
}

// Loudness against place, of a part: marks and hairpins, for each staff.
function levelsOf(score, part, bars) {
    const lists = [];
    for (let s = 0; s < part.staves; s++) lists.push([]);
    bars.forEach((x, xi) => {
        for (const m of part.bars[x.bar].marks) {
            const quarter = x.quarter + m.at.valueOf() * 4, own = m.staff || 0;
            // A mark on the upper of two staves speaks for both, unless the lower has its own there.
            const to = own === 0 ? lists.map((_, i) => i).filter((i) => i === 0 || !part.bars[x.bar].marks.some((k) => k.staff === i && k.kind === m.kind && k.at.eq(m.at))) : [own];
            if (m.kind === 'dynamic') for (const i of to) lists[i] && lists[i].push({ quarter, value: m.value });
            if (m.kind === 'wedge' && m.end) {
                // The end in the order of playing: the first time that bar comes after this.
                let k = xi;
                while (k < bars.length && bars[k].bar !== m.end.bar) k++;
                if (k < bars.length) for (const i of to) lists[i] && lists[i].push({ quarter, wedge: m.type === 'crescendo' ? 1 : -1, end: bars[k].quarter + m.end.at.valueOf() * 4 });
            }
        }
    });
    const base = 72;
    const curves = lists.map((list) => {
        list.sort((a, b) => a.quarter - b.quarter || (a.wedge ? 1 : 0) - (b.wedge ? 1 : 0));
        const out = [{ quarter: 0, level: base }];
        const stabs = [];
        let level = base;
        list.forEach((m, i) => {
            if (m.value !== undefined) {
                if (STABS[m.value]) { stabs.push({ quarter: m.quarter, level: STABS[m.value][0] }); if (STABS[m.value][1] === null) return; level = STABS[m.value][1]; }
                else level = LOUD[m.value] || level;
                out.push({ quarter: m.quarter, level });
            } else {
                // To the next mark when it is where the hairpin ends, or a step up or down.
                const goal = list.slice(i + 1).find((k) => k.value !== undefined && LOUD[k.value] && k.quarter >= m.end - 0.01 && k.quarter <= m.end + 1.01);
                let to = goal ? LOUD[goal.value] : level + m.wedge * 18;
                if ((to - level) * m.wedge <= 0) to = level + m.wedge * 14;
                to = Math.max(16, Math.min(124, to));
                out.push({ quarter: m.quarter, level, to, end: m.end });
                level = to;
                out.push({ quarter: m.end, level });
            }
        });
        return { out, stabs };
    });
    return (quarter, staff) => {
        const { out, stabs } = curves[staff] || curves[0];
        const stab = stabs.find((s) => Math.abs(s.quarter - quarter) < 0.02);
        if (stab) return stab.level;
        let lo = 0, hi = out.length - 1;
        while (lo < hi) { const m = (lo + hi + 1) >> 1; if (out[m].quarter <= quarter + 1e-6) lo = m; else hi = m - 1; }
        const p = out[lo];
        return p.to === undefined || p.end <= p.quarter ? p.level : p.level + (p.to - p.level) * Math.min(1, (quarter - p.quarter) / (p.end - p.quarter));
    };
}

// Phrases: a slur, or what lies between rests and long notes, is an arch that
// leans towards its highest point.
function shape(line) {
    let slur = 0;
    for (const s of line) {
        const starts = (s.e.slurStart || []).length, ends = (s.e.slurEnd || []).length;
        slur += starts;
        s.slurred = slur > ends;
        slur = Math.max(0, slur - ends);
        s.lift = 0;
    }
    const close = (from, to) => {
        const n = to - from + 1;
        if (n < 3) return;
        const pitches = line.slice(from, to + 1).map((s) => Math.max(...s.notes.map((x) => x.midi)));
        const mean = pitches.reduce((a, b) => a + b, 0) / n;
        let peak = 0;
        pitches.forEach((p, i) => { if (p > pitches[peak] || p === pitches[peak] && i < n * 0.75) peak = i; });
        const top = Math.max(0.3, Math.min(0.8, peak / (n - 1)));
        for (let i = 0; i < n; i++) {
            const x = i / (n - 1), arch = x < top ? x / top : (1 - x) / (1 - top);
            line[from + i].lift = arch * 9 - 4 + Math.max(-4, Math.min(4, (pitches[i] - mean) * 0.45));
        }
        line[to].phraseEnd = true;
    };
    let from = 0;
    for (let i = 0; i < line.length; i++) {
        const s = line[i], next = line[i + 1];
        const gap = next && next.quarter - s.quarter - s.quarters > 0.24, long = next && !s.slurred && s.quarters >= 1.5 && s.quarters > 2 * next.quarters && i - from >= 4;
        if (!next || gap || long || i - from > 24 && !s.slurred && next.at.n === 0 || (s.e.ornaments || []).includes('breath')) { close(from, i); from = i + 1; }
    }
}

function neighbour(n, score, bar, steps) {
    const d = diatonicOf(n) + steps, step = STEPS[mod(d, 7)];
    return midiOf({ step, octave: Math.floor(d / 7), alter: K.keyAlter(score.bars[bar].key.fifths, step) });
}
function ornamented(kind, n, time, duration, velocity, s, score, next, put) {
    const up = neighbour(n.n, score, s.bar, 1), low = Math.max(neighbour(n.n, score, s.bar, -1), n.midi - 2), under = kind === 'mordent' ? low : n.midi - 1;
    const run = (list, each, rest) => {
        let t = time;
        list.forEach((m) => { put({ midi: m }, t, each * 1.02, velocity - (m === n.midi ? 0 : 4)); t += each; });
        if (rest) put(n, t, Math.max(0.03, duration - (t - time)), velocity - 2);
    };
    if (kind === 'trill') {
        // From the upper note, a little faster as it goes, with a turn at the end of a long one.
        const each = Math.min(0.085, duration / 4), count = Math.max(3, Math.floor(duration / each));
        let t = time;
        for (let i = 0; i < count; i++) {
            const last = i === count - 1, turn = count > 9 && next && i === count - 2;
            const w = each * (1.12 - 0.24 * i / count);
            const m = turn ? low : last ? n.midi : i % 2 ? n.midi : up;
            const d = last ? Math.max(0.03, time + duration - t) : w;
            put({ midi: m }, t, d * 1.01, velocity - (i % 2 ? 0 : 5) + (i === 0 ? 4 : 0));
            t += w;
            if (t >= time + duration - 0.02) break;
        }
        return;
    }
    const quick = Math.min(0.07, duration / 5);
    if (kind === 'mordent') run([n.midi, low], quick, true);
    else if (kind === 'prall') run([n.midi, up], quick, true);
    else if (kind === 'turn') run([up, n.midi, under, n.midi].slice(0, 3), Math.min(0.09, duration / 5), true);
    else if (kind === 'invertedturn') run([under, n.midi, up], Math.min(0.09, duration / 5), true);
    else if (kind === 'gliss' && next) {
        const to = Math.max(...next.notes.map((x) => x.midi)), dir = Math.sign(to - n.midi), count = Math.max(0, Math.abs(to - n.midi) - 1);
        const slide = Math.min(duration * 0.5, count * 0.05), each = slide / (count || 1);
        put(n, time, duration - slide, velocity);
        for (let i = 1; i <= count; i++) put({ midi: n.midi + dir * i }, time + duration - slide + (i - 1) * each, each * 1.1, velocity - 6);
    } else put(n, time, duration, velocity);
}

// The sustain pedal: as marked, or changed with the harmony on a piano.
function pedals(score, part, pi, bars, timeAt, o, controls, family) {
    const press = (quarter, down, lag) => controls.push({ time: Math.max(0, timeAt(quarter) + lag), quarter, part: pi, number: 64, value: down ? 127 : 0 });
    let marked = false;
    bars.forEach((x, xi) => {
        for (const m of part.bars[x.bar].marks) if (m.kind === 'pedal') {
            marked = true;
            let k = xi;
            while (m.end && k < bars.length && bars[k].bar !== m.end.bar) k++;
            press(x.quarter + m.at.valueOf() * 4, true, 0.03);
            if (m.end && k < bars.length) press(bars[k].quarter + m.end.at.valueOf() * 4, false, -0.02);
        }
    });
    if (marked || o.pedal !== 'auto' || !['piano', 'electric piano', 'harp', 'vibraphone'].includes(part.instrument)) return;
    // Pedalled where the left hand breaks its chords or notes are slurred, not
    // where it is all detached, and never through a stepwise bass.
    const events = [...score.events(part)].filter((x) => x.event.notes.length && !x.event.grace);
    if (!events.length) return;
    const dry = events.filter((x) => (x.event.articulations || []).some((a) => a.startsWith('stacc'))).length / events.length;
    if (dry > 0.3) return;
    const byBar = new Map();
    for (const x of events) { if (!byBar.has(x.bar)) byBar.set(x.bar, []); byBar.get(x.bar).push(x); }
    let down = false;
    for (const x of bars) {
        const list = byBar.get(x.bar);
        const beats = K.beatsOf(score.bars[x.bar].time).starts;
        let set = null;
        for (const b of beats) {
            if (b.cmp(score.bars[x.bar].length) >= 0) break;
            const here = (list || []).filter((y) => y.at.cmp(b) >= 0 && (beats[beats.indexOf(b) + 1] ? y.at.cmp(beats[beats.indexOf(b) + 1]) < 0 : true));
            const pcs = new Set(here.flatMap((y) => y.event.notes.map((n) => mod(midiOf(n), 12))));
            const quarter = x.quarter + b.valueOf() * 4;
            const clash = set && [...pcs].some((p) => !set.has(p) && (set.has(mod(p + 1, 12)) || set.has(mod(p - 1, 12))));
            const low = here.length && Math.min(...here.flatMap((y) => y.event.notes.map(midiOf))) < 55;
            if (!pcs.size) continue;
            if (set === null || clash || low && [...pcs].filter((p) => !set.has(p)).length > 1) {
                if (down) press(quarter, false, -0.01);
                press(quarter, true, 0.07);
                down = true;
                set = pcs;
            } else for (const p of pcs) set.add(p);
        }
    }
    if (down) { const last = bars[bars.length - 1]; press(last.quarter + score.bars[last.bar].length.valueOf() * 4, false, 0.1); }
}

// Held notes grow through a hairpin: expression, controller 11.
function swells(part, pi, bars, timeAt, controls) {
    bars.forEach((x, xi) => {
        for (const m of part.bars[x.bar].marks) if (m.kind === 'wedge' && m.end) {
            let k = xi;
            while (k < bars.length && bars[k].bar !== m.end.bar) k++;
            if (k >= bars.length) continue;
            const from = x.quarter + m.at.valueOf() * 4, to = bars[k].quarter + m.end.at.valueOf() * 4;
            // Only where a note is held through it; the others have their own loudness.
            const held = part.bars[x.bar].voices.some((v) => { let at = ZERO; return v.some((e) => { const a = x.quarter + at.valueOf() * 4, b = a + e.length.valueOf() * 4; if (!e.grace) at = at.add(e.length); return e.notes.length && b - a >= 2 && a <= from + 0.01 && b > from + 0.5; }); });
            if (!held || to <= from) continue;
            const up = m.type === 'crescendo', steps = 16;
            for (let i = 0; i <= steps; i++) { const q = from + (to - from) * i / steps, f = i / steps; controls.push({ time: timeAt(q), quarter: q, part: pi, number: 11, value: up ? 84 + 43 * f : 127 - 50 * f }); }
            controls.push({ time: timeAt(to) + 0.02, quarter: to, part: pi, number: 11, value: 127 });
        }
    });
}

/** A performance onto a broaudio Sequence (AudioContext.createSequence): its tempo is set to 60, so a beat is a second. */
function toSequence(score, sequence, options) {
    const o = options || {}, p = score.notes ? score : perform(score, o);
    sequence.setBPM(60);
    for (const n of p.notes) if (o.part === undefined || o.part === n.part) sequence.addNote(n.time, n.midi, n.velocity / 127, n.duration);
    return p;
}

Object.assign(K, { perform, playOrder, toSequence, tempoOfWord, dice });
})();
