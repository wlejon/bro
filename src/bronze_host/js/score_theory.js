// bro.score's harmony: intervals and transposition that keep the spelling,
// chord symbols, finding keys, and chords by roman numeral. And which drum is
// written where.
(function () {
'use strict';
const K = globalThis.__bro_score;
const { STEPS, SEMITONES, ZERO, Fraction, pc, midiOf, diatonicOf, fifthsOf, fromFifths, spellMidi, accidentalText, parsePitch } = K;
const mod = (a, b) => ((a % b) + b) % b;

// ---- intervals ---------------------------------------------------------------------

const PERFECT = new Set([0, 3, 4]);
/** 'M3', '-m3', 'P5', 'A4', 'd5', 'P8', {steps, semitones}, or semitones (the plain spelling). */
function parseInterval(v) {
    if (v && typeof v === 'object') return { steps: v.steps | 0, semitones: v.semitones | 0 };
    if (typeof v === 'number') {
        const up = Math.abs(v), steps = [0, 1, 1, 2, 2, 3, 3, 4, 5, 5, 6, 6][up % 12] + 7 * Math.floor(up / 12);
        return v < 0 ? { steps: -steps, semitones: v } : { steps, semitones: v };
    }
    const m = /^([+-])?(P|M|m|A|d|AA|dd)(\d+)$/.exec(String(v).trim());
    if (!m || m[3] === '0') throw new TypeError(`bro.score: '${v}' is not an interval like M3, -m3 or P5`);
    const steps = Number(m[3]) - 1, simple = steps % 7, q = m[2];
    if (PERFECT.has(simple) ? q === 'M' || q === 'm' : q === 'P') throw new TypeError(`bro.score: there is no interval '${v}'`);
    let semitones = SEMITONES[simple] + 12 * Math.floor(steps / 7);
    if (q === 'm') semitones--;
    if (q === 'A') semitones++;
    if (q === 'AA') semitones += 2;
    if (q === 'd') semitones -= PERFECT.has(simple) ? 1 : 2;
    if (q === 'dd') semitones -= PERFECT.has(simple) ? 2 : 3;
    return m[1] === '-' ? { steps: -steps, semitones: -semitones } : { steps, semitones };
}
/** The interval from a to b, as a name: 'M3', '-P5'. */
function intervalName(a, b) {
    let steps = diatonicOf(b) - diatonicOf(a), semitones = midiOf(b) - midiOf(a), sign = '';
    if (steps < 0 || steps === 0 && semitones < 0) { sign = '-'; steps = -steps; semitones = -semitones; }
    const simple = steps % 7, off = semitones - SEMITONES[simple] - 12 * Math.floor(steps / 7);
    const q = PERFECT.has(simple) ? { 0: 'P', 1: 'A', '-1': 'd', 2: 'AA', '-2': 'dd' }[off] : { 0: 'M', '-1': 'm', 1: 'A', '-2': 'd', 2: 'AA', '-3': 'dd' }[off];
    return `${sign}${q || '?'}${steps + 1}`;
}

/** A note moved by an interval, everything else about it kept. */
function shiftNote(n, by) {
    const octave = n.octave === undefined ? 4 : n.octave;
    const from = { step: n.step, alter: n.alter, octave };
    const d = diatonicOf(from) + by.steps, midi = midiOf(from) + by.semitones;
    const step = STEPS[mod(d, 7)], oct = Math.floor(d / 7);
    const alter = midi - midiOf({ step, alter: 0, octave: oct });
    // Past a double sharp or flat it is spelled anew.
    const to = Math.abs(alter) > 2 ? spellMidi(midi, 0) : { step, alter, octave: oct };
    return Object.assign({}, n, to);
}
const fifthsBy = (by) => fifthsOf(shiftNote({ step: 'D', alter: 0, octave: 4 }, by)) - 2;
/** A key signature moved by an interval, within seven sharps or flats. */
function shiftFifths(fifths, by) {
    let f = fifths + fifthsBy(by);
    while (f > 7) f -= 12;
    while (f < -7) f += 12;
    return f;
}

/** The score moved by an interval, or to a key: {to: 'Bb', direction: 'up'|'down'|'near', parts}. */
function transpose(score, by, options) {
    const o = Object.assign({}, typeof by === 'object' && by.to !== undefined ? by : null, options);
    const s = score.clone();
    let move;
    if (o.to !== undefined) {
        const from = s.bars[0].key, to = K.parseKey(o.to), f = to.fifths - from.fifths;
        const n = fromFifths(f), steps = STEPS.indexOf(n.step);
        move = { steps, semitones: SEMITONES[steps] + n.alter };
        const down = o.direction === 'down' || o.direction !== 'up' && move.semitones > 6;
        if (down) move = { steps: move.steps - 7, semitones: move.semitones - 12 };
    } else {
        move = parseInterval(by);
        if (typeof by === 'number') {
            // Of the spellings, the one whose key has the fewest signs.
            const f = s.bars.length ? s.bars[0].key.fifths : 0;
            const other = [move, { steps: move.steps + 1, semitones: by }, { steps: move.steps - 1, semitones: by }].filter((m) => Math.abs(fifthsBy(m)) <= 7);
            other.sort((a, b) => Math.abs(f + fifthsBy(a)) - Math.abs(f + fifthsBy(b)));
            move = other[0];
        }
    }
    const only = o.parts ? new Set(o.parts.map((p) => (typeof p === 'number' ? p : s.parts.findIndex((x) => x.name === p)))) : null;
    // A key past seven signs is written as its neighbour, and so are the notes.
    const spare = s.bars.map((b) => { const f = b.key.fifths + fifthsBy(move); return f > 7 ? 1 : f < -7 ? -1 : 0; });
    const respell = [move, { steps: move.steps + 1, semitones: move.semitones }, { steps: move.steps - 1, semitones: move.semitones }];
    const moveAt = (b) => (spare[b] > 0 ? respell[1] : spare[b] < 0 ? respell[2] : move);
    if (!only) s.bars.forEach((b, i) => { b.key = { fifths: shiftFifths(b.key.fifths, moveAt(i)), mode: b.key.mode }; });
    s.parts.forEach((p, i) => {
        if (p.percussion || only && !only.has(i)) return;
        p.bars.forEach((bar, b) => {
            const m = moveAt(b);
            for (const v of bar.voices) for (const e of v) e.notes = e.notes.map((n) => shiftNote(n, m));
            bar.chords = bar.chords.map((c) => {
                const strip = (n) => { const x = shiftNote(Object.assign({ octave: 4 }, n), m); return { step: x.step, alter: x.alter }; };
                return Object.assign({}, c, chordOf(strip(c.root), c.kind, c.bass ? strip(c.bass) : null));
            });
        });
    });
    return s;
}

// ---- chord symbols ----------------------------------------------------------------------

const DEGREE = { 1: 0, 2: 2, 3: 4, 4: 5, 5: 7, 6: 9, 7: 10, 9: 14, 10: 16, 11: 17, 13: 21 };

/** The degrees and semitones a kind ('m7b5', 'maj9', '7sus4') asks for, or null. */
function kindTones(kind) {
    let s = kind.replace(/[()\s,]/g, '').replace(/Δ7?|△7?/g, 'maj7').replace(/ø7?/g, 'm7b5').replace(/[°º]/g, 'dim').replace(/♭/g, 'b').replace(/♯/g, '#').replace(/^-/, 'm').replace(/^\+/, 'aug').replace(/^o(?=7|$)/, 'dim');
    const t = new Map([[1, 0], [3, 4], [5, 7]]);
    const eat = (re) => { const m = re.exec(s); if (m) s = s.slice(m[0].length); return m; };
    let q = '', major7 = false;
    if (eat(/^(maj|ma|M)(?=$|[^i])/)) { q = 'maj'; major7 = true; }
    else if (eat(/^(min|mi|m)/)) { q = 'min'; t.set(3, 3); }
    else if (eat(/^dim/)) { q = 'dim'; t.set(3, 3); t.set(5, 6); }
    else if (eat(/^aug/)) { q = 'aug'; t.set(5, 8); }
    if (q === 'min' && eat(/^(maj|Maj|M)(?=\d)/)) major7 = true;
    const n = eat(/^(6\/?9|13|11|9|7|6|5|2(?!\d)|4(?!\d))/);
    if (n) {
        const d = n[1].replace('/', '');
        if (d === '69') { t.set(6, 9); t.set(9, 14); }
        else if (d === '6') t.set(6, 9);
        else if (d === '5') t.delete(3);
        else if (d === '2') t.set(9, 14);
        else if (d === '4') t.set(11, 17);
        else {
            t.set(7, major7 ? 11 : q === 'dim' ? 9 : 10);
            if (Number(d) >= 9) t.set(9, 14);
            if (Number(d) >= 11) { t.set(11, 17); if (t.get(3) === 4 && d === '13') t.delete(11); }
            if (Number(d) === 13) t.set(13, 21);
        }
    }
    let m;
    while (s) {
        if ((m = eat(/^sus(2|4)?/))) { t.delete(3); if (m[1] === '2') t.set(2, 2); else t.set(4, 5); }
        else if ((m = eat(/^(maj|M)7/))) t.set(7, 11);
        else if ((m = eat(/^add(b|#)?(\d+)/)) && DEGREE[m[2]] !== undefined) t.set(Number(m[2]), DEGREE[m[2]] + (m[1] === 'b' ? -1 : m[1] ? 1 : 0));
        else if ((m = eat(/^(?:no|omit)(\d)/))) t.delete(Number(m[1]));
        else if ((m = eat(/^(b|#|\+|-)(\d+)/)) && DEGREE[m[2]] !== undefined) {
            const d = Number(m[2]), v = DEGREE[d] + (m[1] === 'b' || m[1] === '-' ? -1 : 1);
            if (d === 9 && t.has(9) && t.get(9) !== 14) t.set(9.5, v); else t.set(d, v);
        } else if ((m = eat(/^alt/))) { t.set(7, 10); t.set(5, 8); t.set(9, 13); t.set(9.5, 15); }
        else return null;
    }
    return [...t].sort((a, b) => a[1] - b[1]);
}
const nameOf = (n) => n.step + accidentalText(n.alter);
function chordOf(root, kind, bass) {
    const tones = kindTones(kind);
    if (!tones) return null;
    return { root, kind, bass: bass || null, text: `${nameOf(root)}${kind}${bass ? `/${nameOf(bass)}` : ''}`, tones };
}
/** 'F#m7b5/A' as {root, kind, bass, text, tones: [[degree, semitones]]}; lenient gives null for what is not one. */
function parseChord(text, lenient) {
    if (text && typeof text === 'object') return text;
    const m = /^\s*([A-G])(##|#|bb|b|♯|♭)?(.*?)(?:\/([A-G])(##|#|bb|b|♯|♭)?)?\s*$/.exec(String(text));
    const signs = { '#': 1, '♯': 1, '##': 2, b: -1, '♭': -1, bb: -2 };
    const c = m && chordOf({ step: m[1], alter: signs[m[2]] || 0 }, m[3].trim(), m[4] ? { step: m[4], alter: signs[m[5]] || 0 } : null);
    if (!c && !lenient) throw new TypeError(`bro.score: '${text}' is not a chord like Am7 or F#m7b5/A`);
    return c;
}
/** Its notes, spelled, from the root up, without octaves. */
function chordPitches(c) {
    c = parseChord(c);
    const root = Object.assign({ octave: 4 }, c.root);
    return c.tones.map(([d, semis]) => { const n = shiftNote(root, { steps: Math.floor(d) - 1, semitones: semis }); return { step: n.step, alter: n.alter, degree: Math.floor(d) }; });
}

const XML_KINDS = {
    major: '', minor: 'm', augmented: 'aug', diminished: 'dim', dominant: '7', 'major-seventh': 'maj7', 'minor-seventh': 'm7', 'diminished-seventh': 'dim7',
    'augmented-seventh': 'aug7', 'half-diminished': 'm7b5', 'major-minor': 'mMaj7', 'major-sixth': '6', 'minor-sixth': 'm6', 'dominant-ninth': '9', 'major-ninth': 'maj9',
    'minor-ninth': 'm9', 'dominant-11th': '11', 'major-11th': 'maj11', 'minor-11th': 'm11', 'dominant-13th': '13', 'major-13th': 'maj13', 'minor-13th': 'm13',
    'suspended-second': 'sus2', 'suspended-fourth': 'sus4', power: '5',
};
const chordFromXml = (kind, text) => (XML_KINDS[kind] !== undefined ? XML_KINDS[kind] : text && kindTones(text) ? text : '');
function chordToXml(c) {
    const same = Object.keys(XML_KINDS).find((k) => XML_KINDS[k] === c.kind);
    if (same) return same;
    const want = JSON.stringify(c.tones);
    return Object.keys(XML_KINDS).find((k) => JSON.stringify(kindTones(XML_KINDS[k])) === want) || 'other';
}

// ---- keys --------------------------------------------------------------------------------------

const MAJOR = [6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88], MINOR = [6.33, 2.68, 3.52, 5.38, 2.6, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17];
function centred(p) { const m = p.reduce((a, b) => a + b, 0) / 12, d = p.map((x) => x - m), n = Math.sqrt(d.reduce((a, b) => a + b * b, 0)); return d.map((x) => x / (n || 1)); }
const PROFILE = { major: centred(MAJOR), minor: centred(MINOR) };
/** How well each of the 24 keys fits twelve weights: correlation. */
function keyFits(weights) {
    const w = centred(weights), out = [];
    for (const mode of ['major', 'minor']) for (let t = 0; t < 12; t++) {
        let r = 0;
        for (let i = 0; i < 12; i++) r += w[(i + t) % 12] * PROFILE[mode][i];
        let fifths = mod(t * 7, 12) - (mode === 'minor' ? 3 : 0);
        if (fifths > 6) fifths -= 12;
        out.push({ fifths, mode, fit: r });
    }
    return out;
}
/** The key of notes [{midi, weight}] or of a score. */
function findKey(notes) {
    const w = new Array(12).fill(0);
    let spelled = 0, count = 0;
    if (notes instanceof K.Score) {
        for (const x of notes.events()) if (!notes.parts[x.part].percussion && !x.event.grace) for (const n of x.event.notes) { w[pc(n)] += x.event.length.valueOf(); spelled += fifthsOf(n); count++; }
    } else for (const n of notes) w[mod(n.midi, 12)] += n.weight === undefined ? 1 : n.weight;
    const best = keyFits(w).reduce((a, b) => (b.fit > a.fit ? b : a));
    let fifths = best.fifths;
    // Six sharps or six flats, as the notes are spelled.
    if (count && Math.abs(fifths) >= 5) { const centre = spelled / count - 2; if (Math.abs(fifths + 12 - centre) < Math.abs(fifths - centre)) fifths += 12; else if (Math.abs(fifths - 12 - centre) < Math.abs(fifths - centre)) fifths -= 12; }
    if (fifths > 7) fifths -= 12;
    if (fifths < -7) fifths += 12;
    return { fifths, mode: best.mode };
}

// ---- roman numerals ------------------------------------------------------------------------------

const NUMERALS = ['I', 'II', 'III', 'IV', 'V', 'VI', 'VII'];
const SCALE = { major: [0, 2, 4, 5, 7, 9, 11], minor: [0, 2, 3, 5, 7, 8, 10] };
const scaleOf = (key) => {
    if (key.mode === 'minor' || key.mode === 'major') return SCALE[key.mode];
    const t = fifthsOf(K.tonicOf(key)), root = STEPS.indexOf(K.tonicOf(key).step);
    return [0, 1, 2, 3, 4, 5, 6].map((i) => { const step = STEPS[(root + i) % 7]; return mod((fifthsOf({ step, alter: K.keyAlter(key.fifths, step) + 0 }) - t) * 7, 12); });
};
const qualityOf = (c) => {
    const t = new Map(c.tones), third = t.get(3), fifth = t.get(5), seventh = t.get(7);
    return { minor: third === 3, dim: third === 3 && fifth === 6, aug: third === 4 && fifth === 8, seventh };
};
const INVERSIONS = { 3: ['', '6', '64'], 4: ['7', '65', '43', '42'] };

/** A chord in a key: 'V7', 'ii6', 'bVI', 'viio7'. `bass` is the lowest note sounding. */
function romanOf(chord, key, bass) {
    const c = parseChord(chord);
    key = K.parseKey(key);
    const tonic = K.tonicOf(key);
    const degree = mod(STEPS.indexOf(c.root.step) - STEPS.indexOf(tonic.step), 7);
    const semis = mod(pc(Object.assign({ octave: 4 }, c.root)) - pc(tonic), 12);
    let off = mod(semis - scaleOf(key)[degree] + 6, 12) - 6;
    const q = qualityOf(c);
    // The leading note's chord is vii in minor too.
    if (key.mode === 'minor' && degree === 6 && off === 1 && q.dim) off = 0;
    let s = NUMERALS[degree];
    if (q.minor) s = s.toLowerCase();
    if (q.dim) s += q.seventh === 10 ? 'ø' : 'o';
    if (q.aug) s += '+';
    if (q.seventh === 11) s += 'maj';
    const low = bass || c.bass, stack = c.tones.filter((t) => [1, 3, 5, 7].includes(t[0]));
    let inversion = 0;
    if (low) { const at = mod(pc(Object.assign({ octave: 4 }, low)) - pc(Object.assign({ octave: 4 }, c.root)), 12); inversion = Math.max(0, stack.findIndex((t) => t[1] % 12 === at)); }
    s += q.seventh !== undefined ? INVERSIONS[4][inversion] : INVERSIONS[3][inversion] || '';
    const sus = c.tones.some((t) => t[0] === 4 && !c.tones.some((u) => u[0] === 3));
    return (off < 0 ? 'b'.repeat(-off) : '#'.repeat(off)) + s + (sus ? 'sus' : '');
}

const TEMPLATES = ['', 'm', '7', 'm7', 'maj7', 'dim', 'm7b5', 'dim7', 'aug', 'sus4', '6'].map((kind) => ({ kind, set: kindTones(kind).map((t) => t[1] % 12), cost: { '': 0, m: 0, 7: 0.03, m7: 0.05, maj7: 0.06, dim: 0.05, m7b5: 0.07, dim7: 0.07, aug: 0.12, sus4: 0.14, 6: 0.16 }[kind] }));

/** The chord twelve weights make over a bass, with how sure: {chord, fit}, or null. */
function chordFrom(weights, bassPc, spell) {
    const total = weights.reduce((a, b) => a + b, 0);
    if (!total) return null;
    let best = null;
    for (let root = 0; root < 12; root++) for (const t of TEMPLATES) {
        let inside = 0, missing = 0;
        t.set.forEach((s, i) => { const w = weights[(root + s) % 12]; inside += w; if (w < total * 0.03) missing += i === 1 ? 0.22 : i === 0 ? 0.3 : i === 2 ? 0.05 : 0.2; });
        const fit = inside / total - missing - t.cost + (bassPc === root ? 0.12 : t.set.some((s) => (root + s) % 12 === bassPc) ? 0 : -0.15);
        if (!best || fit > best.fit) best = { root, kind: t.kind, fit };
    }
    const r = spell(best.root);
    return { chord: chordOf({ step: r.step, alter: r.alter }, best.kind, null), fit: Math.max(0, Math.min(1, best.fit)) };
}

/**
 * Keys and chords: { key, keys: [{bar, key}], chords: [{bar, at, length, chord, roman, key, bass, fit}], cadences }.
 * Chords are looked for on every beat, and on halves of a beat when options.finer.
 */
function analyse(score, options) {
    const o = options || {};
    const notes = [];
    for (const x of score.events()) if (!score.parts[x.part].percussion && !x.event.grace)
        for (const n of x.event.notes) notes.push({ from: x.time.valueOf(), to: x.time.add(x.event.length).valueOf(), n, midi: midiOf(n), bar: x.bar });
    notes.sort((a, b) => a.from - b.from);

    // A key to every bar, from the bars about it, changing only for good reason.
    const barWeights = score.bars.map(() => new Array(12).fill(0));
    for (const x of notes) barWeights[x.bar][pc(x.n)] += x.to - x.from;
    const home = o.key ? K.parseKey(o.key) : findKey(score);
    const fits = score.bars.map((_, b) => {
        const w = new Array(12).fill(0);
        for (let i = Math.max(0, b - 2); i <= Math.min(score.bars.length - 1, b + 2); i++) for (let k = 0; k < 12; k++) w[k] += barWeights[i][k] * (1 - Math.abs(i - b) * 0.25);
        return keyFits(w);
    });
    const from = [];
    let cost = null;
    fits.forEach((f, b) => {
        const back = new Array(24), now = new Array(24);
        const top = cost ? cost.indexOf(Math.max(...cost)) : 0;
        for (let k = 0; k < 24; k++) {
            const stay = cost ? cost[k] : f[k].fifths === mod(home.fifths + 5, 12) - 5 && f[k].mode === home.mode ? 0.6 : 0, change = cost ? cost[top] - 0.7 : -1;
            back[k] = change > stay ? top : k;
            now[k] = Math.max(stay, change) + f[k].fit;
        }
        from[b] = back;
        cost = now;
    });
    const barKeys = [];
    let k = cost ? cost.indexOf(Math.max(...cost)) : 0;
    for (let b = score.bars.length - 1; b >= 0; b--) {
        const f = fits[b][k];
        const h = score.bars[b].key.fifths;
        let fifths = f.fifths;
        while (fifths - h > 6) fifths -= 12;
        while (h - fifths > 6) fifths += 12;
        barKeys[b] = o.key ? home : { fifths, mode: f.mode };
        k = from[b][k];
    }

    const chords = [];
    const half = new Fraction(1, 2);
    score.bars.forEach((bar, b) => {
        const starts = K.beatsOf(bar.time).starts.filter((s) => s.cmp(bar.length) < 0);
        const cuts = o.finer ? starts.flatMap((s, i) => [s, s.add((starts[i + 1] || bar.length).sub(s).mul(half))]) : starts;
        cuts.forEach((s, i) => {
            const end = cuts[i + 1] || bar.length, a = bar.start.add(s).valueOf(), z = bar.start.add(end).valueOf();
            const w = new Array(12).fill(0);
            let bass = null, count = 0;
            for (const x of notes) {
                if (x.from >= z) break;
                const t = Math.min(z, x.to) - Math.max(a, x.from);
                if (t <= 0) continue;
                // What is struck on the beat weighs more than what passes.
                w[pc(x.n)] += t * (x.from <= a + 1e-9 ? 1.5 : 0.7);
                count++;
                if (!bass || x.midi < bass.midi) bass = x;
            }
            if (!count) return;
            const key = barKeys[b];
            const spell = (p) => { const n = notes.find((x) => x.bar === b && pc(x.n) === p); return n ? n.n : spellMidi(60 + p, key.fifths); };
            // However long it has lasted, a chord goes on unless a bar of silence comes between.
            const last = chords[chords.length - 1], adjoins = last && a - last.end < bar.length.valueOf() - 1e-9;
            let found = chordFrom(w, pc(bass.n), spell);
            if (adjoins) {
                // The chord before goes on when it explains this beat nearly as well.
                const set = new Set(last.chord.tones.map((t) => (pc(Object.assign({ octave: 4 }, last.chord.root)) + t[1]) % 12));
                const total = w.reduce((p, q) => p + q, 0), inside = w.reduce((p, q, j) => p + (set.has(j) ? q : 0), 0) / total;
                if (inside > 0.99 || inside > found.fit + 0.02 && w.filter((q) => q > 0).length < 3) found = null;
            }
            if (!found || last && adjoins && last.chord.text === found.chord.text) { last.end = z; if (bass.midi < midiOf(last.bass)) last.bass = bass.n; return; }
            chords.push({ bar: b, at: s, start: a, end: z, chord: found.chord, key, bass: bass.n, fit: found.fit });
        });
    });
    chords.forEach((c, i) => {
        c.roman = romanOf(c.chord, c.key, c.bass);
        const next = chords[i + 1];
        if (!next) return;
        // A dominant of something other than the tonic.
        const q = qualityOf(c.chord), t = pc(K.tonicOf(c.key)), r = pc(Object.assign({ octave: 4 }, c.chord.root)), to = pc(Object.assign({ octave: 4 }, next.chord.root));
        const scale = scaleOf(c.key).map((x) => (x + t) % 12), foreign = c.chord.tones.some((x) => !scale.includes((r + x[1]) % 12));
        const fifthDown = mod(r - to, 12) === 7 && !q.minor && q.seventh !== 11, stepUp = mod(to - r, 12) === 1 && q.dim;
        if (foreign && to !== t && (fifthDown || stepUp)) {
            const goal = romanOf(next.chord, c.key).replace(/(maj)?\d*$/, '');
            const own = romanOf(c.chord, K.parseKey({ fifths: fifthsOf(next.chord.root) - (qualityOf(next.chord).minor ? 3 : 0), mode: qualityOf(next.chord).minor ? 'minor' : 'major' }), c.bass);
            c.roman = `${own}/${goal}`;
        }
    });
    const cadences = [];
    chords.forEach((c, i) => {
        const next = chords[i + 1], at = (r) => r.replace(/\d.*$/, '').replace(/[o+ø]/g, '');
        if (!next) return;
        const lands = next.end - next.start >= 0.24 && (i + 2 >= chords.length || next.start === score.bars[next.bar].start.valueOf());
        if (!lands) return;
        const a = at(c.roman), b = at(next.roman);
        if (a === 'V' && b.toUpperCase() === 'I') cadences.push({ bar: next.bar, at: next.at, kind: /^V(7)?$/.test(c.roman) && /^[Ii]7?$/.test(next.roman) ? 'perfect' : 'imperfect' });
        else if (a === 'V' && b.toUpperCase() === 'VI') cadences.push({ bar: next.bar, at: next.at, kind: 'deceptive' });
        else if (a.toUpperCase() === 'IV' && b.toUpperCase() === 'I' && i + 2 >= chords.length) cadences.push({ bar: next.bar, at: next.at, kind: 'plagal' });
        else if (b === 'V' && next.end - next.start >= 0.49 && (i + 2 >= chords.length || chords[i + 2].start - next.end > 0.2)) cadences.push({ bar: next.bar, at: next.at, kind: 'half' });
    });
    const keys = [];
    barKeys.forEach((key, bar) => { const last = keys[keys.length - 1]; if (!last || !K.sameKey(last.key, key)) keys.push({ bar, key, name: K.keyName(key) }); });
    return {
        key: home, name: K.keyName(home), keys,
        chords: chords.map((c) => ({ bar: c.bar, at: c.at, length: K.frac(c.end - c.start), chord: c.chord.text, roman: c.roman, key: K.keyName(c.key), bass: K.pitchName(c.bass), fit: Math.round(c.fit * 100) / 100 })),
        cadences,
    };
}

/** 'ii7' or 'V7/V' in a key as a chord. */
function chordOfRoman(text, key) {
    key = K.parseKey(key);
    const [own, goal] = String(text).split('/');
    if (goal) { const g = chordOfRoman(goal, key), minor = qualityOf(g).minor; key = { fifths: fifthsOf(g.root) - (minor ? 3 : 0), mode: minor ? 'minor' : 'major' }; }
    const m = /^(b+|#+)?(VII|VI|V|IV|III|II|I|vii|vi|v|iv|iii|ii|i)(o|°|ø|\+)?(maj)?(7|65|43|42|2|64|63|6|9)?(sus[24]?)?$/.exec(own.trim());
    if (!m) throw new TypeError(`bro.score: '${text}' is not a roman numeral like V7 or ii6`);
    const degree = NUMERALS.indexOf(m[2].toUpperCase()), minor = m[2] === m[2].toLowerCase();
    const tonic = K.tonicOf(key);
    const dim = m[3] === 'o' || m[3] === '°' || m[3] === 'ø';
    let semis = scaleOf(key)[degree] + (m[1] ? (m[1][0] === 'b' ? -1 : 1) * m[1].length : 0);
    if (key.mode === 'minor' && degree === 6 && dim && !m[1]) semis++;
    const r = shiftNote(tonic, { steps: degree, semitones: semis }), fig = m[5] || '';
    const seventh = ['7', '65', '43', '42', '2', '9'].includes(fig);
    let kind = m[3] === 'ø' ? 'm7b5' : dim ? (seventh ? 'dim7' : 'dim') : m[3] === '+' ? 'aug' : minor ? 'm' : '';
    if (seventh && !dim) {
        // The seventh the key has there, unless it says maj.
        const at = scaleOf(key)[(degree + 6) % 7] + (degree >= 1 ? 12 : 0), major = m[4] || mod(at - semis, 12) === 11;
        kind = m[4] || major && !minor ? `${minor ? 'mM' : 'maj'}${fig === '9' ? '9' : '7'}` : `${kind}${fig === '9' ? '9' : '7'}`;
    }
    if (m[6]) kind += m[6] === 'sus' ? 'sus4' : m[6];
    const c = chordOf({ step: r.step, alter: r.alter }, kind, null);
    const inversion = { 6: 1, 63: 1, 65: 1, 64: 2, 43: 2, 42: 3, 2: 3 }[fig];
    if (inversion) { const n = chordPitches(c)[inversion]; return chordOf(c.root, kind, { step: n.step, alter: n.alter }); }
    return c;
}

// ---- drums ------------------------------------------------------------------------------------------

// General MIDI key: [the place it is written on a five-line staff, its notehead].
const DRUMS = {
    35: ['E4'], 36: ['F4'], 37: ['C5', 'x'], 38: ['C5'], 39: ['C5', 'x'], 40: ['C5'], 41: ['G4'], 42: ['G5', 'x'], 43: ['A4'], 44: ['D4', 'x'], 45: ['B4'], 46: ['G5', 'circle-x'],
    47: ['D5'], 48: ['D5'], 49: ['A5', 'x'], 50: ['E5'], 51: ['F5', 'x'], 52: ['B5', 'x'], 53: ['F5', 'diamond'], 54: ['E5', 'x'], 55: ['B5', 'x'], 56: ['E5', 'triangle'], 57: ['A5', 'x'], 59: ['F5', 'x'],
};
function drumPlace(midi) {
    const d = DRUMS[midi];
    if (!d) return Object.assign(parsePitch('E5'), { head: 'x' });
    return Object.assign(parsePitch(d[0]), { head: d[1] || '' });
}
function drumFromPlace(n, head) {
    const name = n.step + n.octave, order = [36, 38, 42, 46, 49, 51, 53, 44, 41, 43, 45, 47, 50, 56, 52, 37, 35];
    const found = order.find((k) => DRUMS[k][0] === name && (DRUMS[k][1] || '') === (head === 'normal' ? '' : head || '')) || order.find((k) => DRUMS[k][0] === name) || 38;
    return spellMidi(found, 0);
}

Object.assign(K, {
    mod, parseInterval, intervalName, shiftNote, shiftFifths, transpose, parseChord, chordOf, chordPitches, chordFromXml, chordToXml, findKey, romanOf, chordOfRoman,
    scaleOf, qualityOf, analyse, drumPlace, drumFromPlace,
});
})();
