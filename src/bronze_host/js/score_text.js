// bro.score's short text form: what an agent types. Read into a Score with
// errors that say the line and the bar, and written back from one.
//
//   @title Little Waltz
//   @time 3/4
//   @key G
//   @tempo 132 Allegretto
//   @part Violin
//   !mf (G4:4 A4:8 B4) | D5:2.* |]
//   lyrics: Sing a- lone __
//
// docs/score-api.js has the whole of it.
(function () {
'use strict';
const K = globalThis.__bro_score;
const { Fraction, ZERO, lengthOf, parsePitch, parseKey, parseTime, makeEvent, midiOf } = K;

const ARTICULATIONS = { '*': 'staccato', '>': 'accent', '^': 'marcato', _: 'tenuto', "'": 'staccatissimo' };
const ORNAMENTS = new Set(['trill', 'mordent', 'prall', 'turn', 'invertedturn', 'tremolo1', 'tremolo2', 'tremolo3', 'arpeggio', 'fermata', 'upbow', 'downbow', 'harmonic', 'pizz', 'arco', 'gliss', 'breath']);
const DYNAMICS = ['pppp', 'ppp', 'pp', 'p', 'mp', 'mf', 'f', 'ff', 'fff', 'ffff', 'fp', 'sf', 'sfz', 'sffz', 'fz', 'rf', 'rfz', 'n'];

class ScoreSyntaxError extends SyntaxError {
    constructor(message, line, bar) {
        super(`bro.score: line ${line}${bar ? `, bar ${bar}` : ''}: ${message}`);
        this.name = 'ScoreSyntaxError';
        this.line = line;
        this.bar = bar;
    }
}

/** 'name words key=value key="a b"' */
function options(text) {
    const opts = {};
    const rest = text.replace(/(\w+)=("([^"]*)"|\S+)/g, (_, k, v, q) => { opts[k] = q !== undefined ? q : v; return ''; }).trim();
    return { rest, opts };
}

const TOKEN = new RegExp([
    '\\s+',
    '(?<bar>\\|\\]|\\|\\||:\\|:|:\\|(?:x\\d+)?|\\|:|\\|)(?<ending>\\d(?:,\\d)*(?=[\\s]))?',
    '\\{(?<inline>[^}]*)\\}',
    '"(?<chord>[^"]*)"',
    '!(?<mark>[a-z]+|<|>|\\|)',
    '(?<tuplet>\\d+(?:/\\d+)?)\\{',
    '(?<grace>g|G)\\{',
    '(?<close>\\})',
    '(?<slur>\\()',
    '(?<note>(?:\\[[^\\]]*\\]|[A-G](?:##|#|x|bbb|bb|b|n)?-?\\d+!?|[rsRX](?![a-z])))(?::(?<value>breve|\\d+)(?<dots>\\.*)|(?<alone>\\.+))?(?<after>(?:~|\\)|\\*|>|\\^|_|\'|@[a-z]+\\d?|\\$\\d|/\\d)*)',
    '(?<percent>%)',
].map((s) => `(?:${s})`).join('|'), 'y');

const TUPLET_OF = { 2: 3, 3: 2, 4: 3, 5: 4, 6: 4, 7: 4, 9: 8, 10: 8, 11: 8, 12: 8, 13: 8 };

function readText(text) {
    const score = new K.Score();
    const lines = String(text).split(/\r?\n/);
    let part = null, first = true;
    const voices = new Map();      // 'part/staff.voice' -> where that voice is
    let current = null, lyricsFrom = null;

    const fail = (line, message, bar) => { throw new ScoreSyntaxError(message, line, bar); };
    const needBar = (i) => { while (score.bars.length <= i) score.addBars(1); };

    function voiceNamed(key, line) {
        if (!part) part = score.addPart({ name: 'Piano', instrument: 'piano', clefs: ['treble'] });
        const m = /^(?:(\d+)\.)?(\d+)$/.exec(key);
        const staff = m[1] ? Number(m[1]) - 1 : null, number = Number(m[2]);
        // '2:' names a staff when the part has several, a voice when it has one.
        const s = staff !== null ? staff : part.staves > 1 ? number - 1 : 0;
        const v = staff !== null ? number - 1 : part.staves > 1 ? 0 : number - 1;
        if (s < 0 || s >= part.staves) fail(line, `the part ${part.name} has ${part.staves} staves`);
        if (v < 0 || v > 3) fail(line, 'a staff has voices 1 to 4');
        const id = `${score.parts.indexOf(part)}/${s}.${v}`;
        let c = voices.get(id);
        if (!c) {
            c = { part, staff: s, voice: s * 4 + v, bar: 0, at: ZERO, base: 4, dots: 0, tuplets: [], grace: null, slurs: [], events: [], mark: 0, wedge: null, pending: [], open: false };
            voices.set(id, c);
        }
        return c;
    }
    const into = (c) => {
        needBar(c.bar);
        const bar = c.part.bars[c.bar];
        while (bar.voices.length <= c.voice) bar.voices.push([]);
        return bar.voices[c.voice];
    };

    function endBar(c, line, last) {
        const bar = score.bars[c.bar];
        const total = c.at;
        if (total.n === 0) return;
        const diff = total.cmp(bar.length);
        if (diff === 0) return;
        const full = K.beatsOf(bar.time).length;
        if (diff > 0) fail(line, `${total} in a bar of ${bar.length}: ${total.sub(bar.length)} too long`, c.bar + 1);
        // The first bar may be an upbeat, and the last what is left of one.
        if ((c.bar === 0 || last) && bar.length.eq(full)) {
            const others = score.parts.some((p) => p.bars[c.bar].voices.some((v, i) => v.length && !(p === c.part && i === c.voice)));
            if (!others) { bar.length = total; return; }
        }
        fail(line, `${total} in a bar of ${bar.length}: ${bar.length.sub(total)} too short`, c.bar + 1);
    }

    function inline(c, body, line) {
        const m = /^\s*(\w+)\s*(.*?)\s*$/.exec(body);
        if (!m) fail(line, `'{${body}}' says nothing`);
        needBar(c.bar);
        const at = c.at, bar = c.part.bars[c.bar], rest = m[2].replace(/^"(.*)"$/, '$1');
        const start = () => { if (at.n) fail(line, `{${m[1]}} belongs at the start of a bar`, c.bar + 1); };
        switch (m[1]) {
            case 'key': start(); score.setKey(c.bar, parseKey(rest)); break;
            case 'time': start(); score.setTime(c.bar, parseTime(rest)); break;
            case 'tempo': score.setTempo(c.bar, readTempo(rest, line), at); break;
            case 'clef':
                if (!K.CLEFS[rest]) fail(line, `there is no clef '${rest}'`, c.bar + 1);
                bar.clefs.push({ at, staff: c.staff, clef: rest });
                break;
            case 'words': bar.marks.push({ at, staff: c.staff, kind: 'words', text: rest }); break;
            case 'pedal':
                if (rest === 'up') { const p = c.pedal; if (!p) fail(line, 'no pedal is down', c.bar + 1); p.end = { bar: c.bar, at }; c.pedal = null; }
                else { if (c.pedal) c.pedal.end = { bar: c.bar, at }; c.pedal = { at, staff: c.staff, kind: 'pedal', end: null }; bar.marks.push(c.pedal); }
                break;
            case '8va': case '8vb': case '15ma':
                if (rest === 'end') { if (!c.octave) fail(line, `no ${m[1]} is open`, c.bar + 1); c.octave.end = { bar: c.bar, at }; c.octave = null; }
                else { c.octave = { at, staff: c.staff, kind: 'octave', shift: m[1] === '8vb' ? -1 : m[1] === '15ma' ? 2 : 1, end: null }; bar.marks.push(c.octave); }
                break;
            case 'segno': case 'coda': case 'fine': case 'tocoda': case 'dc': case 'ds':
                score.bars[c.bar].marks.push({ at, kind: m[1], text: rest }); break;
            case 'rehearsal': score.bars[c.bar].marks.push({ at, kind: 'rehearsal', text: rest }); break;
            case 'break': score.bars[c.bar].break = rest === 'page' ? 'page' : 'system'; break;
            case 'swing': score.swing = rest === 'off' ? 0 : Number(rest) || 0.66; break;
            default: fail(line, `there is no '{${m[1]}}': key, time, tempo, clef, words, pedal, 8va, 8vb, 15ma, segno, coda, tocoda, fine, dc, ds, rehearsal, break, swing`, c.bar + 1);
        }
    }

    function readTempo(rest, line) {
        // '96', '3/8=60 Andante', '96 Andante'
        const m = /^(?:(\d+\/\d+)\s*=\s*)?(\d+(?:\.\d+)?)\s*(.*)$/.exec(rest);
        if (!m) return fail(line, `'${rest}' is not a tempo like '96 Andante' or '3/8=60'`);
        return { bpm: Number(m[2]), unit: m[1] || '1/4', text: m[3].replace(/^"(.*)"$/, '$1') };
    }

    function finishBar(c, sign, ending, line) {
        // A barline at the very start of a line opens the bar rather than closing one.
        const opens = c.at.n === 0 && !c.open;
        if (!opens) {
            endBar(c, line, sign === '|]');
            const bar = score.bars[c.bar];
            if (sign === '||') bar.barline = 'double';
            if (sign === '|]') bar.barline = 'final';
            const m = /^:\|(?:x(\d+))?/.exec(sign);
            if (m) bar.repeatEnd = Number(m[1] || 2);
            c.bar++;
            c.at = ZERO;
            c.open = false;
        }
        if (sign === '|:' || sign === ':|:') { needBar(c.bar); score.bars[c.bar].repeatStart = true; }
        if (ending) { needBar(c.bar); score.bars[c.bar].ending = ending.split(',').map(Number); }
    }

    function addNote(c, g, line) {
        const bar = c.bar + 1;
        let base = c.base, dots = c.dots;
        if (g.value) { base = g.value === 'breve' ? 0.5 : Number(g.value); dots = g.dots.length; }
        else if (g.alone) dots = g.alone.length;
        if (base !== 0.5 && (!Number.isInteger(Math.log2(base)) || base > 256)) fail(line, `':${g.value}' is not a value: 1, 2, 4, 8, 16, 32, 64`, bar);
        if (dots > 3) fail(line, 'three dots at most', bar);
        if (!c.grace) { c.base = base; c.dots = dots; }

        let names = [];
        const wholeBar = g.note === 'R' || g.note === 'X';
        if (g.note[0] === '[') names = g.note.slice(1, -1).trim().split(/[\s,]+/).filter(Boolean);
        else if (!/^[rsRX]$/.test(g.note)) names = [g.note];
        const notes = names.map((n) => {
            let p;
            const tie = /~$/.test(n), force = /!~?$/.test(n);
            try { p = parsePitch(n.replace(/[!~]+$/, '')); } catch (e) { return fail(line, `'${n}' is not a pitch`, bar); }
            return Object.assign(p, { tie }, force ? { showAccidental: true } : null);
        });
        const t = c.tuplets[c.tuplets.length - 1];
        needBar(c.bar);
        const more = { staff: c.staff };
        if (wholeBar) { more.length = score.bars[c.bar].length; more.wholeBar = true; base = 1; dots = 0; }
        if (g.note === 's' || g.note === 'X') more.hidden = true;
        if (t) {
            let ratio = new Fraction(1, 1);
            for (const x of c.tuplets) ratio = ratio.mul(new Fraction(x.of, x.n));
            more.tuplet = { n: t.n, of: t.of };
            more.length = lengthOf(base, dots).mul(ratio);
            if (!t.count++) more.tuplet.start = true;
        }
        if (c.grace) { more.grace = c.grace.slash ? 'acciaccatura' : 'appoggiatura'; more.length = lengthOf(base, dots); }
        const e = makeEvent(notes, base, dots, more);
        for (const id of c.pending) e.slurStart = (e.slurStart || []).concat(id);
        c.pending = [];

        const after = g.after || '';
        for (const m of after.matchAll(/~|\)|\*|>|\^|_|'|@([a-z]+\d?)|\$(\d)|\/(\d)/g)) {
            const s = m[0];
            if (s === '~') { if (!notes.length) fail(line, 'a rest has no tie', bar); for (const n of e.notes) n.tie = true; }
            else if (s === ')') {
                if (!c.slurs.length) fail(line, "')' closes no slur", bar);
                e.slurEnd = (e.slurEnd || []).concat(c.slurs.pop());
            } else if (ARTICULATIONS[s]) (e.articulations || (e.articulations = [])).push(ARTICULATIONS[s]);
            else if (m[1]) {
                if (!ORNAMENTS.has(m[1])) fail(line, `there is no '@${m[1]}': ${[...ORNAMENTS].join(', ')}`, bar);
                if (m[1] === 'fermata') e.fermata = true;
                else if (m[1] === 'arpeggio') e.arpeggio = true;
                else if (/^tremolo/.test(m[1])) e.tremolo = Number(m[1].slice(7));
                else if (m[1] === 'staccato') e.articulations = ['staccato'];
                else (e.ornaments || (e.ornaments = [])).push(m[1]);
            } else if (m[2]) e.fingering = (e.fingering || []).concat(Number(m[2]));
            else if (m[3]) e.tremolo = Number(m[3]);
        }
        into(c).push(e);
        c.events.push(e);
        c.open = true;
        if (t) t.last = e;
        if (!c.grace) c.at = c.at.add(e.length);
    }

    function music(c, body, line) {
        TOKEN.lastIndex = 0;
        while (TOKEN.lastIndex < body.length) {
            const from = TOKEN.lastIndex;
            const m = TOKEN.exec(body);
            if (!m || m[0] === '') { TOKEN.lastIndex = 0; fail(line, `'${body.slice(from, from + 12).trim()}' is not understood (column ${from + 1})`, c.bar + 1); }
            const next = TOKEN.lastIndex, g = m.groups;
            if (g.bar) finishBar(c, g.bar, g.ending, line);
            else if (g.inline !== undefined) inline(c, g.inline, line);
            else if (g.chord !== undefined) {
                needBar(c.bar);
                c.part.bars[c.bar].chords.push(Object.assign({ at: c.at }, K.parseChord(g.chord)));
            } else if (g.mark) mark(c, g.mark, line);
            else if (g.tuplet) {
                const [n, of] = g.tuplet.split('/').map(Number);
                if (!of && !TUPLET_OF[n]) fail(line, `say how many ${n} are in the time of: ${n}/8{`, c.bar + 1);
                c.tuplets.push({ n, of: of || TUPLET_OF[n], count: 0, last: null });
            } else if (g.grace) c.grace = { slash: g.grace === 'g', base: c.base, dots: c.dots };
            else if (g.close) {
                if (c.grace) c.grace = null;
                else if (c.tuplets.length) { const t = c.tuplets.pop(); if (t.last) t.last.tuplet.stop = true; }
                else fail(line, "'}' closes nothing", c.bar + 1);
            } else if (g.slur) { const id = ++c.mark; c.slurs.push(id); c.pending.push(id); }
            else if (g.note) addNote(c, g, line);
            else if (g.percent) {
                const from = c.part.bars[c.bar - 1] && c.part.bars[c.bar - 1].voices[c.voice];
                if (!from || !from.length || c.at.n) fail(line, "'%' repeats the bar before, and stands alone in its bar", c.bar + 1);
                for (const e of from) {
                    const copy = Object.assign({}, e, { notes: e.notes.map((n) => Object.assign({}, n)) });
                    delete copy.slurStart; delete copy.slurEnd; delete copy.lyrics;
                    into(c).push(copy);
                    c.events.push(copy);
                    if (!copy.grace) c.at = c.at.add(copy.length);
                }
                c.open = true;
            }
            TOKEN.lastIndex = next;
        }
    }

    function mark(c, m, line) {
        needBar(c.bar);
        const bar = c.part.bars[c.bar];
        const close = () => { if (c.wedge) { c.wedge.end = { bar: c.bar, at: c.at }; c.wedge = null; } };
        if (m === '<' || m === '>') {
            close();
            c.wedge = { at: c.at, staff: c.staff, kind: 'wedge', type: m === '<' ? 'crescendo' : 'diminuendo', end: null };
            bar.marks.push(c.wedge);
        } else if (m === '|') { if (!c.wedge) fail(line, "'!|' ends no hairpin", c.bar + 1); close(); }
        else if (DYNAMICS.includes(m)) { close(); bar.marks.push({ at: c.at, staff: c.staff, kind: 'dynamic', value: m }); }
        else fail(line, `there is no dynamic '!${m}'`, c.bar + 1);
    }

    function lyrics(c, body, line) {
        if (!c) fail(line, 'lyrics come after the notes they are sung to');
        const verse = c.verses = (c.verses || 0) + 1;
        const events = c.events.slice(c.lyricFrom || 0).filter((e) => e.notes.length && !e.grace);
        const syllables = body.trim().split(/\s+/).filter(Boolean);
        let i = 0, before = null, tied = false;
        for (const s of syllables) {
            // A tied note is one with the note before it.
            while (i < events.length && tied && (tied = events[i].notes.some((n) => n.tie), true)) i++;
            if (i >= events.length) fail(line, `more syllables than notes, from '${s}'`);
            const e = events[i++];
            tied = e.notes.some((n) => n.tie);
            if (s === '_' || s === '__') { if (before) before.extend = true; continue; }
            if (s === '.') { before = null; continue; }
            const hyphen = s.length > 1 && s.endsWith('-');
            before = { verse, text: (hyphen ? s.slice(0, -1) : s).replace(/~/g, ' '), hyphen };
            (e.lyrics || (e.lyrics = [])).push(before);
        }
    }

    lines.forEach((raw, index) => {
        const line = index + 1;
        // A comment is a '//' that starts a word.
        const t = raw.replace(/(^|\s)\/\/.*$/, '').trim();
        if (!t) return;
        const header = /^@(\w+)\s*(.*)$/.exec(t);
        if (header) {
            const rest = header[2];
            switch (header[1]) {
                case 'title': case 'subtitle': case 'composer': case 'lyricist': case 'rights': score[header[1]] = rest; return;
                case 'time': if (score.bars.length) score.setTime(0, rest); else score._first.time = parseTime(rest); return;
                case 'key': if (score.bars.length) score.setKey(0, rest); else score._first.key = parseKey(rest); return;
                case 'tempo': needBar(0); score.setTempo(0, readTempo(rest, line)); return;
                case 'swing': score.swing = Number(rest) || 0.66; return;
                case 'part': {
                    const { rest: name, opts } = options(rest);
                    const o = { name };
                    for (const k of Object.keys(opts)) {
                        if (k === 'instrument' || k === 'abbreviation') o[k] = opts[k];
                        else if (k === 'program') o.program = Number(opts[k]);
                        else if (k === 'volume' || k === 'pan') o[k] = Number(opts[k]);
                        else if (k === 'clef' || k === 'clefs') o.clefs = opts[k].split(/[,\s]+/);
                        else if (k === 'staves') o.clefs = Number(opts[k]) > 1 ? ['treble', 'bass', 'bass'].slice(0, Number(opts[k])) : ['treble'];
                        else fail(line, `a part has no '${k}': instrument, abbreviation, program, clefs, staves, volume, pan`);
                    }
                    if (o.instrument && !K.instrumentNamed(o.instrument)) fail(line, `there is no instrument '${o.instrument}'`);
                    part = score.addPart(o);
                    current = null;
                    return;
                }
                default: fail(line, `there is no '@${header[1]}': title, subtitle, composer, lyricist, rights, time, key, tempo, swing, part`);
            }
        }
        const words = /^(?:lyrics|w):\s*(.*)$/.exec(t);
        if (words) return lyrics(lyricsFrom, words[1], line);
        const named = /^((?:\d+\.)?\d+):\s+(.*)$/.exec(t + ' ');
        const c = named ? voiceNamed(named[1], line) : current && current.part === part ? current : voiceNamed(part && part.staves > 1 ? '1.1' : '1', line);
        current = c;
        if (lyricsFrom !== c || c.verses) { c.lyricFrom = c.events.length; c.verses = 0; }
        lyricsFrom = c;
        c.line = line;
        music(c, named ? named[2] : t, line);
        first = false;
    });
    if (first && !score.parts.length) throw new ScoreSyntaxError('there is no music', lines.length);

    for (const c of voices.values()) {
        if (c.at.n) endBar(c, c.line, true);
        if (c.grace || c.tuplets.length) fail(c.line, "a '{' is not closed", c.bar + 1);
        if (c.slurs.length) fail(c.line, "a slur '(' is not closed", c.bar + 1);
        const over = { bar: c.bar, at: c.at };
        for (const x of [c.wedge, c.pedal, c.octave]) if (x && !x.end) x.end = over;
    }
    // Bars nobody wrote in rest, and an end past the last bar is its end.
    score.retime();
    for (const p of score.parts) p.bars.forEach((b, i) => {
        for (const m of b.marks) if (m.end && m.end.bar >= score.bars.length) m.end = { bar: score.bars.length - 1, at: score.bars[score.bars.length - 1].length };
        for (let s = 0; s < p.staves; s++) {
            while (b.voices.length <= s * 4) b.voices.push([]);
            const voice = b.voices[s * 4];
            if (!voice.length) { K.fillBar(voice, score.bars[i]); voice[0].staff = s; }
        }
    });
    return score;
}

// ---- and back ---------------------------------------------------------------------

function writeText(score) {
    const out = [];
    for (const k of ['title', 'subtitle', 'composer', 'lyricist', 'rights']) if (score[k]) out.push(`@${k} ${score[k]}`);
    const b0 = score.bars[0];
    if (!b0) return out.join('\n') + '\n';
    out.push(`@time ${K.timeName(b0.time)}`, `@key ${K.keyName(b0.key)}`);
    if (score.swing) out.push(`@swing ${score.swing}`);
    const tempoText = (t) => `${t.unit.eq(new Fraction(1, 4)) ? '' : `${t.unit}=`}${t.bpm}${t.text ? ` ${t.text}` : ''}`;
    const t0 = b0.tempos.find((t) => t.at.n === 0);
    if (t0) out.push(`@tempo ${tempoText(t0)}`);

    score.parts.forEach((p, pi) => {
        const base = K.instrumentNamed(p.name);
        out.push('', `@part ${p.name}${base && base.name === p.instrument ? '' : ` instrument="${p.instrument}"`} clefs=${p.clefs.join(',')}${p.volume !== 1 ? ` volume=${p.volume}` : ''}${p.pan !== null && p.pan !== undefined ? ` pan=${p.pan}` : ''}`);
        let count = 0;
        for (const b of p.bars) count = Math.max(count, b.voices.length);
        let firstVoice = true;
        for (let v = 0; v < count; v++) {
            if (v && !p.bars.some((b) => b.voices[v] && b.voices[v].some((e) => e.notes.length || !e.wholeBar))) continue;
            const staff = Math.min(Math.floor(v / 4), p.staves - 1);
            const sung = p.bars.some((b) => b.voices[v] && b.voices[v].some((e) => e.lyrics));
            const label = p.staves > 1 ? `${staff + 1}.${(v % 4) + 1}: ` : `${v + 1}: `;
            const alone = firstVoice || p.bars.every((b) => b.voices.every((x, i) => i >= v || !x.length || Math.floor(i / 4) !== staff));
            const state = { base: 4, dots: 0 };
            const verses = [];
            let line = label, bars = 0;
            const flush = () => {
                if (line.trim() === label.trim()) return;
                out.push(line.trimEnd());
                // A line without words says so, or the next line's would begin here.
                if (sung && !verses.length) out.push('lyrics:');
                for (const w of verses) out.push(`lyrics: ${w.join(' ')}`);
                verses.length = 0;
                verses.sung = 0;
                line = label;
                bars = 0;
            };
            p.bars.forEach((bar, bi) => {
                const sb = score.bars[bi], before = score.bars[bi - 1];
                if (sb.repeatStart) line += '|: ';
                if (sb.ending && firstVoice) line = `${line.replace(/\|\s*$/, '')}|${sb.ending.join(',')} `;
                if (firstVoice && pi === 0) {
                    if (before && !K.sameTime(before.time, sb.time)) line += `{time ${K.timeName(sb.time)}} `;
                    if (before && !K.sameKey(before.key, sb.key)) line += `{key ${K.keyName(sb.key)}} `;
                    for (const m of sb.marks) line += `{${m.kind}${m.text ? ` ${m.text}` : ''}} `;
                    if (sb.break) line += `{break ${sb.break}} `;
                }
                line += voiceText(score, p, pi, bi, v, staff, alone, firstVoice && pi === 0, state, verses);
                const end = sb.repeatEnd ? (sb.repeatEnd > 2 ? `:|x${sb.repeatEnd}` : ':|') : sb.barline === 'double' ? '||' : bi === score.bars.length - 1 || sb.barline === 'final' ? '|]' : '|';
                line += `${end} `;
                if (++bars === 4) flush();
            });
            flush();
            firstVoice = false;
        }
    });
    return out.join('\n') + '\n';
}

function voiceText(score, part, pi, bi, v, staff, marks, tempos, state, verses) {
    const bar = part.bars[bi], voice = bar.voices[v] || [];
    let out = '', at = ZERO, tupletOpen = false, graceOpen = false;
    const pendings = [];
    if (tempos) for (const t of score.bars[bi].tempos) if (bi || t.at.n) pendings.push([t.at, `{tempo ${t.unit.eq(new Fraction(1, 4)) ? '' : `${t.unit}=`}${t.bpm}${t.text ? ` ${t.text}` : ''}}`]);
    if (marks) {
        for (const c of bar.clefs) if (c.staff === staff) pendings.push([c.at, `{clef ${c.clef}}`]);
        for (const c of bar.chords) if (staff === 0) pendings.push([c.at, `"${c.text}"`]);
        // The ends that fall in this bar, then what begins in it.
        part.bars.forEach((other) => {
            for (const m of other.marks) if (m.end && m.end.bar === bi && (m.staff || 0) === staff) {
                const meets = bar.marks.some((x) => x !== m && x.at.eq(m.end.at) && (x.kind === 'dynamic' || x.kind === 'wedge') && (x.staff || 0) === staff);
                if (m.kind === 'wedge' && !meets) pendings.push([m.end.at, '!|']);
                if (m.kind === 'pedal') pendings.push([m.end.at, '{pedal up}']);
                if (m.kind === 'octave') pendings.push([m.end.at, `{${m.shift === -1 ? '8vb' : m.shift === 2 ? '15ma' : '8va'} end}`]);
            }
        });
        for (const m of bar.marks) {
            if ((m.staff || 0) !== staff) continue;
            pendings.push([m.at, m.kind === 'dynamic' ? `!${m.value}` : m.kind === 'wedge' ? (m.type === 'crescendo' ? '!<' : '!>') : m.kind === 'words' ? `{words ${m.text}}`
                : m.kind === 'pedal' ? '{pedal down}' : `{${m.shift === -1 ? '8vb' : m.shift === 2 ? '15ma' : '8va'}}`]);
        }
    }
    pendings.sort((a, b) => a[0].cmp(b[0]));
    const flush = (limit) => { while (pendings.length && (!limit || pendings[0][0].cmp(limit) <= 0)) out += `${pendings.shift()[1]} `; };

    for (const e of voice) {
        if (!e.grace) flush(at);
        if (e.grace && !graceOpen) { out += e.grace === 'acciaccatura' ? 'g{' : 'G{'; graceOpen = true; }
        if (!e.grace && graceOpen) { out = `${out.trimEnd()}} `; graceOpen = false; }
        if (e.tuplet && (e.tuplet.start || !tupletOpen)) {
            const [n, of] = [e.tuplet.n, e.tuplet.of];
            out += TUPLET_OF[n] === of ? `${n}{` : `${n}/${of}{`;
            tupletOpen = true;
        }
        for (let i = 0; i < (e.slurStart || []).length; i++) out += '(';
        const whole = e.wholeBar && !e.notes.length;
        const name = (n, inside) => K.pitchName(n) + (n.showAccidental ? '!' : '') + (inside && n.tie && !e.notes.every((m) => m.tie) ? '~' : '');
        out += !e.notes.length ? (whole ? (e.hidden ? 'X' : 'R') : e.hidden ? 's' : 'r') : e.notes.length === 1 ? name(e.notes[0]) : `[${e.notes.map((n) => name(n, true)).join(' ')}]`;
        if (!whole && (e.base !== state.base || e.dots !== state.dots)) {
            out += `:${e.base === 0.5 ? 'breve' : e.base}${'.'.repeat(e.dots)}`;
            if (!e.grace) { state.base = e.base; state.dots = e.dots; }
        }
        if (e.notes.length && e.notes.every((n) => n.tie)) out += '~';
        for (const a of e.articulations || []) out += Object.keys(ARTICULATIONS).find((k) => ARTICULATIONS[k] === a) || '';
        for (const o of e.ornaments || []) if (ORNAMENTS.has(o)) out += `@${o}`;
        if (e.tremolo) out += `/${e.tremolo}`;
        if (e.fermata) out += '@fermata';
        if (e.arpeggio) out += '@arpeggio';
        for (const f of e.fingering || []) out += `$${f}`;
        for (let i = 0; i < (e.slurEnd || []).length; i++) out += ')';
        if (e.tuplet && e.tuplet.stop) { out += '}'; tupletOpen = false; }
        out += ' ';
        if (e.notes.length && !e.grace && !(state.tied)) {
            const n = Math.max(verses.length, ...(e.lyrics || []).map((l) => l.verse));
            for (let i = 0; i < n; i++) {
                if (!verses[i]) verses[i] = new Array(verses.sung || 0).fill('.');
                const l = (e.lyrics || []).find((x) => x.verse === i + 1);
                verses[i].push(l ? l.text.replace(/ /g, '~') + (l.hyphen ? '-' : '') : '.');
            }
            verses.sung = (verses.sung || 0) + 1;
        }
        if (e.notes.length && !e.grace) state.tied = e.notes.some((n) => n.tie);
        if (!e.grace) at = at.add(e.length);
    }
    if (!voice.length) out += 'X ';
    if (graceOpen) out = `${out.trimEnd()}} `;
    if (tupletOpen) out = `${out.trimEnd()}} `;
    flush(null);
    return out;
}

Object.assign(K, { readText, writeText, ScoreSyntaxError, DYNAMICS });
})();
