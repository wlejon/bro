// bro.score (docs/score-api.js): what the script modules score_*.js and the
// native player (native_score.cpp) make, under one name.
(function () {
'use strict';
const K = globalThis.__bro_score;
const { Score } = K;
const isBytes = (v) => v instanceof ArrayBuffer || ArrayBuffer.isView(v);
const office = () => globalThis.__bro_office;

const FORMATS = { musicxml: 'musicxml', xml: 'musicxml', mxl: 'mxl', mid: 'midi', midi: 'midi', smf: 'midi', kar: 'midi', abc: 'abc', txt: 'text', text: 'text', score: 'text', json: 'json' };
const formatOf = (path) => FORMATS[(/\.([a-z0-9]+)$/i.exec(path) || ['', ''])[1].toLowerCase()];
const decode = (b) => new globalThis.TextDecoder().decode(b);

function guess(v) {
    if (isBytes(v)) {
        const b = v instanceof ArrayBuffer ? new Uint8Array(v) : new Uint8Array(v.buffer, v.byteOffset, v.byteLength);
        const id = String.fromCharCode(b[0], b[1], b[2], b[3]);
        if (id === 'MThd' || id === 'RIFF') return 'midi';
        if (id.startsWith('PK')) return 'mxl';
        if (b[0] === 0xff && b[1] === 0xfe || b[0] === 0xfe && b[1] === 0xff) return 'musicxml';
        v = decode(b.subarray(0, 2000));
    }
    if (/^\uFEFF?\s*</.test(v)) return 'musicxml';
    if (/^\s*\{\s*"/.test(v)) return 'json';
    if (/^X:/m.test(v) && /^K:/m.test(v) || /^K:/m.test(v) && /^[LM]:/m.test(v)) return 'abc';
    return 'text';
}

/** A Score from MusicXML, .mxl, MIDI, ABC, the short text form or toJSON's: text or bytes. */
function parse(source, options) {
    if (source instanceof Score) return source;
    if (source && typeof source === 'object' && !isBytes(source)) return Score.fromJSON(source);
    const o = options || {}, format = o.format ? FORMATS[o.format] : guess(source);
    const text = () => (typeof source === 'string' ? source : decode(source));
    switch (format) {
        case 'musicxml': case 'mxl': return K.readMusicXML(source);
        case 'midi': return K.readMidi(source, o);
        case 'abc': return K.readABC(text(), o);
        case 'json': return Score.fromJSON(text());
        case 'text': return K.readText(text());
        default: throw new RangeError(`bro.score: there is no format '${o.format}': musicxml, mxl, midi, abc, text, json`);
    }
}
const read = (path, options) => parse(office().readFile(path), Object.assign({ format: formatOf(path) }, options));

function encode(score, format, options) {
    switch (FORMATS[format]) {
        case 'musicxml': return K.writeMusicXML(score);
        case 'mxl': return K.writeMXL(score);
        case 'midi': return K.writeMidi(score, options);
        case 'abc': return K.writeABC(score, options);
        case 'text': return K.writeText(score);
        case 'json': return JSON.stringify(score);
        default: throw new RangeError(`bro.score: there is no format '${format}': musicxml, mxl, midi, abc, text, json`);
    }
}
function write(score, path, options) {
    const data = encode(score, (options && options.format) || formatOf(path) || 'text', options);
    office().writeFile(path, typeof data === 'string' ? new globalThis.TextEncoder().encode(data) : data);
}

// The same calls on the score itself.
Object.assign(Score.prototype, {
    encode(format, options) { return encode(this, format, options); },
    write(path, options) { write(this, path, options); return this; },
    toText() { return K.writeText(this); },
    transpose(by, options) { return K.transpose(this, by, options); },
    invert(axis, options) { return K.invert(this, axis, options); },
    retrograde(options) { return K.retrograde(this, options); },
    augment(factor) { return K.augment(this, factor); },
    analyse(options) { return K.analyse(this, options); },
    findKey() { return K.findKey(this); },
    checkVoices(options) { return K.checkVoices(this, options); },
    checkRange() { return K.checkRange(this); },
    perform(options) { return K.perform(this, options); },
    render(options) { return K.render(this, options); },
    play(options) { return K.play(this, options); },
    engrave(options) { return new K.Engraving(this, options); },
    view(element, options) { return new K.ScoreView(element, this, options); },
});

globalThis.bro.score = {
    Score, Part: K.Part, Fraction: K.Fraction,
    parse, read, write, encode,
    create: (options) => new Score(options),
    event: K.makeEvent,
    fraction: K.frac,
    values: (at, length, time) => K.splitLength(K.frac(at), K.frac(length), K.parseTime(time)),
    events: (notes, at, length, time, more) => K.eventsOf(notes.map((n) => Object.assign(K.parsePitch(n), typeof n === 'object' ? n : null)), K.frac(at), K.frac(length), K.parseTime(time), more),
    clefs: Object.keys(K.CLEFS),
    glyph(name, size) {
        const g = K.GLYPHS[name], s = size || 10;
        if (!g) throw new RangeError(`bro.score: there is no sign '${name}'`);
        return { path: K.glyphPath(name, 0, 0, s), box: [g.box[0] * s, -g.box[3] * s, g.box[2] * s, -g.box[1] * s] };
    },
    // pitches, keys, chords
    pitch: K.parsePitch, midiOf: K.midiOf, pitchName: K.pitchName, spell: K.spellMidi,
    interval: K.parseInterval, intervalName: K.intervalName, shift: (note, by) => K.shiftNote(K.parsePitch(note), K.parseInterval(by)),
    key: K.parseKey, keyName: K.keyName, keyAlter: (key, step) => K.keyAlter(K.parseKey(key).fifths, step) + 0, chord: K.parseChord, chordNotes: K.chordPitches, roman: K.romanOf, chordOfRoman: K.chordOfRoman,
    voiceProgression: K.voiceProgression,
    // sound
    toSequence: K.toSequence, soundFont: K.openSoundFont, sfz: K.openSfz, sampled: K.sampledInstrument,
    instrument: (v) => (v && typeof v === 'object' ? K.synthInstrument(v) : K.builtInInstrument(v)),
    instruments: K.BUILT_IN, instrumentInfo: K.instrumentNamed,
};
})();
