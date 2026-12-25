// ABC notation (abcnotation.com, standard 2.1) in and out of a Score. A voice
// (V:) is a part; the drawing and page directives (%%) are passed over.
(function () {
'use strict';
const K = globalThis.__bro_score;
const { Fraction, ZERO, frac, writtenAs, eventsOf, makeEvent, midiOf } = K;

const DECORATIONS = {
    '.': 'staccato', '~': 'turn', H: 'fermata', L: 'accent', M: 'mordent', P: 'prall', T: 'trill', u: 'upbow', v: 'downbow', O: 'coda', S: 'segno',
    staccato: 'staccato', accent: 'accent', '>': 'accent', emphasis: 'accent', tenuto: 'tenuto', marcato: 'marcato', '^': 'marcato', wedge: 'staccatissimo',
    fermata: 'fermata', trill: 'trill', mordent: 'mordent', lowermordent: 'mordent', uppermordent: 'prall', pralltriller: 'prall', roll: 'turn', turn: 'turn',
    invertedturn: 'invertedturn', upbow: 'upbow', downbow: 'downbow', arpeggio: 'arpeggio', open: 'harmonic', pizz: 'pizz', arco: 'arco', breath: 'breath',
    segno: 'segno', coda: 'coda', fine: 'fine', 'D.C.': 'dc', 'D.S.': 'ds', dacapo: 'dc', dacoda: 'tocoda',
};
const TOUCHES = new Set(['staccato', 'accent', 'tenuto', 'marcato', 'staccatissimo']);
const SIGNS = new Set(['segno', 'coda', 'fine', 'dc', 'ds', 'tocoda']);
const CLEF_NAMES = { treble: 'treble', bass: 'bass', alto: 'alto', tenor: 'tenor', 'treble-8': 'treble8', 'treble+8': 'treble8va', perc: 'percussion', soprano: 'soprano', G: 'treble', F: 'bass', C: 'alto' };

function readABC(text, options) {
    const want = options && options.tune;
    let tunes = String(text).replace(/\r/g, '').split(/^(?=X:)/m).filter((t) => /^K:/m.test(t));
    if (!tunes.length) throw new SyntaxError('bro.score: the ABC has no tune (a K: line begins its music)');
    if (want !== undefined) tunes = tunes.filter((t, i) => new RegExp(`^X:\\s*${want}\\s*$`, 'm').test(t) || i + 1 === want).slice(0, 1);
    if (!tunes.length) throw new RangeError(`bro.score: the ABC has no tune ${want}`);
    return readTune(tunes[0]);
}

function readTune(text) {
    const score = new K.Score();
    const head = { unit: null, time: K.parseTime('4/4'), key: K.parseKey('C'), tempo: null };
    const voices = new Map();
    const props = new Map();
    let voice = null, inBody = false, lineNumber = 0;
    const fail = (m) => { throw new SyntaxError(`bro.score: ABC line ${lineNumber}: ${m}`); };

    const unitOf = (time) => { const s = time.beats.reduce((a, b) => a + b, 0) / time.unit; return s < 0.75 ? new Fraction(1, 16) : new Fraction(1, 8); };
    function keyOf(v, st) {
        const clef = /(?:clef=)?\b(treble[+-]8|treble|bass|alto|tenor|perc|soprano)\b/.exec(v);
        if (clef && st) st.clef = CLEF_NAMES[clef[1]];
        const t = v.replace(/\b(clef|middle|transpose|octave|stafflines|staffscale)=\S+/g, '').replace(/\b(treble[+-]?8?|bass|alto|tenor|perc)\b/g, '').trim();
        if (!t || /^none/i.test(t)) return K.parseKey('C');
        if (/^H[Pp]/.test(t)) return K.parseKey('D');
        return K.parseKey(/^[A-Ga-g][#b]?\s*[A-Za-z]*/.exec(t)[0]);
    }
    function voiceOf(id, more) {
        let v = voices.get(id);
        if (!v) {
            v = { id, name: '', clef: null, bars: [], bar: null, unit: null, key: null, broken: null, tuplet: null, pending: [], chord: [], slurs: [], slurId: voices.size * 1000, verses: 0, sungFrom: 0, sung: [], acc: {}, octave: 0, deco: [], grace: null };
            v.bar = freshBar();
            voices.set(id, v);
        }
        const all = `${props.get(id) || ''} ${more || ''}`;
        const name = /\bn(?:ame|m)=(?:"([^"]*)"|(\S+))/.exec(all), clef = /(?:clef=|\s)(treble[+-]8|treble|bass|alto|tenor|perc|soprano)\b/.exec(all), oct = /octave=(-?\d)/.exec(all);
        if (name) v.name = name[1] !== undefined ? name[1] : name[2];
        if (clef) v.clef = CLEF_NAMES[clef[1]];
        if (oct) v.octave = Number(oct[1]);
        return v;
    }
    const freshBar = () => ({ events: [], at: ZERO, chords: [], marks: [], signs: [], start: false, end: 0, ending: null, line: '', time: null, key: null, tempo: null, break: false });
    const used = (v) => v.bar.events.length > 0;

    function field(letter, value) {
        const v = inBody ? voice || (voice = voiceOf('1')) : null;
        switch (letter) {
            case 'T': if (!score.title) score.title = value; else if (!score.subtitle) score.subtitle = value; break;
            case 'C': score.composer = score.composer ? `${score.composer}, ${value}` : value; break;
            case 'Z': case 'A': if (!score.lyricist && letter === 'A') score.lyricist = value; break;
            case 'L': { const u = frac(value); if (v) v.unit = u; else head.unit = u; break; }
            case 'M': {
                if (/^none/i.test(value)) break;
                const t = K.parseTime(value.replace(/[()\s]/g, ''));
                if (v) v.bar.time = t; else { head.time = t; }
                break;
            }
            case 'Q': {
                const m = /(?:(\d+\/\d+)(?:\s+\d+\/\d+)*\s*=\s*)?(\d+)?/.exec(value.replace(/"[^"]*"/g, '')), word = /"([^"]*)"/.exec(value);
                const t = { bpm: m && m[2] ? Number(m[2]) : 0, unit: m && m[1] || '1/4', text: word ? word[1] : '' };
                if (!t.bpm) { if (!t.text) break; t.bpm = K.tempoOfWord ? K.tempoOfWord(t.text) : 100; }
                if (v) { v.bar.tempo = Object.assign(t, { at: v.bar.at }); } else head.tempo = t;
                break;
            }
            case 'V': {
                const m = /^(\S+)\s*(.*)$/.exec(value);
                if (!m) break;
                if (inBody) voice = voiceOf(m[1], m[2]);
                else { props.set(m[1], m[2]); voiceOf(m[1], m[2]); }
                break;
            }
            case 'K':
                if (v) { v.bar.key = v.key = keyOf(value, v); v.acc = {}; } else { head.key = keyOf(value, head); inBody = true; }
                break;
            default: break;
        }
    }

    function readLength(s) {
        // '', '2', '/2', '//', '3/2', '3/'
        const m = /^(\d*)(\/*)(\d*)$/.exec(s);
        let f = new Fraction(m[1] ? Number(m[1]) : 1, 1);
        if (m[2]) f = f.div(new Fraction(m[3] ? Number(m[3]) : 2 ** m[2].length, 1));
        return f;
    }
    function pitch(v, acc, letter, marks) {
        const step = letter.toUpperCase();
        let octave = letter === step ? 4 : 5;
        for (const c of marks) octave += c === "'" ? 1 : -1;
        octave += v.octave;
        const id = step + octave;
        const key = v.key || head.key;
        const alter = acc ? { '^': 1, '^^': 2, _: -1, __: -2, '=': 0 }[acc] : v.acc[id] !== undefined ? v.acc[id] : K.keyAlter(key.fifths, step) + 0;
        if (acc) v.acc[id] = alter;
        return { step, alter: alter || 0, octave, tie: false };
    }
    function addSound(v, notes, mult, more) {
        const unit = v.unit || head.unit || unitOf(head.time);
        let written = unit.mul(mult);
        if (v.grace) {
            const w = writtenAs(new Fraction(1, 8));
            v.bar.events.push(makeEvent(notes, w.base, w.dots, { grace: v.grace }));
            return null;
        }
        let half = null;
        if (v.broken) {
            // a>b: this one is what is left of the pair.
            const { event, times, dir } = v.broken;
            const small = new Fraction(1, 2 ** times), big = new Fraction(2 ** (times + 1) - 1, 2 ** times);
            const was = event.pendingLength;
            event.pendingLength = was.mul(dir === '>' ? big : small);
            half = dir === '>' ? small : big;
            written = written.mul(half);
            v.bar.at = v.bar.at.add(event.pendingLength.sub(was));
            v.broken = null;
        }
        const e = { notes, pendingLength: written, tuplet: null, more: more || {} };
        for (const d of v.deco) {
            const name = DECORATIONS[d];
            if (/^(p+|mp|mf|f+|sfz)$/.test(d)) v.bar.marks.push({ at: v.bar.at, staff: 0, kind: 'dynamic', value: d });
            else if (d === 'crescendo(' || d === '<(' || d === 'diminuendo(' || d === '>(') { v.wedge = { at: v.bar.at, staff: 0, kind: 'wedge', type: d[0] === 'c' || d[0] === '<' ? 'crescendo' : 'diminuendo', end: null }; v.bar.marks.push(v.wedge); }
            else if (/^(crescendo|diminuendo|<|>)\)$/.test(d)) { if (v.wedge) v.wedge.end = { bar: v.bars.length, at: v.bar.at }; v.wedge = null; }
            else if (SIGNS.has(name)) v.bar.signs.push({ at: v.bar.at, kind: name, text: '' });
            else if (TOUCHES.has(name)) (e.more.articulations || (e.more.articulations = [])).push(name);
            else if (name === 'fermata') e.more.fermata = true;
            else if (name === 'arpeggio') e.more.arpeggio = true;
            else if (name) (e.more.ornaments || (e.more.ornaments = [])).push(name);
        }
        v.deco = [];
        if (v.pending.length) { e.more.slurStart = v.pending; v.pending = []; }
        if (v.tuplet) {
            const t = v.tuplet;
            e.tuplet = { n: t.n, of: t.of };
            if (!t.seen++) e.tuplet.start = true;
            if (t.seen === t.count) { e.tuplet.stop = true; v.tuplet = null; }
        }
        v.bar.events.push(e);
        v.bar.at = v.bar.at.add(e.tuplet ? e.pendingLength.mul(new Fraction(e.tuplet.of, e.tuplet.n)) : e.pendingLength);
        if (notes.length) v.sung.push(e);
        return e;
    }
    function closeBar(v, sign, ending) {
        if (used(v) || v.bar.rests) {
            if (/^\|\]/.test(sign)) v.bar.line = 'final';
            else if (/^\|\|/.test(sign)) v.bar.line = 'double';
            if (/^:/.test(sign)) v.bar.end = Math.max(2, /^:*/.exec(sign)[0].length + 1);
            v.bars.push(v.bar);
            v.bar = freshBar();
            v.acc = {};
        }
        if (/:$/.test(sign) && sign !== ':' ) v.bar.start = true;
        if (ending) v.bar.ending = ending.replace(/-/g, ',').split(',').filter(Boolean).map(Number);
    }

    const MUSIC = /\s+|(?<gchord>"[^"]*")|!(?<deco>[^!\s]+)!|\+(?<old>[a-zA-Z.]+)\+|\[(?<inline>[A-Za-z]):(?<value>[^\]]*)\]|(?<bar>:*\|[|\]:]*|:{2,}|\[\|)\s*(?:\[?(?<ending>\d[\d,-]*))?|\[(?<ending2>\d[\d,-]*)|\((?<tuplet>\d)(?::(?<q>\d?))?(?::(?<r>\d?))?|(?<slur>\()|(?<close>\))|(?<grace>\{\/?)|(?<ungrace>\})|(?<broken>>+|<+)|(?<short>[.~HLMOPSTuv](?=[\^_=A-Ga-gxz\[.~HLMOPSTuv("!]))|\[(?<chord>[^\]]+)\](?<clen>\d*\/*\d*)(?<ctie>-?)|(?<acc>\^\^|\^|__|_|=)?(?<note>[A-Ga-g])(?<oct>[',]*)(?<len>\d*\/*\d*)(?<tie>-?)|(?<rest>[zxZX])(?<rlen>\d*\/*\d*)|(?<skip>[&$*;?@`y\\\-]\d*)/y;

    function music(v, body) {
        MUSIC.lastIndex = 0;
        while (MUSIC.lastIndex < body.length) {
            const from = MUSIC.lastIndex, m = MUSIC.exec(body);
            if (!m || !m[0]) { MUSIC.lastIndex = 0; fail(`'${body.slice(from, from + 10)}' is not understood`); }
            const next = MUSIC.lastIndex, g = m.groups;
            if (g.gchord) {
                const t = g.gchord.slice(1, -1);
                if (/^[\^_<>@]/.test(t)) v.bar.marks.push({ at: v.bar.at, staff: 0, kind: 'words', text: t.slice(1) });
                else { const c = K.parseChord(t, true); if (c) v.bar.chords.push(Object.assign({ at: v.bar.at }, c)); else v.bar.marks.push({ at: v.bar.at, staff: 0, kind: 'words', text: t }); }
            } else if (g.deco || g.old) v.deco.push(g.deco || g.old);
            else if (g.short) v.deco.push(g.short);
            else if (g.inline) { field(g.inline, g.value.trim()); if (g.inline === 'V') v = voice; }
            else if (g.bar) closeBar(v, g.bar === '::' ? ':|:' : g.bar, g.ending);
            else if (g.ending2) closeBar(v, '|', g.ending2);
            else if (g.tuplet) {
                const n = Number(g.tuplet), compound = head.time.unit === 8 && head.time.beats[0] % 3 === 0;
                const of = g.q ? Number(g.q) : { 2: 3, 3: 2, 4: 3, 5: compound ? 3 : 2, 6: 2, 7: compound ? 3 : 2, 8: 3, 9: compound ? 3 : 2 }[n];
                v.tuplet = { n, of, count: g.r ? Number(g.r) : n, seen: 0 };
            } else if (g.slur) { v.pending.push(++v.slurId); v.slurs.push(v.slurId); }
            else if (g.close) { const e = v.bar.events[v.bar.events.length - 1] || v.sung[v.sung.length - 1]; if (v.slurs.length && e && e.more) (e.more.slurEnd || (e.more.slurEnd = [])).push(v.slurs.pop()); }
            else if (g.grace) v.grace = g.grace === '{/' ? 'acciaccatura' : 'appoggiatura';
            else if (g.ungrace) v.grace = null;
            else if (g.broken) { const e = v.bar.events[v.bar.events.length - 1]; if (e && e.pendingLength) v.broken = { event: e, times: g.broken.length, dir: g.broken[0] }; }
            else if (g.chord) {
                const notes = [];
                let inner = null;
                for (const n of g.chord.matchAll(/(\^\^|\^|__|_|=)?([A-Ga-g])([',]*)(\d*\/*\d*)(-?)/g)) {
                    const p = pitch(v, n[1], n[2], n[3]);
                    if (n[5] || g.ctie) p.tie = true;
                    if (inner === null) inner = readLength(n[4]);
                    notes.push(p);
                }
                addSound(v, notes, readLength(g.clen).mul(inner || new Fraction(1, 1)));
            } else if (g.note) {
                const p = pitch(v, g.acc, g.note, g.oct);
                if (g.tie) p.tie = true;
                addSound(v, [p], readLength(g.len));
            } else if (g.rest) {
                if (g.rest === 'Z' || g.rest === 'X') {
                    const count = Number(g.rlen) || 1;
                    for (let i = 0; i < count; i++) { v.bar.rests = true; if (i < count - 1) closeBar(v, '|'); }
                } else addSound(v, [], readLength(g.rlen), g.rest === 'x' ? { hidden: true } : null);
            }
            MUSIC.lastIndex = next;
        }
    }
    function words(v, body) {
        v.verses++;
        const notes = v.sung.slice(v.sungFrom);
        let i = 0, before = null;
        const bars = body.replace(/\\-/g, '\u2011');
        for (const s of bars.match(/[^\s\-_*|]+-?|[-_*|]/g) || []) {
            if (s === '|') continue;
            if (s === '-' || s === '_') { i++; if (before && s === '_') before.extend = true; continue; }
            if (s === '*') { i++; before = null; continue; }
            const e = notes[i++];
            if (!e) break;
            const hyphen = s.endsWith('-');
            before = { verse: v.verses, text: (hyphen ? s.slice(0, -1) : s).replace(/~/g, ' ').replace(/\u2011/g, '-'), hyphen };
            (e.more.lyrics || (e.more.lyrics = [])).push(before);
        }
    }

    for (const raw of text.split('\n')) {
        lineNumber++;
        const line = raw.replace(/(^|[^\\])%.*$/, '$1');
        if (!line.trim()) continue;
        const f = /^([A-Za-z+]):\s*(.*?)\s*$/.exec(line);
        if (f && f[1] === 'w') { if (voice) words(voice, f[2]); continue; }
        if (f && !(inBody && /^\|/.test(f[2]))) { field(f[1], f[2]); continue; }
        if (!inBody) continue;
        if (!voice) voice = voices.values().next().value || voiceOf('1');
        voice.sungFrom = voice.sung.length;
        voice.verses = 0;
        music(voice, line);
    }

    // Voices into parts, and what the bars of the first say into the score.
    const list = [...voices.values()].filter((v) => { if (used(v) || v.bar.rests) closeBar(v, '|'); return v.bars.length; });
    if (!list.length) throw new SyntaxError('bro.score: the ABC tune has no notes');
    score._first = { time: head.time, key: head.key };
    const count = Math.max(...list.map((v) => v.bars.length));
    for (const v of list) score.addPart({ name: v.name || (list.length > 1 ? `Voice ${v.id}` : 'Melody'), instrument: K.instrumentNamed(v.name) ? undefined : 'violin', clefs: [v.clef || head.clef || 'treble'], transpose: null });
    score.addBars(count);
    for (let b = 0; b < count; b++) {
        const from = list.map((v) => v.bars[b]).filter(Boolean);
        const pick = (k) => { const x = from.find((f) => f[k]); return x && x[k]; };
        if (pick('time')) score.setTime(b, pick('time'));
        if (pick('key')) score.setKey(b, pick('key'));
        const bar = score.bars[b];
        const long = from.reduce((a, f) => f.rests ? bar.length : f.at.cmp(a) > 0 ? f.at : a, ZERO);
        // A pickup, or what is left at a repeat: the bar is as long as its notes.
        if (long.n && !long.eq(bar.length)) bar.length = long;
        const t = pick('tempo');
        if (t) score.setTempo(b, t, t.at);
        bar.repeatStart = !!pick('start');
        bar.repeatEnd = pick('end') || 0;
        bar.ending = pick('ending') || null;
        bar.barline = pick('line') || '';
        for (const f of from) for (const s of f.signs) if (!bar.marks.some((m) => m.kind === s.kind)) bar.marks.push(s);
    }
    if (head.tempo) score.setTempo(0, head.tempo);
    list.forEach((v, p) => {
        const part = score.parts[p];
        for (let b = 0; b < count; b++) {
            const from = v.bars[b], to = part.bars[b], bar = score.bars[b];
            if (!from) { K.fillBar(to.voices[0], bar); continue; }
            to.chords = from.chords;
            to.marks = from.marks;
            let at = ZERO;
            for (const e of from.events) {
                if (!e.pendingLength) { to.voices[0].push(e); continue; }
                const made = writtenEvents(e, at, bar.time);
                for (const x of made) at = at.add(x.length);
                to.voices[0].push(...made);
            }
            K.fillBar(to.voices[0], bar);
        }
    });
    const end = { bar: count - 1, at: score.bars[count - 1].length };
    for (const p of score.parts) for (const b of p.bars) for (const m of b.marks) if (m.kind === 'wedge' && !m.end) m.end = end;
    return score.retime();
}

function writtenEvents(e, at, time) {
    const w = writtenAs(e.pendingLength);
    if (w) return [makeEvent(e.notes, w.base, w.dots, Object.assign({ tuplet: e.tuplet }, e.more))];
    if (!e.tuplet) return eventsOf(e.notes, at, e.pendingLength, time, e.more);
    const out = [];
    const pieces = K.splitLength(ZERO, e.pendingLength, time);
    pieces.forEach((s, i) => out.push(makeEvent(e.notes.map((n) => Object.assign({}, n, { tie: i < pieces.length - 1 || n.tie })), s.base, s.dots,
        Object.assign({ tuplet: { n: e.tuplet.n, of: e.tuplet.of, start: e.tuplet.start && !i, stop: e.tuplet.stop && i === pieces.length - 1 } }, i ? {} : e.more))));
    return out;
}

// ---- out ------------------------------------------------------------------------------

function writeABC(score, options) {
    const o = options || {};
    const out = [`X:${o.number || 1}`, `T:${score.title || 'Untitled'}`];
    if (score.subtitle) out.push(`T:${score.subtitle}`);
    if (score.composer) out.push(`C:${score.composer}`);
    const b0 = score.bars[0];
    if (!b0) return `${out.join('\n')}\nK:C\n`;
    out.push(`M:${K.timeName(b0.time)}`, 'L:1/8');
    const tempoText = (t) => `${t.text ? `"${t.text}" ` : ''}${t.unit}=${t.bpm}`;
    if (b0.tempos[0]) out.push(`Q:${tempoText(b0.tempos[0])}`);
    const lines = [];
    score.parts.forEach((p, pi) => {
        const most = Math.max(...p.bars.map((b) => b.voices.length));
        for (let v = 0; v < most; v++) {
            if (v && !p.bars.some((b) => b.voices[v] && b.voices[v].some((e) => e.notes.length))) continue;
            const staff = Math.min(Math.floor(v / 4), p.staves - 1);
            lines.push({ p, pi, v, staff, id: lines.length + 1 });
        }
    });
    const clefText = (c) => ({ treble8: 'treble-8', treble8va: 'treble+8', percussion: 'perc' }[c] || c);
    const alone = lines.length === 1;
    if (!alone) for (const l of lines) out.push(`V:${l.id} name="${l.p.name}" clef=${clefText(l.p.clefs[l.staff])}`);
    out.push(`K:${keyText(b0.key)}${alone ? ` clef=${clefText(lines[0].p.clefs[0])}` : ''}`);
    for (const l of lines) {
        if (!alone) out.push(`V:${l.id}`);
        let line = '', words = [], bars = 0, any = false;
        const flush = () => {
            if (!line) return;
            out.push(line.trimEnd());
            if (any) for (const w of words) out.push(`w: ${w.join(' ')}`);
            line = ''; words = []; words.sung = 0; bars = 0; any = false;
        };
        words.sung = 0;
        score.bars.forEach((bar, b) => {
            const before = score.bars[b - 1];
            if (before && !K.sameTime(before.time, bar.time)) line += `[M:${K.timeName(bar.time)}] `;
            if (before && !K.sameKey(before.key, bar.key)) line += `[K:${keyText(bar.key)}] `;
            if (l === lines[0]) for (const t of bar.tempos) if (b || t.at.n) line += `[Q:${tempoText(t)}] `;
            if (bar.repeatStart) line += '|: ';
            if (bar.ending) line += `[${bar.ending.join(',')} `;
            if (l === lines[0]) for (const m of bar.marks) if (SIGNS.has(m.kind)) line += `!${{ dc: 'D.C.', ds: 'D.S.', tocoda: 'dacoda' }[m.kind] || m.kind}!`;
            const voice = l.p.bars[b].voices[l.v] || [];
            line += voice.length ? barText(score, l, b, voice, words, () => { any = true; }) : `x${lengthText(bar.length)} `;
            line += bar.repeatEnd ? ':| ' : bar.barline === 'double' ? '|| ' : bar.barline === 'final' || b === score.bars.length - 1 ? '|] ' : '| ';
            if (++bars === 4) flush();
        });
        flush();
    }
    return `${out.join('\n')}\n`;
}
function keyText(key) {
    const t = K.tonicOf(key);
    return t.step + K.accidentalText(t.alter) + (key.mode === 'major' ? '' : key.mode === 'minor' ? 'm' : key.mode.slice(0, 3));
}
function lengthText(length) {
    const f = length.mul(new Fraction(8, 1));
    return f.d === 1 ? (f.n === 1 ? '' : String(f.n)) : f.n === 1 ? `/${f.d}` : `${f.n}/${f.d}`;
}
const TOUCH_TEXT = { staccato: '.', accent: '!accent!', tenuto: '!tenuto!', marcato: '!marcato!', staccatissimo: '!wedge!' };

function barText(score, l, b, voice, words, sings) {
    const key = score.bars[b].key, part = l.p.bars[b], acc = {};
    let out = '', at = ZERO, grace = false;
    const chords = l.staff === 0 && l.v === 0 ? part.chords.slice() : [], marks = l.v % 4 === 0 ? part.marks.filter((m) => m.kind === 'dynamic' && (m.staff || 0) === l.staff) : [];
    const pitchText = (n) => {
        const id = n.step + n.octave, now = acc[id] !== undefined ? acc[id] : K.keyAlter(key.fifths, n.step) + 0;
        let s = '';
        if (now !== n.alter || n.showAccidental) { s = n.alter === 0 ? '=' : n.alter > 0 ? '^'.repeat(n.alter) : '_'.repeat(-n.alter); acc[id] = n.alter; }
        s += n.octave >= 5 ? n.step.toLowerCase() + "'".repeat(n.octave - 5) : n.step + ','.repeat(4 - n.octave);
        return s;
    };
    for (const e of voice) {
        if (e.grace) { if (!grace) out += e.grace === 'acciaccatura' ? '{/' : '{'; grace = true; } else if (grace) { out += '}'; grace = false; }
        while (!e.grace && chords.length && chords[0].at.cmp(at) <= 0) out += `"${chords.shift().text}"`;
        while (!e.grace && marks.length && marks[0].at.cmp(at) <= 0) out += `!${marks.shift().value}!`;
        if (e.tuplet && e.tuplet.start) {
            const from = voice.indexOf(e);
            let count = 0;
            for (let i = from; i < voice.length; i++) { count++; if (voice[i].tuplet && voice[i].tuplet.stop) break; }
            out += `(${e.tuplet.n}:${e.tuplet.of}:${count}`;
        }
        out += '('.repeat((e.slurStart || []).length);
        for (const a of e.articulations || []) out += TOUCH_TEXT[a] || '';
        for (const x of e.ornaments || []) out += x === 'prall' ? '!uppermordent!' : x === 'harmonic' ? '!open!' : DECORATIONS[x] ? `!${x}!` : '';
        if (e.fermata) out += '!fermata!';
        if (e.arpeggio) out += '!arpeggio!';
        const written = lengthText(K.lengthOf(e.base, e.dots)), length = e.wholeBar ? lengthText(e.length) : written;
        if (!e.notes.length) out += (e.hidden ? 'x' : 'z') + length;
        else if (e.notes.length === 1) out += pitchText(e.notes[0]) + (e.grace ? '' : length) + (e.notes[0].tie ? '-' : '');
        else out += `[${e.notes.map((n) => pitchText(n) + (n.tie ? '-' : '')).join('')}]${e.grace ? '' : length}`;
        out += ')'.repeat((e.slurEnd || []).length);
        if (!e.grace) {
            out += ' ';
            at = at.add(e.length);
            if (e.notes.length) {
                const n = Math.max(words.length, ...(e.lyrics || []).map((x) => x.verse));
                for (let i = 0; i < n; i++) {
                    if (!words[i]) words[i] = new Array(words.sung).fill('*');
                    const x = (e.lyrics || []).find((y) => y.verse === i + 1);
                    if (x) sings();
                    words[i].push(x ? x.text.replace(/-/g, '\\-').replace(/ /g, '~') + (x.hyphen ? '-' : '') : '*');
                }
                words.sung++;
            }
        }
    }
    return out;
}

Object.assign(K, { readABC, writeABC });
})();
