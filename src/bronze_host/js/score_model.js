// bro.score: the piece itself. Exact time, pitches as they are spelled, the
// instruments a part can name, and the Score that the other script modules
// (score_*.js) read, write, change, perform and draw.
(function () {
'use strict';
const K = globalThis.__bro_score;

// ---- exact time ---------------------------------------------------------------

function gcd(a, b) {
    a = Math.abs(a);
    b = Math.abs(b);
    while (b) [a, b] = [b, a % b];
    return a || 1;
}

/** A length or a place in time, in whole notes, exact. Never changes. */
class Fraction {
    constructor(n, d) {
        if (d === undefined) d = 1;
        if (!Number.isSafeInteger(n) || !Number.isSafeInteger(d) || d === 0) throw new RangeError(`bro.score: ${n}/${d} is not a fraction`);
        if (d < 0) { n = -n; d = -d; }
        const c = gcd(n, d);
        this.n = n / c;
        this.d = d / c;
    }
    add(o) { return new Fraction(this.n * o.d + o.n * this.d, this.d * o.d); }
    sub(o) { return new Fraction(this.n * o.d - o.n * this.d, this.d * o.d); }
    mul(o) { return new Fraction(this.n * o.n, this.d * o.d); }
    div(o) { return new Fraction(this.n * o.d, this.d * o.n); }
    cmp(o) { return this.n * o.d - o.n * this.d; }
    eq(o) { return this.n === o.n && this.d === o.d; }
    valueOf() { return this.n / this.d; }
    toString() { return this.d === 1 ? String(this.n) : `${this.n}/${this.d}`; }
    toJSON() { return this.toString(); }
}

/** A Fraction of another, of '3/8', of a number (to 1/960 of a quarter), or of n and d. */
function frac(v, d) {
    if (v instanceof Fraction) return v;
    if (d !== undefined) return new Fraction(v, d);
    if (typeof v === 'string') {
        const m = /^\s*(-?\d+)\s*(?:\/\s*(\d+))?\s*$/.exec(v);
        if (!m) throw new TypeError(`bro.score: '${v}' is not a length like 3/8`);
        return new Fraction(Number(m[1]), m[2] ? Number(m[2]) : 1);
    }
    if (typeof v !== 'number' || !isFinite(v)) throw new TypeError('bro.score: a length is a Fraction, a number or text like 3/8');
    if (Number.isInteger(v)) return new Fraction(v, 1);
    return new Fraction(Math.round(v * 3840), 3840);
}
const ZERO = new Fraction(0, 1);

/** The length of a written value: base 4 is a quarter, 0.5 a breve. */
function lengthOf(base, dots, tuplet) {
    let f = base >= 1 ? new Fraction(1, base) : new Fraction(Math.round(1 / base), 1);
    if (dots) f = f.mul(new Fraction(2 ** (dots + 1) - 1, 2 ** dots));
    if (tuplet) f = f.mul(new Fraction(tuplet.of, tuplet.n));
    return f;
}

/** A length as one written value {base, dots}, or null when it takes several. */
function writtenAs(length) {
    for (let dots = 0; dots <= 3; dots++) {
        const f = length.div(new Fraction(2 ** (dots + 1) - 1, 2 ** dots));
        if (f.n === 1 && f.d <= 256 && Number.isInteger(Math.log2(f.d))) return { base: f.d, dots };
        if (f.d === 1 && (f.n === 2 || f.n === 4)) return { base: 1 / f.n, dots };
    }
    return null;
}

/** The beats of a time signature: where each begins, in whole notes, and the bar's length. */
function beatsOf(time) {
    const unit = time.unit;
    const total = time.beats.reduce((a, b) => a + b, 0);
    const groups = time.beats.length > 1 ? time.beats
        : unit >= 8 && total % 3 === 0 && total > 3 ? new Array(total / 3).fill(3)
        : unit >= 8 && total === 3 ? [3]
        : unit >= 8 && total === 5 ? [3, 2] : unit >= 8 && total === 7 ? [2, 2, 3]
        : unit >= 8 && total % 2 === 0 ? new Array(total / 2).fill(2)
        : new Array(total).fill(1);
    const starts = [];
    let at = 0;
    for (const s of groups) { starts.push(new Fraction(at, unit)); at += s; }
    return { starts, length: new Fraction(total, unit), groups };
}

/**
 * Cuts a stretch [at, at + length) of a bar into written values that show the
 * beat: nothing crosses the middle of a bar in duple time, and a value that
 * starts off the beat ends with it unless it is a plain syncopation.
 */
function splitLength(at, length, time) {
    const out = [];
    const { starts, length: bar } = beatsOf(time);
    const compound = time.unit >= 8 && starts.length > 1 && starts[1].n * time.unit / starts[1].d === 3;
    const middle = !compound && starts.length === 4 ? starts[2] : null;
    let guard = 0;
    while (length.n > 0 && guard++ < 64) {
        let most = length;
        if (at.n === 0 && length.cmp(bar) >= 0) most = bar;
        else {
            const next = starts.find((s) => s.cmp(at) > 0) || bar;
            const onBeat = starts.some((s) => s.eq(at));
            if (middle && at.cmp(middle) < 0 && at.add(length).cmp(middle) > 0 && at.n !== 0) most = middle.sub(at);
            else if (!onBeat && at.add(length).cmp(next) > 0) {
                const step = next.sub(at);
                const plain = !compound && length.eq(step.add(step)) && writtenAs(length) && writtenAs(step);
                if (!plain) most = step;
            }
        }
        let piece = writtenAs(most) ? most : null;
        if (!piece) {
            // The longest plain value that fits.
            for (let base = 1; base <= 256 && !piece; base *= 2) {
                const f = new Fraction(1, base);
                if (f.cmp(most) <= 0) piece = f;
            }
        }
        if (!piece) break;
        out.push({ at, length: piece, ...writtenAs(piece) });
        at = at.add(piece);
        length = length.sub(piece);
    }
    return out;
}

// ---- pitch ----------------------------------------------------------------------

const STEPS = 'CDEFGAB';
const SEMITONES = [0, 2, 4, 5, 7, 9, 11];
const FIFTHS = 'FCGDAEB';
const ACCIDENTALS = { '': 0, '#': 1, '##': 2, x: 2, b: -1, bb: -2, n: 0, '♯': 1, '♭': -1, '♮': 0, '###': 3, bbb: -3 };

const pc = (n) => (((SEMITONES[STEPS.indexOf(n.step)] + n.alter) % 12) + 12) % 12;
const midiOf = (n) => (n.octave + 1) * 12 + SEMITONES[STEPS.indexOf(n.step)] + n.alter;
/** Which line or space: C0 is 0, D0 1, C1 7. */
const diatonicOf = (n) => n.octave * 7 + STEPS.indexOf(n.step);
/** The place on the line of fifths: F -1, C 0, G 1, F# 6, Bb -2. */
const fifthsOf = (n) => FIFTHS.indexOf(n.step) - 1 + 7 * n.alter;

function fromFifths(f, octaveOf) {
    const step = FIFTHS[(((f + 1) % 7) + 7) % 7];
    const alter = Math.floor((f + 1) / 7);
    const note = { step, alter, octave: 4 };
    if (octaveOf !== undefined) note.octave += Math.round((octaveOf - midiOf(note)) / 12);
    return note;
}
/** A MIDI key spelled as a key signature of `fifths` would have it. */
function spellMidi(midi, fifths) {
    const k = fifths || 0;
    for (let f = k - 3; f <= k + 8; f++) {
        const n = fromFifths(f);
        if (pc(n) === ((midi % 12) + 12) % 12) return fromFifths(f, midi);
    }
    return fromFifths(k, midi);
}
const accidentalText = (alter) => alter > 0 ? '#'.repeat(alter) : 'b'.repeat(-alter);
const pitchName = (n) => n.step + accidentalText(n.alter) + n.octave;

/** 'F#4', 'Bb', 'c''' is ABC's business. A pitch without an octave is in octave 4. */
function parsePitch(text) {
    if (text && typeof text === 'object') return { step: text.step, alter: text.alter || 0, octave: text.octave === undefined ? 4 : text.octave };
    if (typeof text === 'number') return spellMidi(text, 0);
    const m = /^([A-Ga-g])(##|#|x|bbb|bb|b|n|♯|♭|♮)?(-?\d+)?$/.exec(String(text).trim());
    if (!m) throw new TypeError(`bro.score: '${text}' is not a pitch like F#4`);
    return { step: m[1].toUpperCase(), alter: ACCIDENTALS[m[2] || ''], octave: m[3] === undefined ? 4 : Number(m[3]) };
}

// ---- keys and times -----------------------------------------------------------------

const MODES = { major: 0, ionian: 0, mixolydian: 1, dorian: 2, minor: 3, aeolian: 3, phrygian: 4, locrian: 5, lydian: -1 };

/** 'D', 'F# minor', 'Bbm', 'G dorian', a number of fifths, or {fifths, mode}. */
function parseKey(v) {
    if (typeof v === 'number') return { fifths: v, mode: 'major' };
    if (v && typeof v === 'object') return { fifths: v.fifths | 0, mode: v.mode || 'major' };
    const m = /^\s*([A-Ga-g])(#|b|♯|♭)?\s*(m(?![a-z])|[A-Za-z]+)?\s*$/.exec(String(v));
    if (!m) throw new TypeError(`bro.score: '${v}' is not a key like 'F# minor'`);
    let mode = (m[3] || 'major').toLowerCase();
    if (mode === 'm') mode = 'minor';
    const full = Object.keys(MODES).find((k) => k === mode || (mode.length >= 3 && k.startsWith(mode)));
    if (!full) throw new TypeError(`bro.score: there is no mode '${m[3]}'`);
    const tonic = fifthsOf({ step: m[1].toUpperCase(), alter: ACCIDENTALS[m[2] || ''] });
    return { fifths: tonic - MODES[full], mode: full };
}
const tonicOf = (key) => fromFifths(key.fifths + (MODES[key.mode] || 0));
function keyName(key) {
    const t = tonicOf(key);
    return `${t.step}${accidentalText(t.alter)} ${key.mode}`;
}
/** What the signature does to a step. */
const keyAlter = (fifths, step) => {
    const i = FIFTHS.indexOf(step);
    return fifths > 0 ? Math.floor((fifths + 6 - i) / 7) : -Math.floor((-fifths + i) / 7);
};

/** '3/4', '2+3/8', 'C', 'C|', or {beats, unit}. */
function parseTime(v) {
    if (v && typeof v === 'object') return { beats: Array.isArray(v.beats) ? v.beats.slice() : [v.beats], unit: v.unit, symbol: v.symbol || '' };
    const t = String(v).trim();
    if (t === 'C') return { beats: [4], unit: 4, symbol: 'common' };
    if (t === 'C|') return { beats: [2], unit: 2, symbol: 'cut' };
    const m = /^(\d+(?:\+\d+)*)\/(\d+)$/.exec(t);
    if (!m || !Number.isInteger(Math.log2(Number(m[2]))) || Number(m[2]) > 64) throw new TypeError(`bro.score: '${v}' is not a time like 3/4`);
    return { beats: m[1].split('+').map(Number), unit: Number(m[2]), symbol: '' };
}
const timeName = (t) => t.symbol === 'common' ? 'C' : t.symbol === 'cut' ? 'C|' : `${t.beats.join('+')}/${t.unit}`;
const sameTime = (a, b) => timeName(a) === timeName(b);
const sameKey = (a, b) => a.fifths === b.fifths && a.mode === b.mode;

// ---- instruments ----------------------------------------------------------------------

// name: [abbreviation, General MIDI program from 0, family, clefs, lowest and
// highest sounding pitch, where it speaks easily, transposition as a sounding
// interval from the written one (steps, semitones)]
const TABLE = {
    piccolo: ['Picc.', 72, 'woodwind', 'treble', 'D5', 'C8', 'G5', 'G7', 7, 12],
    flute: ['Fl.', 73, 'woodwind', 'treble', 'C4', 'D7', 'G4', 'A6'],
    recorder: ['Rec.', 74, 'woodwind', 'treble', 'C5', 'D7', 'D5', 'A6', 7, 12],
    oboe: ['Ob.', 68, 'woodwind', 'treble', 'Bb3', 'A6', 'D4', 'D6'],
    'english horn': ['E.H.', 69, 'woodwind', 'treble', 'E3', 'C6', 'G3', 'G5', -4, -7],
    clarinet: ['Cl.', 71, 'woodwind', 'treble', 'D3', 'Bb6', 'E3', 'C6', -1, -2],
    'clarinet in a': ['Cl. A', 71, 'woodwind', 'treble', 'C#3', 'A6', 'E3', 'B5', -2, -3],
    'bass clarinet': ['B. Cl.', 71, 'woodwind', 'treble', 'Bb1', 'G5', 'D2', 'D4', -8, -14],
    bassoon: ['Bsn.', 70, 'woodwind', 'bass', 'Bb1', 'Eb5', 'C2', 'G4'],
    contrabassoon: ['Cbsn.', 70, 'woodwind', 'bass', 'Bb0', 'Bb3', 'C1', 'F3', -7, -12],
    'soprano sax': ['S. Sax', 64, 'woodwind', 'treble', 'Ab3', 'E6', 'C4', 'C6', -1, -2],
    'alto sax': ['A. Sax', 65, 'woodwind', 'treble', 'Db3', 'Ab5', 'F3', 'E5', -5, -9],
    'tenor sax': ['T. Sax', 66, 'woodwind', 'treble', 'Ab2', 'E5', 'C3', 'C5', -8, -14],
    'baritone sax': ['B. Sax', 67, 'woodwind', 'treble', 'C2', 'Ab4', 'F2', 'E4', -12, -21],
    'horn': ['Hn.', 60, 'brass', 'treble', 'B1', 'F5', 'F2', 'C5', -4, -7],
    trumpet: ['Tpt.', 56, 'brass', 'treble', 'E3', 'D6', 'A3', 'A5', -1, -2],
    'trumpet in c': ['C Tpt.', 56, 'brass', 'treble', 'F#3', 'E6', 'B3', 'A5'],
    trombone: ['Tbn.', 57, 'brass', 'bass', 'E2', 'F5', 'F2', 'Bb4'],
    'bass trombone': ['B. Tbn.', 57, 'brass', 'bass', 'Bb0', 'Bb4', 'F1', 'F4'],
    tuba: ['Tba.', 58, 'brass', 'bass', 'D1', 'F4', 'F1', 'Bb3'],
    violin: ['Vln.', 40, 'strings', 'treble', 'G3', 'A7', 'G3', 'E6'],
    viola: ['Vla.', 41, 'strings', 'alto', 'C3', 'E6', 'C3', 'A5'],
    cello: ['Vc.', 42, 'strings', 'bass', 'C2', 'C6', 'C2', 'D5'],
    'double bass': ['Db.', 43, 'strings', 'bass', 'E1', 'C5', 'E1', 'G3', -7, -12],
    strings: ['Str.', 48, 'strings', 'treble bass', 'C1', 'C7', 'C2', 'E6'],
    guitar: ['Gtr.', 24, 'plucked', 'treble', 'E2', 'B5', 'E2', 'E5', -7, -12],
    'steel guitar': ['Gtr.', 25, 'plucked', 'treble', 'E2', 'D6', 'E2', 'E5', -7, -12],
    'electric guitar': ['E. Gtr.', 27, 'plucked', 'treble', 'E2', 'D6', 'E2', 'B5', -7, -12],
    'distorted guitar': ['E. Gtr.', 30, 'plucked', 'treble', 'E2', 'D6', 'E2', 'B5', -7, -12],
    'bass guitar': ['Bass', 33, 'plucked', 'bass', 'E1', 'G4', 'E1', 'C4', -7, -12],
    harp: ['Hp.', 46, 'plucked', 'treble bass', 'C1', 'G7', 'D2', 'D6'],
    banjo: ['Bjo.', 105, 'plucked', 'treble', 'C3', 'A5', 'C3', 'E5'],
    piano: ['Pno.', 0, 'keyboard', 'treble bass', 'A0', 'C8', 'A1', 'C7'],
    'electric piano': ['E. Pno.', 4, 'keyboard', 'treble bass', 'E1', 'E7', 'C2', 'C6'],
    harpsichord: ['Hpsd.', 6, 'keyboard', 'treble bass', 'F1', 'F6', 'F1', 'F6'],
    celesta: ['Cel.', 8, 'keyboard', 'treble bass', 'C4', 'C8', 'C4', 'C8', 7, 12],
    organ: ['Org.', 19, 'keyboard', 'treble bass', 'C2', 'C7', 'C2', 'G6'],
    accordion: ['Acc.', 21, 'keyboard', 'treble bass', 'E2', 'A6', 'F3', 'D6'],
    glockenspiel: ['Glock.', 9, 'mallets', 'treble', 'G5', 'C8', 'G5', 'C8', 14, 24],
    vibraphone: ['Vib.', 11, 'mallets', 'treble', 'F3', 'F6', 'F3', 'F6'],
    marimba: ['Mar.', 12, 'mallets', 'treble bass', 'C2', 'C7', 'C3', 'F6'],
    xylophone: ['Xyl.', 13, 'mallets', 'treble', 'F4', 'C8', 'F4', 'C8', 7, 12],
    'tubular bells': ['T. B.', 14, 'mallets', 'treble', 'C4', 'G5', 'C4', 'F5'],
    timpani: ['Timp.', 47, 'mallets', 'bass', 'D2', 'C4', 'F2', 'A3'],
    soprano: ['S.', 52, 'voice', 'treble', 'B3', 'C6', 'C4', 'A5'],
    alto: ['A.', 52, 'voice', 'treble', 'F3', 'F5', 'G3', 'D5'],
    tenor: ['T.', 52, 'voice', 'treble8', 'B2', 'C5', 'C3', 'A4'],
    bass: ['B.', 52, 'voice', 'bass', 'E2', 'E4', 'F2', 'D4'],
    voice: ['Vo.', 53, 'voice', 'treble', 'F3', 'C6', 'A3', 'E5'],
    choir: ['Ch.', 52, 'voice', 'treble bass', 'E2', 'C6', 'F2', 'A5'],
    lead: ['Lead', 80, 'synth', 'treble', 'C1', 'C8', 'C2', 'C7'],
    pad: ['Pad', 89, 'synth', 'treble bass', 'C1', 'C8', 'C2', 'C7'],
    'synth bass': ['S. Bass', 38, 'synth', 'bass', 'C0', 'C5', 'C1', 'C4'],
    drums: ['Dr.', 0, 'drums', 'percussion', 'A0', 'C8', 'A0', 'C8'],
};
const ALIASES = {
    'french horn': 'horn', 'horn in f': 'horn', violoncello: 'cello', contrabass: 'double bass', 'string bass': 'double bass', 'acoustic bass': 'double bass',
    'upright bass': 'double bass', 'electric bass': 'bass guitar', 'cor anglais': 'english horn', 'clarinet in bb': 'clarinet', 'trumpet in bb': 'trumpet',
    saxophone: 'alto sax', sax: 'alto sax', keyboard: 'piano', 'grand piano': 'piano', 'acoustic guitar': 'guitar', 'nylon guitar': 'guitar', drum: 'drums',
    percussion: 'drums', 'drum kit': 'drums', drumset: 'drums', 'drum set': 'drums', rhodes: 'electric piano', vibes: 'vibraphone', vocals: 'voice',
    'string ensemble': 'strings', 'string orchestra': 'strings', synth: 'lead', synthesizer: 'lead', viol: 'violin', fiddle: 'violin', chorus: 'choir',
};
const INSTRUMENTS = {};
for (const name of Object.keys(TABLE)) {
    const [abbreviation, program, family, clefs, low, high, easyLow, easyHigh, steps, semitones] = TABLE[name];
    INSTRUMENTS[name] = {
        name, abbreviation, program, family, clefs: clefs.split(' '),
        range: [midiOf(parsePitch(low)), midiOf(parsePitch(high))],
        easy: [midiOf(parsePitch(easyLow)), midiOf(parsePitch(easyHigh))],
        transpose: steps === undefined ? null : { steps, semitones },
    };
}

/** The instrument a name means: 'Violin II' is a violin. Null for none. */
function instrumentNamed(name) {
    const t = String(name || '').toLowerCase().replace(/saxophone/, 'sax').replace(/[.,_-]/g, ' ').replace(/\s+/g, ' ').trim();
    if (INSTRUMENTS[t]) return INSTRUMENTS[t];
    if (ALIASES[t]) return INSTRUMENTS[ALIASES[t]];
    let best = null;
    for (const key of Object.keys(INSTRUMENTS).concat(Object.keys(ALIASES)))
        if (new RegExp(`(^| )${key}s?( |$)`).test(t) && (!best || key.length > best.length)) best = key;
    return best ? INSTRUMENTS[ALIASES[best] || best] : null;
}
function instrumentOfProgram(program) {
    let best = INSTRUMENTS.piano, far = 1e9;
    for (const name of Object.keys(INSTRUMENTS)) {
        const i = INSTRUMENTS[name];
        if (i.family === 'drums' || i.family === 'voice' && program !== i.program) continue;
        const d = Math.abs(i.program - program) + (Math.floor(i.program / 8) === Math.floor(program / 8) ? 0 : 40);
        if (d < far) { far = d; best = i; }
    }
    return best;
}

const CLEFS = {
    // the line it names (0 the bottom one), the pitch there as a diatonic number
    treble: { line: 1, at: 32, glyph: 'gClef' }, treble8: { line: 1, at: 25, glyph: 'gClef', below: '8' }, treble8va: { line: 1, at: 39, glyph: 'gClef', above: '8' },
    bass: { line: 3, at: 24, glyph: 'fClef' }, bass8: { line: 3, at: 17, glyph: 'fClef', below: '8' },
    alto: { line: 2, at: 28, glyph: 'cClef' }, tenor: { line: 3, at: 28, glyph: 'cClef' }, soprano: { line: 0, at: 28, glyph: 'cClef' },
    mezzo: { line: 1, at: 28, glyph: 'cClef' }, percussion: { line: 2, at: 34, glyph: 'unpitchedPercussionClef1' },
};

// ---- the score ----------------------------------------------------------------------------

/** One sound of a voice, or a rest (no notes). `length` is exact; base, dots and tuplet say how it is written. */
function makeEvent(notes, base, dots, more) {
    const e = Object.assign({ notes: notes.map((n) => Object.assign({ tie: false }, parsePitch(n), typeof n === 'object' ? n : null)), base, dots: dots || 0, tuplet: null, staff: 0 }, more);
    if (!e.length) e.length = lengthOf(base, e.dots, e.tuplet);
    return e;
}

class Part {
    constructor(opts) {
        opts = opts || {};
        const i = instrumentNamed(opts.instrument || opts.name) || (opts.program !== undefined ? instrumentOfProgram(opts.program) : INSTRUMENTS.piano);
        this.name = opts.name !== undefined ? opts.name : i.name[0].toUpperCase() + i.name.slice(1);
        this.abbreviation = opts.abbreviation !== undefined ? opts.abbreviation : i.abbreviation;
        this.instrument = i.name;
        this.program = opts.program !== undefined ? opts.program : i.program;
        this.percussion = opts.percussion !== undefined ? !!opts.percussion : i.family === 'drums';
        this.transpose = opts.transpose !== undefined ? opts.transpose : i.transpose;
        this.clefs = opts.clefs ? opts.clefs.slice() : i.clefs.slice();
        for (const c of this.clefs) if (!CLEFS[c]) throw new TypeError(`bro.score: there is no clef '${c}'`);
        this.volume = opts.volume === undefined ? 1 : opts.volume;
        this.pan = opts.pan === undefined ? null : opts.pan;
        this.bars = [];
    }
    get staves() { return this.clefs.length; }
}

const emptyBar = () => ({ voices: [[]], clefs: [], marks: [], chords: [] });

class Score {
    constructor(opts) {
        opts = opts || {};
        this.title = opts.title || '';
        this.subtitle = opts.subtitle || '';
        this.composer = opts.composer || '';
        this.lyricist = opts.lyricist || '';
        this.rights = opts.rights || '';
        this.swing = opts.swing || 0;
        this.bars = [];
        this.parts = [];
        this._first = { time: parseTime(opts.time || '4/4'), key: parseKey(opts.key || 'C') };
        for (const p of opts.parts || []) this.addPart(p);
        if (opts.bars) this.addBars(opts.bars);
        if (opts.tempo) this.setTempo(0, opts.tempo);
    }

    addPart(opts) {
        const p = opts instanceof Part ? opts : new Part(typeof opts === 'string' ? { name: opts } : opts);
        while (p.bars.length < this.bars.length) p.bars.push(emptyBar());
        this.parts.push(p);
        return p;
    }
    /** Bars at the end, in the time and key of the last. */
    addBars(count) {
        for (let i = 0; i < (count === undefined ? 1 : count); i++) {
            const last = this.bars[this.bars.length - 1] || this._first;
            const time = last.time;
            this.bars.push({
                number: 0, start: ZERO, length: beatsOf(time).length, time, key: last.key, tempos: [], marks: [],
                repeatStart: false, repeatEnd: 0, ending: null, barline: '', break: '',
            });
            for (const p of this.parts) while (p.bars.length < this.bars.length) p.bars.push(emptyBar());
        }
        this.retime();
        return this.bars[this.bars.length - 1];
    }
    /** From this bar to the next change. */
    setTime(bar, time) {
        time = parseTime(time);
        const was = this.bars[bar].time;
        for (let i = bar; i < this.bars.length && sameTime(this.bars[i].time, was); i++) {
            const b = this.bars[i];
            if (b.length.eq(beatsOf(b.time).length)) b.length = beatsOf(time).length;
            b.time = time;
        }
        this.retime();
    }
    setKey(bar, key) {
        key = parseKey(key);
        const was = this.bars[bar].key;
        for (let i = bar; i < this.bars.length && sameKey(this.bars[i].key, was); i++) this.bars[i].key = key;
    }
    /** A tempo at a place in a bar: quarters a minute, or {bpm, unit: '3/8', text}. */
    setTempo(bar, tempo, at) {
        const t = typeof tempo === 'number' ? { bpm: tempo } : Object.assign({}, tempo);
        t.at = frac(at === undefined ? t.at || 0 : at);
        t.unit = frac(t.unit === undefined ? '1/4' : t.unit);
        t.text = t.text || '';
        const list = this.bars[bar].tempos;
        const i = list.findIndex((x) => x.at.eq(t.at));
        if (i >= 0) list.splice(i, 1);
        list.push(t);
        list.sort((a, b) => a.at.cmp(b.at));
    }
    /** Works out where every bar starts and its number. After changing a bar's length. */
    retime() {
        let at = ZERO, number = this.bars.length && this.bars[0].length.cmp(beatsOf(this.bars[0].time).length) < 0 ? 0 : 1;
        for (const b of this.bars) {
            b.start = at;
            b.number = number++;
            at = at.add(b.length);
        }
        return this;
    }
    get length() {
        const b = this.bars[this.bars.length - 1];
        return b ? b.start.add(b.length) : ZERO;
    }

    /** Every event of a part (or of all) in the order of the bars: {part, bar, voice, index, event, at, time}. */
    * events(part) {
        for (let p = 0; p < this.parts.length; p++) {
            if (part !== undefined && part !== p && part !== this.parts[p]) continue;
            for (let b = 0; b < this.bars.length; b++) {
                const voices = this.parts[p].bars[b].voices;
                for (let v = 0; v < voices.length; v++) {
                    let at = ZERO;
                    for (let i = 0; i < voices[v].length; i++) {
                        const event = voices[v][i];
                        yield { part: p, bar: b, voice: v, index: i, event, at, time: this.bars[b].start.add(at) };
                        if (!event.grace) at = at.add(event.length);
                    }
                }
            }
        }
    }

    /** What does not add up: bars that are short or long, and ties to nothing. */
    check() {
        const out = [];
        const last = new Map();
        this.parts.forEach((p, pi) => {
            this.bars.forEach((bar, b) => p.bars[b].voices.forEach((voice, v) => {
                if (!voice.length) return;
                const sum = voice.reduce((a, e) => e.grace ? a : a.add(e.length), ZERO);
                const off = sum.cmp(bar.length);
                if (off) out.push({ part: pi, bar: b, voice: v, kind: off > 0 ? 'long' : 'short',
                    text: `${p.name}, bar ${bar.number}, voice ${v + 1}: ${sum} in a bar of ${bar.length}` });
            }));
        });
        for (const x of this.events()) {
            if (x.event.grace) continue;
            const key = `${x.part}/${x.voice}`, before = last.get(key);
            if (before) for (const n of before.event.notes)
                if (n.tie && !x.event.notes.some((m) => midiOf(m) === midiOf(n)) && !tieFound(this, before, n))
                    out.push({ part: before.part, bar: before.bar, voice: before.voice, kind: 'tie',
                        text: `${this.parts[before.part].name}, bar ${this.bars[before.bar].number}: the tie from ${pitchName(n)} leads to no such note` });
            last.set(key, x);
        }
        return out;
    }

    clone() { return Score.fromJSON(JSON.parse(JSON.stringify(this))); }
    toJSON() {
        const { title, subtitle, composer, lyricist, rights, swing, bars, parts } = this;
        return { format: 'bro.score', title, subtitle, composer, lyricist, rights, swing, bars, parts };
    }
    static fromJSON(j) {
        if (typeof j === 'string') j = JSON.parse(j);
        if (!j || j.format !== 'bro.score') throw new TypeError('bro.score: not a score written by toJSON');
        const s = new Score(j.bars && j.bars[0] ? { title: j.title } : j);
        Object.assign(s, { title: j.title, subtitle: j.subtitle, composer: j.composer, lyricist: j.lyricist, rights: j.rights, swing: j.swing || 0 });
        const F = (o, ...names) => { for (const n of names) if (o[n] !== undefined && o[n] !== null) o[n] = frac(o[n]); return o; };
        s.bars = j.bars.map((b) => {
            F(b, 'start', 'length');
            b.tempos.forEach((t) => F(t, 'at', 'unit'));
            b.marks.forEach((m) => F(m, 'at'));
            return b;
        });
        s.parts = j.parts.map((p) => {
            const part = Object.assign(new Part({ clefs: p.clefs, instrument: p.instrument }), p);
            for (const b of part.bars) {
                for (const m of b.marks) { F(m, 'at'); if (m.end) F(m.end, 'at'); }
                b.clefs.forEach((c) => F(c, 'at'));
                b.chords.forEach((c) => F(c, 'at'));
                for (const v of b.voices) for (const e of v) F(e, 'length');
            }
            return part;
        });
        if (s.bars.length) s._first = { time: s.bars[0].time, key: s.bars[0].key };
        return s.retime();
    }
}

// A tie may lead to another voice of the part.
function tieFound(score, from, note) {
    const end = from.at.add(from.event.length), bar = score.bars[from.bar];
    const over = end.cmp(bar.length) >= 0;
    const b = over ? from.bar + 1 : from.bar, at = over ? ZERO : end;
    const inPart = score.parts[from.part].bars[b];
    if (!inPart) return false;
    for (const voice of inPart.voices) {
        let t = ZERO;
        for (const e of voice) {
            if (e.grace) continue;
            if (t.eq(at) && e.notes.some((n) => midiOf(n) === midiOf(note))) return true;
            t = t.add(e.length);
        }
    }
    return false;
}

/** Rests that fill a voice up to the bar's length. */
function fillBar(voice, bar) {
    let at = voice.reduce((a, e) => e.grace ? a : a.add(e.length), ZERO);
    if (at.cmp(bar.length) >= 0) return voice;
    if (at.n === 0) {
        voice.push(makeEvent([], 1, 0, { length: bar.length, wholeBar: true }));
        return voice;
    }
    for (const s of splitLength(at, bar.length.sub(at), bar.time)) voice.push(makeEvent([], s.base, s.dots));
    return voice;
}

/** An event of an exact length as one or several tied ones. */
function eventsOf(notes, at, length, time, more) {
    const pieces = splitLength(at, length, time);
    return pieces.map((s, i) => makeEvent(notes.map((n) => Object.assign({}, n, { tie: i < pieces.length - 1 ? true : !!n.tie })), s.base, s.dots, i ? { staff: more && more.staff || 0, hidden: !!(more && more.hidden) } : more));
}

Object.assign(K, {
    Fraction, frac, ZERO, lengthOf, writtenAs, beatsOf, splitLength, STEPS, SEMITONES, FIFTHS, MODES, pc, midiOf, diatonicOf, fifthsOf, fromFifths, spellMidi,
    accidentalText, pitchName, parsePitch, parseKey, keyName, tonicOf, keyAlter, parseTime, timeName, sameTime, sameKey, INSTRUMENTS, instrumentNamed,
    instrumentOfProgram, CLEFS, Score, Part, makeEvent, emptyBar, fillBar, eventsOf,
});
})();
