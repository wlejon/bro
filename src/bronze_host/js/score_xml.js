// MusicXML (score-partwise, 3.1 and 4.0) and its zipped .mxl in and out of a
// Score. The XML reader is __bro_office.parseXml's.
(function () {
'use strict';
const K = globalThis.__bro_score;
const { Fraction, ZERO, lengthOf, writtenAs, makeEvent, midiOf } = K;

const TYPES = { breve: 0.5, whole: 1, half: 2, quarter: 4, eighth: 8, '16th': 16, '32nd': 32, '64th': 64, '128th': 128, '256th': 256 };
const typeName = (base) => Object.keys(TYPES).find((k) => TYPES[k] === base);
const TOUCH = { staccato: 'staccato', accent: 'accent', 'strong-accent': 'marcato', tenuto: 'tenuto', staccatissimo: 'staccatissimo' };
const ORNAMENT = { 'trill-mark': 'trill', mordent: 'mordent', 'inverted-mordent': 'prall', turn: 'turn', 'inverted-turn': 'invertedturn' };
const TECHNIQUE = { 'up-bow': 'upbow', 'down-bow': 'downbow', harmonic: 'harmonic' };

const kids = (e, name) => e.children.filter((c) => typeof c !== 'string' && (!name || c.name === name));
const kid = (e, name) => (e ? e.children.find((c) => typeof c !== 'string' && c.name === name) : undefined);
const textOf = (e) => (e ? e.children.map((c) => (typeof c === 'string' ? c : textOf(c))).join('').trim() : '');
const numOf = (e, or) => { const t = textOf(e); return t !== '' && isFinite(Number(t)) ? Number(t) : or; };
const attr = (e, name) => (e && e.attrs ? e.attrs[name] : undefined);

function decode(bytes) {
    const b = bytes instanceof ArrayBuffer ? new Uint8Array(bytes) : new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const TD = globalThis.TextDecoder;
    if (b[0] === 0xff && b[1] === 0xfe) return new TD('utf-16le').decode(b);
    if (b[0] === 0xfe && b[1] === 0xff) return new TD('utf-16be').decode(b);
    return new TD().decode(b);
}

function readMusicXML(source) {
    let text = source;
    if (typeof source !== 'string') {
        const b = source instanceof ArrayBuffer ? new Uint8Array(source) : new Uint8Array(source.buffer, source.byteOffset, source.byteLength);
        if (b[0] === 0x50 && b[1] === 0x4b) {
            const zip = globalThis.bro.zip.open(b);
            let name = null;
            if (zip.has('META-INF/container.xml')) {
                const m = /<rootfile[^>]*full-path\s*=\s*["']([^"']+)["']/.exec(zip.text('META-INF/container.xml'));
                if (m) name = m[1];
            }
            if (!name || !zip.has(name)) name = zip.names().find((n) => /\.(musicxml|xml)$/i.test(n) && !/^META-INF/.test(n));
            if (!name) throw new SyntaxError('bro.score: the .mxl holds no score');
            text = decode(zip.read(name));
        } else text = decode(b);
    }
    // The reader refuses a document type, and MusicXML files carry one.
    text = text.replace(/^\uFEFF/, '').replace(/<\?xml[^>]*\?>/, '').replace(/<!DOCTYPE[^>\[]*(\[[^\]]*\])?[^>]*>/, '');
    const root = globalThis.__bro_office.parseXml(text);
    if (root.name === 'score-timewise') throw new SyntaxError('bro.score: the MusicXML is timewise; partwise is read');
    if (root.name !== 'score-partwise') throw new SyntaxError(`bro.score: <${root.name}> is not a MusicXML score`);
    return new Reader(root).score;
}

class Reader {
    constructor(root) {
        const s = this.score = new K.Score();
        const work = kid(root, 'work'), id = kid(root, 'identification');
        s.title = textOf(kid(work, 'work-title')) || textOf(kid(root, 'movement-title'));
        if (kid(work, 'work-title') && kid(root, 'movement-title') && textOf(kid(root, 'movement-title')) !== s.title) s.subtitle = textOf(kid(root, 'movement-title'));
        for (const c of id ? kids(id, 'creator') : []) {
            const t = attr(c, 'type');
            if (t === 'composer' || !t) s.composer = textOf(c);
            if (t === 'lyricist') s.lyricist = textOf(c);
        }
        if (id) s.rights = textOf(kid(id, 'rights'));
        const listed = new Map();
        for (const p of kids(kid(root, 'part-list') || { children: [] }, 'score-part')) listed.set(attr(p, 'id'), p);
        const parts = kids(root, 'part');
        if (!parts.length) throw new SyntaxError('bro.score: the MusicXML has no parts');
        const count = Math.max(...parts.map((p) => kids(p, 'measure').length));
        s.addBars(count);
        this.slurs = 0;
        parts.forEach((p, i) => this.part(p, listed.get(attr(p, 'id')), i));
        s.retime();
        // The first bar is an upbeat when it says so; a short one elsewhere is what a repeat leaves.
    }

    part(xml, info, index) {
        const s = this.score, measures = kids(xml, 'measure');
        const first = kid(measures[0], 'attributes');
        const staves = numOf(kid(first, 'staves'), 1);
        const name = textOf(kid(info, 'part-name')) || `Part ${index + 1}`;
        const midi = kid(info, 'midi-instrument');
        const drums = numOf(kid(midi, 'midi-channel'), 0) === 10 || !!measures.slice(0, 4).find((m) => kids(m, 'note').find((n) => kid(n, 'unpitched')));
        const program = kid(midi, 'midi-program') ? numOf(kid(midi, 'midi-program'), 1) - 1 : undefined;
        const named = K.instrumentNamed(name) || (program !== undefined ? K.instrumentOfProgram(program) : K.INSTRUMENTS.piano);
        const clefs = [];
        for (let i = 0; i < staves; i++) clefs.push(i ? 'bass' : 'treble');
        const part = s.addPart({ name, abbreviation: textOf(kid(info, 'part-abbreviation')), instrument: drums ? 'drums' : named.name, program: program === undefined ? named.program : program, percussion: drums, clefs, transpose: null });
        if (midi && kid(midi, 'volume')) part.volume = Math.round(((numOf(kid(midi, 'volume'), 80) / 80) ** 2) * 100) / 100;
        if (midi && kid(midi, 'pan')) part.pan = numOf(kid(midi, 'pan'), 0) / 90;
        this.st = { part, index, divisions: 1, transpose: null, wedges: {}, slurs: {}, octaves: {}, pedal: null, tuplet: {}, voices: new Map(), drums, clefSeen: [], ending: null };
        measures.forEach((m, b) => this.measure(m, b));
        const end = { bar: s.bars.length - 1, at: s.bars[s.bars.length - 1].length };
        for (const b of part.bars) for (const m of b.marks) if ('end' in m && !m.end) m.end = end;
    }

    measure(xml, b) {
        const s = this.score, st = this.st, bar = s.bars[b], to = st.part.bars[b];
        const whole = (n) => new Fraction(Math.round(n * 48), st.divisions * 192);
        let at = ZERO, most = ZERO, lastEvent = null;
        const tracks = new Map();   // voice -> {at, events}
        const advance = (v) => { at = v; if (at.cmp(most) > 0) most = at; };

        for (const e of kids(xml)) {
            if (e.name === 'attributes') this.attributes(e, b, at);
            else if (e.name === 'backup') advance(at.sub(whole(numOf(kid(e, 'duration'), 0))));
            else if (e.name === 'forward') advance(at.add(whole(numOf(kid(e, 'duration'), 0))));
            else if (e.name === 'direction') this.direction(e, b, at.add(whole(numOf(kid(e, 'offset'), 0))));
            else if (e.name === 'sound') { if (attr(e, 'tempo') && !st.index) this.tempo(b, at, { bpm: Number(attr(e, 'tempo')) }); }
            else if (e.name === 'harmony') this.harmony(e, to, at);
            else if (e.name === 'print') { if (!st.index && b) bar.break = attr(e, 'new-page') === 'yes' ? 'page' : attr(e, 'new-system') === 'yes' ? 'system' : bar.break; }
            else if (e.name === 'barline') this.barline(e, b);
            else if (e.name === 'note') {
                const grace = kid(e, 'grace'), chord = kid(e, 'chord');
                const duration = grace ? ZERO : whole(numOf(kid(e, 'duration'), 0));
                if (chord && lastEvent) { this.addPitch(e, lastEvent); this.notations(e, lastEvent, b); continue; }
                const staff = Math.min(st.part.staves, numOf(kid(e, 'staff'), 1)) - 1, voice = textOf(kid(e, 'voice')) || '1';
                let t = tracks.get(voice);
                if (!t) tracks.set(voice, t = { at: ZERO, events: [], staff });
                if (at.cmp(t.at) > 0 && !grace) {
                    for (const r of K.eventsOf([], t.at, at.sub(t.at), bar.time, { staff, hidden: true })) t.events.push(r);
                    t.at = at;
                }
                lastEvent = this.note(e, staff, duration, grace, bar);
                this.notations(e, lastEvent, b);
                t.events.push(lastEvent);
                if (!grace) { advance(at.add(duration)); t.at = at; }
            }
        }

        if (!st.index) {
            const full = K.beatsOf(bar.time).length;
            if (most.n && most.cmp(bar.length) < 0 || most.cmp(full) > 0) bar.length = most;
            else if (!most.n) bar.length = full;
        }
        // The voices of each staff take the places 0-3, 4-7 of the bar.
        const taken = {};
        for (const [name, t] of [...tracks].sort((x, y) => (x[0].padStart(4) < y[0].padStart(4) ? -1 : 1))) {
            const staff = t.staff, i = taken[staff] = taken[staff] === undefined ? 0 : taken[staff] + 1;
            if (i > 3) continue;
            void name;
            const place = staff * 4 + i;
            while (to.voices.length <= place) to.voices.push([]);
            const left = bar.length.sub(t.at);
            if (left.n > 0 && t.at.n) for (const r of K.eventsOf([], t.at, left, bar.time, { staff, hidden: true })) t.events.push(r);
            to.voices[place] = t.events;
        }
        for (let i = 0; i < st.part.staves; i++) {
            while (to.voices.length <= i * 4) to.voices.push([]);
            if (!to.voices[i * 4].length) to.voices[i * 4].push(makeEvent([], 1, 0, { length: bar.length, wholeBar: true, staff: i }));
        }
    }

    attributes(e, b, at) {
        const s = this.score, st = this.st;
        if (kid(e, 'divisions')) st.divisions = numOf(kid(e, 'divisions'), 1);
        const tr = kid(e, 'transpose');
        if (tr) {
            const octaves = numOf(kid(tr, 'octave-change'), 0);
            const steps = numOf(kid(tr, 'diatonic'), Math.round(numOf(kid(tr, 'chromatic'), 0) * 7 / 12)) + octaves * 7, semitones = numOf(kid(tr, 'chromatic'), 0) + octaves * 12;
            st.transpose = steps || semitones ? { steps, semitones } : null;
            st.part.transpose = st.transpose;
        }
        const time = kid(e, 'time');
        if (time && !st.index && !kid(time, 'senza-misura')) {
            const beats = textOf(kid(time, 'beats')).split('+').map(Number), sign = attr(time, 'symbol');
            s.setTime(b, { beats, unit: numOf(kid(time, 'beat-type'), 4), symbol: sign === 'common' || sign === 'cut' ? sign : '' });
        }
        const key = kid(e, 'key');
        if (key && !st.index) {
            let fifths = numOf(kid(key, 'fifths'), 0);
            const mode = textOf(kid(key, 'mode'));
            // The signature is the written one; the score's is what sounds.
            if (st.transpose) fifths = K.shiftFifths(fifths, st.transpose);
            s.setKey(b, { fifths, mode: K.MODES[mode] !== undefined ? mode : 'major' });
        }
        for (const c of kids(e, 'clef')) {
            const staff = Number(attr(c, 'number') || 1) - 1, sign = textOf(kid(c, 'sign')), line = numOf(kid(c, 'line'), 0), oct = numOf(kid(c, 'clef-octave-change'), 0);
            const clef = sign === 'G' ? (oct < 0 ? 'treble8' : oct > 0 ? 'treble8va' : 'treble') : sign === 'F' ? (oct < 0 ? 'bass8' : 'bass') : sign === 'C' ? ({ 1: 'soprano', 2: 'mezzo', 4: 'tenor' }[line] || 'alto') : 'percussion';
            if (staff >= st.part.staves) continue;
            if (!st.clefSeen[staff] && !b && !at.n) st.part.clefs[staff] = clef;
            else st.part.bars[b].clefs.push({ at, staff, clef });
            st.clefSeen[staff] = true;
        }
    }

    addPitch(e, event) {
        const st = this.st, p = kid(e, 'pitch'), u = kid(e, 'unpitched');
        const from = p || u;
        if (!from) return;
        let n = { step: textOf(kid(from, p ? 'step' : 'display-step')) || 'B', alter: Math.round(numOf(kid(from, 'alter'), 0)), octave: numOf(kid(from, p ? 'octave' : 'display-octave'), 4) };
        if (p && st.transpose) n = K.shiftNote(n, st.transpose);
        if (u) n = K.drumFromPlace(n, textOf(kid(e, 'notehead')));
        n.tie = kids(e, 'tie').some((t) => attr(t, 'type') === 'start');
        const accidental = kid(e, 'accidental');
        if (accidental && (attr(accidental, 'cautionary') === 'yes' || attr(accidental, 'parentheses') === 'yes')) n.showAccidental = true;
        event.notes.push(n);
        event.notes.sort((x, y) => midiOf(x) - midiOf(y));
    }

    note(e, staff, duration, grace, bar) {
        const st = this.st, mod = kid(e, 'time-modification'), voice = textOf(kid(e, 'voice')) || '1';
        let base = TYPES[textOf(kid(e, 'type'))], dots = kids(e, 'dot').length;
        const more = { staff };
        if (mod) more.tuplet = { n: numOf(kid(mod, 'actual-notes'), 3), of: numOf(kid(mod, 'normal-notes'), 2) };
        const rest = kid(e, 'rest');
        if (rest && (attr(rest, 'measure') === 'yes' || base === undefined && duration.eq(K.beatsOf(bar.time).length))) { base = 1; dots = 0; more.wholeBar = true; }
        if (base === undefined) {
            const w = writtenAs(mod ? duration.mul(new Fraction(more.tuplet.n, more.tuplet.of)) : duration) || { base: 4, dots: 0 };
            base = w.base; dots = w.dots;
        }
        more.length = grace ? lengthOf(base, dots) : duration;
        if (grace) more.grace = attr(grace, 'slash') === 'yes' ? 'acciaccatura' : 'appoggiatura';
        if (attr(e, 'print-object') === 'no') more.hidden = true;
        const event = makeEvent([], base, dots, more);
        this.addPitch(e, event);
        if (more.tuplet) {
            // Files without the bracket's marks are grouped by count.
            const group = st.tuplet[voice], marks = kids(e, 'notations').flatMap((n) => kids(n, 'tuplet'));
            if (marks.some((t) => attr(t, 'type') === 'start') || !group) { event.tuplet.start = true; st.tuplet[voice] = { sum: 0, marked: marks.length > 0, want: more.tuplet.of / base }; }
            const g = st.tuplet[voice];
            g.sum += event.length.valueOf();
            if (marks.some((t) => attr(t, 'type') === 'stop') || !g.marked && g.sum >= g.want - 1e-9) { event.tuplet.stop = true; st.tuplet[voice] = null; }
        } else st.tuplet[voice] = null;
        for (const l of kids(e, 'lyric')) {
            const syl = textOf(kid(l, 'syllabic')), t = kids(l, 'text').map(textOf).join(' ');
            if (t) (event.lyrics || (event.lyrics = [])).push({ verse: Number(attr(l, 'number')) || 1, text: t, hyphen: syl === 'begin' || syl === 'middle', extend: !!kid(l, 'extend') });
        }
        return event;
    }

    notations(e, event) {
        const st = this.st;
        for (const n of kids(e, 'notations')) for (const x of kids(n)) {
            if (x.name === 'slur') {
                const id = attr(x, 'number') || '1', type = attr(x, 'type');
                if (type === 'start') { st.slurs[id] = ++this.slurs; (event.slurStart || (event.slurStart = [])).push(this.slurs); }
                if (type === 'stop' && st.slurs[id]) { (event.slurEnd || (event.slurEnd = [])).push(st.slurs[id]); st.slurs[id] = 0; }
            } else if (x.name === 'articulations') {
                for (const a of kids(x)) {
                    if (TOUCH[a.name]) (event.articulations || (event.articulations = [])).push(TOUCH[a.name]);
                    if (a.name === 'breath-mark') (event.ornaments || (event.ornaments = [])).push('breath');
                }
            } else if (x.name === 'ornaments') {
                for (const a of kids(x)) {
                    if (ORNAMENT[a.name]) (event.ornaments || (event.ornaments = [])).push(ORNAMENT[a.name]);
                    if (a.name === 'tremolo' && (attr(a, 'type') || 'single') === 'single') event.tremolo = numOf(a, 3);
                }
            } else if (x.name === 'technical') {
                for (const a of kids(x)) {
                    if (TECHNIQUE[a.name]) (event.ornaments || (event.ornaments = [])).push(TECHNIQUE[a.name]);
                    if (a.name === 'fingering' && numOf(a)) (event.fingering || (event.fingering = [])).push(numOf(a));
                }
            } else if (x.name === 'fermata') event.fermata = true;
            else if (x.name === 'arpeggiate') event.arpeggio = true;
            else if ((x.name === 'glissando' || x.name === 'slide') && attr(x, 'type') === 'start') (event.ornaments || (event.ornaments = [])).push('gliss');
        }
    }

    tempo(b, at, t) {
        if (at.cmp(this.score.bars[b].length) >= 0 || !(t.bpm > 0)) return;
        const was = this.score.bars[b].tempos.find((x) => x.at.eq(at));
        this.score.setTempo(b, was ? { bpm: t.bpm, unit: t.unit || (was.unit.eq(new Fraction(1, 4)) ? was.unit : undefined), text: t.text || was.text } : t, at);
    }

    direction(e, b, at) {
        const st = this.st, to = st.part.bars[b], staff = Math.min(st.part.staves, numOf(kid(e, 'staff'), 1)) - 1, marks = this.score.bars[b].marks;
        if (at.n < 0) at = ZERO;
        let words = '', metronome = null;
        const once = (kind, text) => { if (!marks.some((m) => m.kind === kind)) marks.push({ at, kind, text: text || '' }); };
        for (const t of kids(e, 'direction-type')) for (const x of kids(t)) {
            if (x.name === 'dynamics') { const d = kids(x)[0]; if (d) to.marks.push({ at, staff, kind: 'dynamic', value: d.name === 'other-dynamics' ? textOf(d) : d.name }); }
            else if (x.name === 'words') words += (words ? ' ' : '') + textOf(x);
            else if (x.name === 'rehearsal') once('rehearsal', textOf(x));
            else if (x.name === 'segno' || x.name === 'coda') once(x.name);
            else if (x.name === 'metronome') metronome = x;
            else if (x.name === 'wedge') {
                const id = attr(x, 'number') || '1', type = attr(x, 'type');
                if (type === 'crescendo' || type === 'diminuendo') to.marks.push(st.wedges[id] = { at, staff, kind: 'wedge', type, end: null });
                else if (type === 'stop' && st.wedges[id]) { st.wedges[id].end = { bar: b, at }; st.wedges[id] = null; }
            } else if (x.name === 'octave-shift') {
                const type = attr(x, 'type');
                if (type === 'stop') { if (st.octaves[staff]) st.octaves[staff].end = { bar: b, at }; st.octaves[staff] = null; }
                else if (type === 'up' || type === 'down') to.marks.push(st.octaves[staff] = { at, staff, kind: 'octave', shift: (type === 'down' ? 1 : -1) * (Number(attr(x, 'size')) === 15 ? 2 : 1), end: null });
            } else if (x.name === 'pedal') {
                const type = attr(x, 'type');
                if ((type === 'stop' || type === 'change') && st.pedal) { st.pedal.end = { bar: b, at }; st.pedal = null; }
                if (type === 'start' || type === 'change') to.marks.push(st.pedal = { at, staff, kind: 'pedal', end: null });
            }
        }
        const sound = kid(e, 'sound'), bpm = Number(attr(sound, 'tempo'));
        for (const [name, kind] of [['dacapo', 'dc'], ['dalsegno', 'ds'], ['fine', 'fine'], ['tocoda', 'tocoda']]) if (attr(sound, name)) { once(kind, words); words = ''; }
        if (metronome) {
            const unit = TYPES[textOf(kid(metronome, 'beat-unit'))] || 4, n = parseFloat(textOf(kid(metronome, 'per-minute')));
            if (n) { this.tempo(b, at, { bpm: n, unit: lengthOf(unit, kids(metronome, 'beat-unit-dot').length), text: words }); words = ''; }
        } else if (bpm) { this.tempo(b, at, { bpm, text: words }); words = ''; }
        if (words) to.marks.push({ at, staff, kind: 'words', text: words });
    }

    harmony(e, to, at) {
        const root = kid(e, 'root');
        if (!root) return;
        const p = (x, a, b) => ({ step: textOf(kid(x, a)), alter: numOf(kid(x, b), 0) });
        const bass = kid(e, 'bass'), kind = kid(e, 'kind'), shift = this.st.transpose;
        let r = p(root, 'root-step', 'root-alter'), low = bass ? p(bass, 'bass-step', 'bass-alter') : null;
        if (shift) { r = K.shiftNote(Object.assign({ octave: 4 }, r), shift); if (low) low = K.shiftNote(Object.assign({ octave: 4 }, low), shift); }
        const degrees = kids(e, 'degree').map((d) => `${{ '-1': 'b', 1: '#' }[textOf(kid(d, 'degree-alter'))] || (textOf(kid(d, 'degree-type')) === 'add' ? 'add' : '')}${textOf(kid(d, 'degree-value'))}`).join('');
        const name = (n) => n.step + K.accidentalText(n.alter);
        const c = K.parseChord(`${name(r)}${K.chordFromXml(textOf(kind), attr(kind, 'text'))}${degrees}${low ? `/${name(low)}` : ''}`, true);
        if (c) to.chords.push(Object.assign({ at }, c));
    }

    barline(e, b) {
        if (this.st.index) return;
        const bar = this.score.bars[b], repeat = kid(e, 'repeat'), ending = kid(e, 'ending'), style = textOf(kid(e, 'bar-style'));
        if (repeat && attr(repeat, 'direction') === 'forward') bar.repeatStart = true;
        else if (repeat) bar.repeatEnd = Number(attr(repeat, 'times')) || 2;
        else if (style === 'light-light') bar.barline = 'double';
        else if (style === 'light-heavy') bar.barline = 'final';
        if (ending && attr(ending, 'type') === 'start') this.st.ending = (attr(ending, 'number') || '1').split(/[\s,]+/).map(Number);
        if (this.st.ending) bar.ending = this.st.ending;
        if (ending && attr(ending, 'type') !== 'start') this.st.ending = null;
    }
}

// ---- out ------------------------------------------------------------------------------

function writeMusicXML(score) {
    const esc = (t) => globalThis.__bro_office.escape(String(t));
    const out = ['<?xml version="1.0" encoding="UTF-8"?>', '<!DOCTYPE score-partwise PUBLIC "-//Recordare//DTD MusicXML 4.0 Partwise//EN" "http://www.musicxml.org/dtds/partwise.dtd">', '<score-partwise version="4.0">'];
    const put = (s) => out.push(s);
    if (score.title) put(`<work><work-title>${esc(score.title)}</work-title></work>`);
    if (score.subtitle) put(`<movement-title>${esc(score.subtitle)}</movement-title>`);
    put('<identification>');
    if (score.composer) put(`<creator type="composer">${esc(score.composer)}</creator>`);
    if (score.lyricist) put(`<creator type="lyricist">${esc(score.lyricist)}</creator>`);
    if (score.rights) put(`<rights>${esc(score.rights)}</rights>`);
    put('<encoding><software>bro.score</software></encoding></identification>');
    put('<part-list>');
    score.parts.forEach((p, i) => {
        const channel = p.percussion ? 10 : (i % 15) + (i % 15 >= 9 ? 2 : 1);
        put(`<score-part id="P${i + 1}"><part-name>${esc(p.name)}</part-name><part-abbreviation>${esc(p.abbreviation)}</part-abbreviation>`);
        put(`<score-instrument id="P${i + 1}-I1"><instrument-name>${esc(p.instrument)}</instrument-name></score-instrument>`);
        put(`<midi-instrument id="P${i + 1}-I1"><midi-channel>${channel}</midi-channel><midi-program>${p.program + 1}</midi-program>`);
        put(`<volume>${Math.min(100, Math.round(80 * Math.sqrt(p.volume)))}</volume><pan>${Math.round((p.pan || 0) * 90)}</pan></midi-instrument></score-part>`);
    });
    put('</part-list>');
    score.parts.forEach((p, i) => writePart(score, p, i, put, esc));
    put('</score-partwise>');
    return `${out.join('\n')}\n`;
}

function writePart(score, p, index, put, esc) {
    // Divisions that every length of the part divides.
    let div = 1;
    const need = (f) => { const q = f.mul(new Fraction(4, 1)); let a = div, b = q.d; while (b) [a, b] = [b, a % b]; div = div / a * q.d; };
    for (const x of score.events(p)) if (!x.event.grace) need(x.event.length);
    for (const b of p.bars) for (const m of b.marks.concat(b.chords, b.clefs)) { need(m.at); if (m.end) need(m.end.at); }
    for (const b of score.bars) { need(b.length); for (const t of b.tempos) need(t.at); }
    const units = (f) => { const v = f.mul(new Fraction(4 * div, 1)); return Math.round(v.valueOf()); };
    const back = p.transpose ? { steps: -p.transpose.steps, semitones: -p.transpose.semitones } : null;
    const written = (n) => (back ? K.shiftNote(n, back) : n);
    const slurs = new Map();
    const started = { wedge: 0 };

    put(`<part id="P${index + 1}">`);
    score.bars.forEach((bar, b) => {
        const mine = p.bars[b], before = score.bars[b - 1];
        const short = b === 0 && bar.length.cmp(K.beatsOf(bar.time).length) < 0;
        put(`<measure number="${bar.number}"${short ? ' implicit="yes"' : ''}>`);
        if (bar.break && !index) put(`<print new-${bar.break}="yes"/>`);
        const newKey = !before || !K.sameKey(before.key, bar.key), newTime = !before || !K.sameTime(before.time, bar.time);
        if (!b || newKey || newTime) {
            put('<attributes>');
            if (!b) put(`<divisions>${div}</divisions>`);
            if (newKey) put(`<key><fifths>${back ? K.shiftFifths(bar.key.fifths, back) : bar.key.fifths}</fifths><mode>${bar.key.mode}</mode></key>`);
            if (newTime) put(`<time${bar.time.symbol ? ` symbol="${bar.time.symbol}"` : ''}><beats>${bar.time.beats.join('+')}</beats><beat-type>${bar.time.unit}</beat-type></time>`);
            if (!b) {
                if (p.staves > 1) put(`<staves>${p.staves}</staves>`);
                p.clefs.forEach((c, i) => put(clefXml(c, i)));
                if (p.transpose) {
                    const o = Math.trunc(p.transpose.semitones / 12);
                    put(`<transpose><diatonic>${p.transpose.steps - o * 7}</diatonic><chromatic>${p.transpose.semitones - o * 12}</chromatic>${o ? `<octave-change>${o}</octave-change>` : ''}</transpose>`);
                }
            }
            put('</attributes>');
        }
        if (bar.repeatStart || bar.ending && !(before && before.ending && before.ending.join() === bar.ending.join()))
            put(`<barline location="left">${bar.repeatStart ? '<bar-style>heavy-light</bar-style>' : ''}${bar.ending && !(before && before.ending && before.ending.join() === bar.ending.join()) ? `<ending number="${bar.ending.join(',')}" type="start"/>` : ''}${bar.repeatStart ? '<repeat direction="forward"/>' : ''}</barline>`);

        // What is said about the bar, in the order of its places.
        const said = [];
        const direction = (at, staff, body, sound) => said.push([at, `<direction placement="${/<(wedge|dynamics|pedal)/.test(body) ? 'below' : 'above'}"><direction-type>${body}</direction-type><staff>${(staff || 0) + 1}</staff>${sound || ''}</direction>`]);
        if (!index) {
            for (const t of bar.tempos) {
                const w = writtenAs(t.unit) || { base: 4, dots: 0 }, quarter = t.bpm * t.unit.valueOf() * 4;
                said.push([t.at, `<direction placement="above">${t.text ? `<direction-type><words>${esc(t.text)}</words></direction-type>` : ''}<direction-type><metronome><beat-unit>${typeName(w.base)}</beat-unit>${'<beat-unit-dot/>'.repeat(w.dots)}<per-minute>${t.bpm}</per-minute></metronome></direction-type><sound tempo="${quarter}"/></direction>`]);
            }
            for (const m of bar.marks) {
                const sound = { dc: '<sound dacapo="yes"/>', ds: '<sound dalsegno="segno"/>', fine: '<sound fine="yes"/>', tocoda: '<sound tocoda="coda"/>' }[m.kind];
                const word = { dc: 'D.C.', ds: 'D.S.', fine: 'Fine', tocoda: 'To Coda' }[m.kind];
                direction(m.at, 0, m.kind === 'rehearsal' ? `<rehearsal>${esc(m.text)}</rehearsal>` : word ? `<words>${esc(m.text || word)}</words>` : `<${m.kind}/>`, sound);
            }
        }
        for (const m of mine.marks) {
            if (m.kind === 'dynamic') direction(m.at, m.staff, `<dynamics><${m.value}/></dynamics>`);
            else if (m.kind === 'words') direction(m.at, m.staff, `<words>${esc(m.text)}</words>`);
            else if (m.kind === 'wedge') direction(m.at, m.staff, `<wedge type="${m.type}"/>`);
            else if (m.kind === 'pedal') direction(m.at, m.staff, '<pedal type="start" line="yes"/>');
            else if (m.kind === 'octave') direction(m.at, m.staff, `<octave-shift type="${m.shift > 0 ? 'down' : 'up'}" size="${Math.abs(m.shift) === 2 ? 15 : 8}"/>`);
        }
        for (const other of p.bars) for (const m of other.marks) if (m.end && m.end.bar === b) {
            if (m.kind === 'wedge') direction(m.end.at, m.staff, '<wedge type="stop"/>');
            if (m.kind === 'pedal') direction(m.end.at, m.staff, '<pedal type="stop" line="yes"/>');
            if (m.kind === 'octave') direction(m.end.at, m.staff, `<octave-shift type="stop" size="${Math.abs(m.shift) === 2 ? 15 : 8}"/>`);
        }
        for (const c of mine.chords) said.push([c.at, chordXml(c, back)]);
        for (const c of mine.clefs) said.push([c.at, `<attributes>${clefXml(c.clef, c.staff)}</attributes>`]);
        // An end is said before a beginning in the same place.
        said.sort((x, y) => x[0].cmp(y[0]) || (/type="stop"/.test(y[1]) ? 1 : 0) - (/type="stop"/.test(x[1]) ? 1 : 0));

        let at = ZERO, wrote = false;
        mine.voices.forEach((voice, v) => {
            if (!voice.length) return;
            if (at.n) put(`<backup><duration>${units(at)}</duration></backup>`);
            at = ZERO;
            for (const e of voice) {
                while (!wrote && said.length && said[0][0].cmp(at) <= 0) put(said.shift()[1]);
                noteXml(e, v, p, put, esc, units, written, slurs, started);
                if (!e.grace) at = at.add(e.length);
            }
            if (!wrote) for (const x of said.splice(0)) {
                // Past the last note that begins: from where the voice stands.
                const off = units(x[0]) - units(at);
                put(off && /^<direction/.test(x[1]) ? x[1].replace(/<staff>/, `<offset>${off}</offset><staff>`) : x[1]);
            }
            wrote = true;
        });
        const after = score.bars[b + 1];
        const ends = bar.ending && !(after && after.ending && after.ending.join() === bar.ending.join());
        const style = bar.repeatEnd || bar.barline === 'final' || b === score.bars.length - 1 ? 'light-heavy' : bar.barline === 'double' ? 'light-light' : '';
        if (style || ends) put(`<barline location="right">${style ? `<bar-style>${style}</bar-style>` : ''}${ends ? `<ending number="${bar.ending.join(',')}" type="${bar.repeatEnd ? 'stop' : 'discontinue'}"/>` : ''}${bar.repeatEnd ? `<repeat direction="backward"${bar.repeatEnd > 2 ? ` times="${bar.repeatEnd}"` : ''}/>` : ''}</barline>`);
        put('</measure>');
    });
    put('</part>');
}

function clefXml(name, staff) {
    const c = K.CLEFS[name];
    const sign = { gClef: 'G', fClef: 'F', cClef: 'C' }[c.glyph];
    return `<clef number="${staff + 1}"><sign>${sign || 'percussion'}</sign>${sign ? `<line>${c.line + 1}</line>` : ''}${c.below ? '<clef-octave-change>-1</clef-octave-change>' : c.above ? '<clef-octave-change>1</clef-octave-change>' : ''}</clef>`;
}
function chordXml(c, back) {
    const w = (n) => (back ? K.shiftNote(Object.assign({ octave: 4 }, n), back) : n);
    const root = w(c.root), bass = c.bass ? w(c.bass) : null;
    const esc = globalThis.__bro_office.escape;
    return `<harmony><root><root-step>${root.step}</root-step>${root.alter ? `<root-alter>${root.alter}</root-alter>` : ''}</root><kind text="${esc(c.kind)}">${K.chordToXml(c)}</kind>${bass ? `<bass><bass-step>${bass.step}</bass-step>${bass.alter ? `<bass-alter>${bass.alter}</bass-alter>` : ''}</bass>` : ''}</harmony>`;
}

const reverse = (map, v) => Object.keys(map).find((k) => map[k] === v);

function noteXml(e, voice, part, put, esc, units, written, slurs) {
    const staff = part.staves > 1 ? `<staff>${(e.staff || 0) + 1}</staff>` : '';
    const list = e.notes.length ? e.notes : [null];
    list.forEach((n, i) => {
        let s = `<note${e.hidden ? ' print-object="no"' : ''}>`;
        if (e.grace) s += e.grace === 'acciaccatura' ? '<grace slash="yes"/>' : '<grace/>';
        if (i) s += '<chord/>';
        if (!n) s += e.wholeBar ? '<rest measure="yes"/>' : '<rest/>';
        else if (part.percussion) {
            const place = K.drumPlace(midiOf(n));
            s += `<unpitched><display-step>${place.step}</display-step><display-octave>${place.octave}</display-octave></unpitched>`;
        } else {
            const w = written(n);
            s += `<pitch><step>${w.step}</step>${w.alter ? `<alter>${w.alter}</alter>` : ''}<octave>${w.octave}</octave></pitch>`;
        }
        if (!e.grace) s += `<duration>${units(e.length)}</duration>`;
        const tied = n && slurs.get(`t${voice}/${midiOf(n)}`);
        if (tied) s += '<tie type="stop"/>';
        if (n && n.tie) s += '<tie type="start"/>';
        s += `<voice>${voice + 1}</voice>`;
        if (!e.wholeBar) s += `<type>${typeName(e.base)}</type>${'<dot/>'.repeat(e.dots)}`;
        if (n && n.showAccidental) s += `<accidental cautionary="yes">${{ '-2': 'flat-flat', '-1': 'flat', 0: 'natural', 1: 'sharp', 2: 'double-sharp' }[written(n).alter]}</accidental>`;
        if (e.tuplet) s += `<time-modification><actual-notes>${e.tuplet.n}</actual-notes><normal-notes>${e.tuplet.of}</normal-notes></time-modification>`;
        if (n && part.percussion && K.drumPlace(midiOf(n)).head) s += `<notehead>${K.drumPlace(midiOf(n)).head}</notehead>`;
        s += staff;
        let t = '';
        if (tied) t += '<tied type="stop"/>';
        if (n && n.tie) t += '<tied type="start"/>';
        if (n) slurs.set(`t${voice}/${midiOf(n)}`, !!n.tie);
        if (!i) {
            for (const id of e.slurEnd || []) { t += `<slur number="${slurs.get(id) || 1}" type="stop"/>`; slurs.delete(id); }
            for (const id of e.slurStart || []) {
                const used = new Set([...slurs].filter((x) => typeof x[0] === 'number').map((x) => x[1]));
                let k = 1;
                while (used.has(k)) k++;
                slurs.set(id, k);
                t += `<slur number="${k}" type="start"/>`;
            }
            if (e.tuplet && e.tuplet.start) t += '<tuplet type="start"/>';
            if (e.tuplet && e.tuplet.stop) t += '<tuplet type="stop"/>';
            const orn = (e.ornaments || []).filter((o) => reverse(ORNAMENT, o)).map((o) => `<${reverse(ORNAMENT, o)}/>`).join('') + (e.tremolo ? `<tremolo type="single">${e.tremolo}</tremolo>` : '');
            if (orn) t += `<ornaments>${orn}</ornaments>`;
            const tech = (e.ornaments || []).filter((o) => reverse(TECHNIQUE, o)).map((o) => `<${reverse(TECHNIQUE, o)}/>`).join('') + (e.fingering || []).map((f) => `<fingering>${f}</fingering>`).join('');
            if (tech) t += `<technical>${tech}</technical>`;
            const art = (e.articulations || []).map((a) => `<${reverse(TOUCH, a)}/>`).join('') + ((e.ornaments || []).includes('breath') ? '<breath-mark/>' : '');
            if (art) t += `<articulations>${art}</articulations>`;
            if (e.fermata) t += '<fermata/>';
        }
        if (e.arpeggio) t += '<arpeggiate/>';
        if (t) s += `<notations>${t}</notations>`;
        if (!i) for (const l of e.lyrics || []) {
            const before = slurs.get(`h${l.verse}`);
            s += `<lyric number="${l.verse}"><syllabic>${l.hyphen ? (before ? 'middle' : 'begin') : before ? 'end' : 'single'}</syllabic><text>${esc(l.text)}</text>${l.extend ? '<extend/>' : ''}</lyric>`;
            slurs.set(`h${l.verse}`, l.hyphen);
        }
        put(`${s}</note>`);
    });
}

/** The .mxl of a score: its MusicXML zipped as the format says. */
function writeMXL(score) {
    const zip = globalThis.bro.zip.create();
    zip.add('mimetype', 'application/vnd.recordare.musicxml', { store: true });
    zip.add('META-INF/container.xml', '<?xml version="1.0" encoding="UTF-8"?>\n<container><rootfiles><rootfile full-path="score.musicxml" media-type="application/vnd.recordare.musicxml+xml"/></rootfiles></container>\n');
    zip.add('score.musicxml', writeMusicXML(score));
    return zip.finish();
}

Object.assign(K, { readMusicXML, writeMusicXML, writeMXL });
})();
