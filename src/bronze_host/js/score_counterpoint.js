// bro.score's voices: checking how parts move against each other and saying
// where and why, what an instrument can play, turning a line about, and voicing
// a chord progression.
(function () {
'use strict';
const K = globalThis.__bro_score;
const { Fraction, ZERO, midiOf, diatonicOf, pitchName, pc, mod } = K;

/** The lines of a score, high to low: {name, part, voice, notes: [{midi, note, from, to, bar, at, event}]}. */
function linesOf(score, options) {
    const o = options || {}, lines = new Map();
    for (const x of score.events()) {
        const p = score.parts[x.part];
        if (p.percussion || x.event.grace || o.parts && !o.parts.includes(x.part) && !o.parts.includes(p.name)) continue;
        x.event.notes.forEach((n) => {
            // A chord in one voice is as many lines, counted from its top.
            const order = x.event.notes.filter((m) => midiOf(m) > midiOf(n)).length;
            const id = `${x.part}/${x.voice}/${order}`;
            let l = lines.get(id);
            if (!l) lines.set(id, l = { part: x.part, voice: x.voice, order, notes: [] });
            const from = x.time, to = x.time.add(x.event.length), last = l.notes[l.notes.length - 1];
            if (last && last.tie && last.midi === midiOf(n) && last.to.eq(from)) { last.to = to; last.tie = n.tie; return; }
            l.notes.push({ midi: midiOf(n), note: n, from, to, bar: x.bar, at: x.at, event: x.event, tie: n.tie });
        });
    }
    const out = [...lines.values()];
    const mean = (l) => l.notes.reduce((a, n) => a + n.midi, 0) / l.notes.length;
    out.forEach((l) => { l.height = mean(l); });
    out.sort((a, b) => b.height - a.height);
    out.forEach((l) => {
        const p = score.parts[l.part], alone = out.filter((m) => m.part === l.part).length === 1;
        l.name = alone ? p.name : `${p.name} ${out.filter((m) => m.part === l.part).indexOf(l) + 1}`;
    });
    return out;
}

const sounding = (line, t) => {
    let lo = 0, hi = line.notes.length - 1;
    while (lo <= hi) {
        const m = (lo + hi) >> 1, n = line.notes[m];
        if (n.to.cmp(t) <= 0) lo = m + 1; else if (n.from.cmp(t) > 0) hi = m - 1; else return n;
    }
    return null;
};
const perfect = (d) => { const s = mod(d, 12); return s === 0 ? (d === 0 ? 'unison' : 'octave') : s === 7 ? 'fifth' : null; };

/**
 * What is wrong with how the voices move. Every finding has rule, severity,
 * bar, at, voices and text (what, where and why). options.style: 'chorale' (four
 * voices of common practice), 'loose' (only what is heard as a fault), or
 * 'species' 1 to 5 against a cantus: {species, cantus: name or number}.
 */
function checkVoices(score, options) {
    const o = Object.assign({ style: 'chorale' }, options);
    const lines = linesOf(score, o), out = [];
    const barAt = (t) => { let i = 0; while (i < score.bars.length - 1 && score.bars[i + 1].start.cmp(t) <= 0) i++; return i; };
    const say = (rule, severity, t, voices, text, why) => {
        const bar = barAt(t), at = t.sub(score.bars[bar].start);
        const beat = at.div(new Fraction(1, score.bars[bar].time.unit)).valueOf() + 1;
        out.push({ rule, severity, bar, at, voices, text: `bar ${score.bars[bar].number}, beat ${Math.round(beat * 100) / 100}: ${text}`, why });
    };
    const loose = o.style === 'loose';
    const analysis = !loose && lines.length > 2 ? K.analyse(score, { key: o.key }) : null;
    const keyAt = (bar) => { let k = o.key ? K.parseKey(o.key) : score.bars[bar].key; if (analysis) for (const x of analysis.keys) if (x.bar <= bar) k = x.key; return k; };

    for (let i = 0; i < lines.length; i++) for (let j = i + 1; j < lines.length; j++) {
        const a = lines[i], b = lines[j];
        const times = [...a.notes, ...b.notes].map((n) => n.from).sort((x, y) => x.cmp(y)).filter((t, k, all) => !k || !t.eq(all[k - 1]));
        let before = null, hidden = 0;
        for (const t of times) {
            const x = sounding(a, t), y = sounding(b, t);
            if (!x || !y) { before = null; continue; }
            const d = x.midi - y.midi;
            const names = [a.name, b.name];
            if (before) {
                const ma = x.midi - before.x.midi, mb = y.midi - before.y.midi, was = before.x.midi - before.y.midi;
                const now = perfect(d), then = perfect(was);
                const lower = `${pitchName(before.y.note)}-${pitchName(y.note)}`, upper = `${pitchName(before.x.note)}-${pitchName(x.note)}`;
                if (now && then && now === then || now && then && now !== 'fifth' && then !== 'fifth') {
                    if (ma && mb && ma * mb > 0) say(`parallel-${now}s`, 'error', t, names, `parallel ${now}s between ${a.name} (${upper}) and ${b.name} (${lower})`, 'two voices a perfect interval apart that move together sound as one, and the texture loses a voice');
                    else if (ma && mb && !loose) say(`contrary-${now}s`, 'warning', t, names, `${now}s by contrary motion between ${a.name} (${upper}) and ${b.name} (${lower})`, 'the perfect interval is heard twice running even when the voices part');
                } else if (now && !loose && ma && mb && ma * mb > 0 && i === 0 && j === lines.length - 1 && Math.abs(ma) > 2) {
                    say(`hidden-${now}s`, 'warning', t, names, `the outer voices reach a ${now} in the same direction, ${a.name} by a leap (${upper} over ${lower})`, 'a leap into a perfect interval in similar motion draws the ear to it as a parallel would');
                }
                // Overlap: a voice goes past where its neighbour just was.
                if (!loose && j === i + 1 && !hidden && (y.midi > before.x.midi && mb || x.midi < before.y.midi && ma)) say('overlap', 'warning', t, names, `${y.midi > before.x.midi ? `${b.name} rises above the ${pitchName(before.x.note)} ${a.name} has just left` : `${a.name} falls below the ${pitchName(before.y.note)} ${b.name} has just left`}`, 'the ear follows the wrong voice');
            }
            if (d < 0 && j === i + 1) { if (!hidden++) say('crossing', loose ? 'warning' : 'error', t, names, `${b.name} (${pitchName(y.note)}) is above ${a.name} (${pitchName(x.note)})`, 'crossed voices are heard as the other way about'); } else hidden = 0;
            if (!loose && j === i + 1 && j < lines.length - 1 && d > 12 && (!before || before.x !== x || before.y !== y)) say('spacing', 'warning', t, names, `${a.name} and ${b.name} are ${d} semitones apart`, 'more than an octave between upper voices leaves a hole; only the two lowest may spread');
            before = { x, y };
        }
    }

    lines.forEach((l, index) => {
        for (let i = 1; i < l.notes.length; i++) {
            const p = l.notes[i - 1], n = l.notes[i];
            if (!p.to.eq(n.from) || loose) continue;
            const steps = diatonicOf(n.note) - diatonicOf(p.note), semis = n.midi - p.midi, size = Math.abs(semis), name = K.intervalName(p.note, n.note);
            if (/A|dd|AA/.test(name) && size > 1 && size !== 6) say('augmented-leap', 'error', n.from, [l.name], `${l.name} moves by ${name.replace('-', '')} (${pitchName(p.note)}-${pitchName(n.note)})`, 'augmented steps and leaps are hard to sing in tune');
            else if (size === 6 && Math.abs(steps) === 3) say('augmented-leap', 'warning', n.from, [l.name], `${l.name} leaps a tritone (${pitchName(p.note)}-${pitchName(n.note)})`, 'the tritone wants to resolve, and a leap to it is hard to sing');
            else if (size === 10 || size === 11 || size > 12) say('wide-leap', size > 12 ? 'error' : 'warning', n.from, [l.name], `${l.name} leaps ${name.replace('-', '')} (${pitchName(p.note)}-${pitchName(n.note)})`, 'a leap of a seventh or more than an octave breaks the line');
            const after = l.notes[i + 1];
            if (size > 7 && after && index < lines.length - 1) { const s = after.midi - n.midi; if (s * semis > 0 && Math.abs(s) > 2) say('leap-goes-on', 'warning', after.from, [l.name], `${l.name} leaps ${name.replace('-', '')} and leaps on the same way`, 'a large leap is balanced by a step back'); }
        }
    });

    if (analysis) {
        const chords = analysis.chords;
        chords.forEach((c, i) => {
            const chord = K.parseChord(c.chord), t = score.bars[c.bar].start.add(c.at);
            const key = keyAt(c.bar), leading = mod(pc(K.tonicOf(key)) - 1, 12), root = pc(Object.assign({ octave: 4 }, chord.root));
            const now = lines.map((l) => sounding(l, t)).filter(Boolean);
            const next = chords[i + 1], end = next ? score.bars[next.bar].start.add(next.at) : null;
            const dominant = /^(V|viio|viiø)/.test(c.roman) && !c.roman.includes('/');
            if (dominant && now.filter((n) => pc(n.note) === leading).length > 1) say('doubled-leading-note', 'error', t, lines.filter((l) => { const n = sounding(l, t); return n && pc(n.note) === leading; }).map((l) => l.name), `the leading note ${K.pitchName(now.find((n) => pc(n.note) === leading).note).replace(/-?\d+$/, '')} is doubled`, 'both wish to rise to the tonic, which makes parallel octaves');
            if (lines.length >= 4 && now.length >= 4) {
                const have = new Set(now.map((n) => mod(pc(n.note) - root, 12)));
                const third = chord.tones.find((x) => x[0] === 3);
                if (third && !have.has(third[1])) say('no-third', 'warning', t, [], `the chord ${c.chord} has no third`, 'without it the chord is neither major nor minor');
            }
            if (!end || !next) return;
            const goesHome = dominant && /^(I|i|VI|vi)(?![IiVv])/.test(next.roman);
            lines.forEach((l, li) => {
                const last = sounding(l, end.sub(new Fraction(1, 256))), then = sounding(l, end);
                if (!last || !then || last === then) return;
                const move = then.midi - last.midi;
                if (goesHome && pc(last.note) === leading && (li === 0 || li === lines.length - 1) && move !== 1) say('leading-note', 'error', end, [l.name], `the leading note ${pitchName(last.note)} in ${l.name} goes to ${pitchName(then.note)}, not up to the tonic`, 'in an outer voice the pull to the tonic is plainly heard, and plainly missed');
                const seventh = chord.tones.find((x) => x[0] === 7);
                if (seventh && mod(pc(last.note) - root, 12) === seventh[1] % 12 && !(move < 0 && move >= -2)) say('seventh', 'warning', end, [l.name], `the seventh ${pitchName(last.note)} of ${c.chord} in ${l.name} goes to ${pitchName(then.note)}, not down a step`, 'a seventh is a dissonance, and it resolves downwards by step');
            });
        });
    }
    if (o.species) species(score, lines, o, say);
    if (o.range !== false) for (const r of checkRange(score)) if (r.severity === 'error') out.push(r);
    return out.sort((a, b) => a.bar - b.bar || a.at.cmp(b.at));
}

// ---- species counterpoint --------------------------------------------------------------------------

const CONSONANT = new Set([0, 3, 4, 7, 8, 9]);

function species(score, lines, o, say) {
    const cantus = lines.find((l, i) => l.name === o.cantus || l.part === o.cantus && l.order === 0 || o.cantus === undefined && i === lines.length - 1);
    const other = lines.find((l) => l !== cantus);
    if (!cantus || !other) throw new RangeError('bro.score: species counterpoint needs a cantus and a line against it');
    const names = [other.name, cantus.name];
    const kind = o.species, want = { 1: 1, 2: 2, 3: 4 }[kind];
    const above = other.height > cantus.height;
    const between = (x, y) => (above ? x.midi - y.midi : y.midi - x.midi);
    const say2 = (d, t, x, y, rule, text, why) => say(rule, 'error', t, names, `${text} (${pitchName(x.note)} against ${pitchName(y.note)})`, why);

    cantus.notes.forEach((c, i) => {
        const over = other.notes.filter((n) => n.from.cmp(c.to) < 0 && n.to.cmp(c.from) > 0), final = i === cantus.notes.length - 1;
        const fresh = over.filter((n) => n.from.cmp(c.from) >= 0);
        if (want && !final && i && fresh.length !== want) say('species-rhythm', 'error', c.from, names, `${fresh.length} notes against one`, `species ${kind} has ${want}`);
        if (!over.length) return;
        const first = over[0], d = between(first, c), s = mod(d, 12);
        const start = first.from.eq(c.from);
        if (i === 0 && s !== 0 && !(s === 7 && above)) say2(d, c.from, first, c, 'opening', 'it opens on no unison, octave or fifth', 'a perfect consonance settles the mode at once');
        if (final && s !== 0) say2(d, c.from, first, c, 'close', 'it does not close on a unison or octave', 'only that is at rest');
        if (i === cantus.notes.length - 2) {
            const last = over[over.length - 1], step = other.notes[other.notes.indexOf(last) + 1];
            if (step && Math.abs(step.midi - last.midi) > 2) say('close', 'error', step.from, names, `${other.name} comes to the close by a leap (${pitchName(last.note)}-${pitchName(step.note)})`, 'both lines close by step');
        }
        const strong = CONSONANT.has(s);
        if (!strong) {
            const held = !start, prior = other.notes[other.notes.indexOf(first) - 1], next = other.notes[other.notes.indexOf(first) + 1];
            if (kind >= 4 && (held || prior && prior.midi === first.midi)) {
                if (!next || !(first.midi - next.midi > 0 && first.midi - next.midi <= 2)) say2(d, c.from, first, c, 'suspension', 'a suspension does not resolve down by step', 'the dissonance is made bearable by its resolution');
            } else say2(d, c.from, first, c, 'dissonance', 'a dissonance on the strong beat', kind === 1 ? 'first species has consonances only' : 'dissonance passes between consonances; it is not struck');
        }
        for (const n of over.slice(1)) {
            if (CONSONANT.has(mod(between(n, c), 12))) continue;
            const k = other.notes.indexOf(n), p = other.notes[k - 1], q = other.notes[k + 1];
            const into = p ? n.midi - p.midi : 99, away = q ? q.midi - n.midi : 99;
            const step = (v) => Math.abs(v) > 0 && Math.abs(v) <= 2;
            const cambiata = kind >= 3 && into < 0 && step(into) && away < 0 && Math.abs(away) <= 4;
            if (!(step(into) && step(away) && (into * away > 0 || kind >= 3)) && !cambiata) say2(0, n.from, n, c, 'dissonance', 'a dissonance that is not a passing or neighbour note', 'it is reached and left by step, or it is heard as a mistake');
        }
        // Too many of the same imperfect consonance make the line lean on the cantus.
        if (kind === 1 && i >= 3) {
            const same = [0, 1, 2, 3].map((k) => { const n = sounding(other, cantus.notes[i - k].from); return n ? mod(Math.abs(diatonicOf(n.note) - diatonicOf(cantus.notes[i - k].note)), 7) : -1; });
            if ((same[0] === 2 || same[0] === 5) && same.every((v) => v === same[0])) say('same-interval', 'warning', c.from, names, `four ${same[0] === 2 ? 'thirds' : 'sixths'} running`, 'after three the lines are no longer independent');
        }
    });
    const heights = other.notes.map((n) => n.midi), top = Math.max(...heights);
    if (heights.filter((h) => h === top).length > 1 && kind < 4) say('climax', 'warning', other.notes[heights.lastIndexOf(top)].from, [other.name], `the highest note ${pitchName(other.notes[heights.indexOf(top)].note)} comes more than once`, 'a line has one summit');
    for (let i = 1; i < other.notes.length; i++) if (kind < 4 && other.notes[i].midi === other.notes[i - 1].midi && kind > 1) say('repeated-note', 'error', other.notes[i].from, [other.name], `${pitchName(other.notes[i].note)} is repeated`, 'the line stands still');
}

// ---- what can be played ------------------------------------------------------------------------------

/** Notes outside what the instruments have, and where they speak badly. */
function checkRange(score) {
    const out = [];
    for (const x of score.events()) {
        const p = score.parts[x.part], i = K.INSTRUMENTS[p.instrument];
        if (!i || p.percussion) continue;
        const say = (severity, text, why) => out.push({ rule: 'range', severity, part: x.part, bar: x.bar, at: x.at, voices: [p.name], text: `bar ${score.bars[x.bar].number}: ${text}`, why });
        for (const n of x.event.notes) {
            const m = midiOf(n), name = pitchName(n), low = pitchName(K.spellMidi(i.range[0], 0)), high = pitchName(K.spellMidi(i.range[1], 0));
            if (m < i.range[0] || m > i.range[1]) say('error', `${p.name} has no ${name}`, `a ${i.name} sounds from ${low} to ${high}`);
            else if (m < i.easy[0] || m > i.easy[1]) say('warning', `${name} is at the edge of a ${i.name}`, 'it is hard to play well, softly or quickly');
        }
        const notes = x.event.notes.map(midiOf).sort((a, b) => a - b), span = notes[notes.length - 1] - notes[0];
        if (['woodwind', 'brass', 'voice'].includes(i.family) && notes.length > 1 && !['choir', 'strings'].includes(i.name)) say('warning', `${p.name} has ${notes.length} notes at once`, 'one player sounds one note: it needs divided players');
        if (i.family === 'keyboard' && span > 16) say('warning', `a stretch of ${span} semitones in one hand of ${p.name}`, 'past a tenth it is broken or left out');
        if (['violin', 'viola', 'cello'].includes(i.name) && notes.length > 1) {
            const open = { violin: [55, 62, 69, 76], viola: [48, 55, 62, 69], cello: [36, 43, 50, 57] }[i.name];
            // Each note a string of its own, all within a hand.
            const fits = notes.length <= 4 && open.some((_, s) => s + notes.length <= 4 && notes.every((m, k) => m >= open[s + k] && m - open[s + k] <= 24)
                && (() => { const f = notes.map((m, k) => m - open[s + k]).filter((v) => v > 0); return !f.length || Math.max(...f) - Math.min(...f) <= 5; })());
            if (!fits) say('error', `${p.name} cannot stop ${x.event.notes.map(pitchName).join(' ')} together`, 'the notes do not lie on neighbouring strings under one hand');
        }
        if (i.name.includes('guitar') && notes.length > (i.name === 'bass guitar' ? 4 : 6)) say('error', `${p.name} has ${notes.length} notes for ${i.name === 'bass guitar' ? 4 : 6} strings`, 'one string sounds one note');
    }
    return out;
}

// ---- turning a line about ---------------------------------------------------------------------------------

const chosen = (score, o) => {
    const only = o && o.parts;
    return score.parts.map((p, i) => ({ p, i })).filter(({ p, i }) => !p.percussion && (!only || only.includes(i) || only.includes(p.name)));
};
/** Upside down about an axis: within the key, or exactly by semitones with {exact: true}. */
function invert(score, axis, options) {
    const s = score.clone(), o = options || {};
    for (const { p } of chosen(s, o)) {
        let about = axis === undefined ? null : K.parsePitch(axis);
        p.bars.forEach((bar, b) => {
            bar.chords = [];
            const fifths = s.bars[b].key.fifths;
            for (const v of bar.voices) for (const e of v) e.notes = e.notes.map((n) => {
                if (!about) about = { step: n.step, alter: n.alter, octave: n.octave };
                // The same interval the other way, so a third below is written as a third.
                if (o.exact) return Object.assign({}, n, K.shiftNote(about, { steps: diatonicOf(about) - diatonicOf(n), semitones: midiOf(about) - midiOf(n) }));
                const d = 2 * diatonicOf(about) - diatonicOf(n), step = K.STEPS[mod(d, 7)];
                // What a note was altered by from the key, it is altered by the other way.
                const off = n.alter - K.keyAlter(fifths, n.step);
                return Object.assign({}, n, { step, octave: Math.floor(d / 7), alter: K.keyAlter(fifths, step) - off + 0 });
            }).sort((x, y) => midiOf(x) - midiOf(y));
        });
    }
    return s;
}

const flipBar = (bars, m) => bars.length - 1 - m;
/** Backwards: the last bar first, and every bar from its end. */
function retrograde(score, options) {
    const s = score.clone(), count = s.bars.length;
    const bars = s.bars.slice().reverse();
    bars.forEach((b) => { [b.repeatStart, b.repeatEnd] = [b.repeatEnd > 0, b.repeatStart ? 2 : 0]; b.ending = null; b.tempos = []; b.marks = []; b.break = ''; b.barline = ''; });
    if (s.bars[0].tempos.length === 0 && score.bars[0].tempos[0]) bars[0].tempos = [Object.assign({}, score.bars[0].tempos[0], { at: ZERO })];
    for (const { p } of chosen(s, options)) {
        const was = p.bars;
        p.bars = was.slice().reverse().map((bar, b) => {
            const length = bars[b].length, to = K.emptyBar();
            to.voices = bar.voices.map((voice) => {
                const out = voice.filter((e) => !e.grace).reverse();
                for (const e of out) {
                    [e.slurStart, e.slurEnd] = [e.slurEnd, e.slurStart];
                    if (!e.slurStart) delete e.slurStart;
                    if (!e.slurEnd) delete e.slurEnd;
                    delete e.lyrics;
                    if (e.tuplet) [e.tuplet.start, e.tuplet.stop] = [e.tuplet.stop, e.tuplet.start];
                }
                return out;
            });
            for (const m of bar.marks) if (m.kind === 'dynamic') to.marks.push(Object.assign({}, m, { at: m.at.n ? length.sub(m.at) : ZERO }));
            for (const m of bar.marks) if (m.kind === 'wedge' && m.end) {
                const eb = flipBar(was, m.end.bar), start = bars[eb].length.sub(m.end.at);
                to.wedges = (to.wedges || []).concat({ bar: eb, mark: { at: start, staff: m.staff, kind: 'wedge', type: m.type === 'crescendo' ? 'diminuendo' : 'crescendo', end: { bar: b, at: length.sub(m.at) } } });
            }
            return to;
        });
        for (const b of p.bars) { for (const w of b.wedges || []) p.bars[w.bar].marks.push(w.mark); delete b.wedges; }
        turnTies(p, count);
    }
    s.bars = bars;
    return s.retime();
}
// After turning round, a tie sits on the note that is now the later: it is
// moved to the one before.
function turnTies(p, count) {
    const last = new Map();
    for (let b = 0; b < count; b++) p.bars[b].voices.forEach((voice, v) => {
        for (const e of voice) {
            const before = last.get(v);
            const tied = e.notes.filter((n) => n.tie);
            for (const n of e.notes) n.tie = false;
            if (before) for (const n of tied) { const m = before.notes.find((x) => midiOf(x) === midiOf(n)); if (m) m.tie = true; }
            last.set(v, e);
        }
    });
}

/** Every value times a factor (2 augments, '1/2' diminishes), set again in bars of the same time. */
function augment(score, factor) {
    const f = K.frac(factor === undefined ? 2 : factor);
    if (f.n <= 0) throw new RangeError('bro.score: values are multiplied by more than nothing');
    const out = new K.Score({ title: score.title, composer: score.composer });
    out.swing = score.swing;
    const b0 = score.bars[0];
    if (!b0) return out;
    out._first = { time: b0.time, key: b0.key };
    const total = score.length.mul(f);
    do out.addBars(1); while (out.length.cmp(total) < 0);
    if (b0.tempos[0]) out.setTempo(0, b0.tempos[0]);
    const place = (t) => { let b = 0; while (b < out.bars.length - 1 && out.bars[b + 1].start.cmp(t) <= 0) b++; return { bar: b, at: t.sub(out.bars[b].start) }; };
    for (const p of score.parts) {
        const q = out.addPart(new K.Part({ name: p.name, abbreviation: p.abbreviation, instrument: p.instrument, program: p.program, percussion: p.percussion, transpose: p.transpose, clefs: p.clefs, volume: p.volume, pan: p.pan }));
        const pi = score.parts.indexOf(p);
        p.bars.forEach((bar, b) => {
            for (const m of bar.marks) {
                const at = place(score.bars[b].start.add(m.at).mul(f)), copy = Object.assign({}, m, { at: at.at });
                if (m.end) copy.end = place(score.bars[m.end.bar].start.add(m.end.at).mul(f));
                q.bars[at.bar].marks.push(copy);
            }
            for (const c of bar.chords) { const at = place(score.bars[b].start.add(c.at).mul(f)); q.bars[at.bar].chords.push(Object.assign({}, c, { at: at.at })); }
        });
        for (const x of score.events(pi)) {
            const e = x.event;
            if (!e.notes.length && !e.grace) continue;
            let t = x.time.mul(f), left = e.length.mul(f), first = true;
            if (e.grace) { const at = place(t); voiceAt(q, at.bar, x.voice).push(Object.assign({}, e, { notes: e.notes.map((n) => Object.assign({}, n)) })); continue; }
            const scaled = e.tuplet && K.writtenAs(K.lengthOf(e.base, e.dots).mul(f));
            while (left.n > 0) {
                const at = place(t), room = out.bars[at.bar].length.sub(at.at), voice = voiceAt(q, at.bar, x.voice);
                pad(voice, at.at, out.bars[at.bar], e.staff);
                const now = left.cmp(room) > 0 ? room : left, more = left.cmp(now) > 0;
                const notes = e.notes.map((n) => Object.assign({}, n, { tie: more || n.tie }));
                const keep = first ? Object.assign({}, e) : { staff: e.staff };
                for (const k of ['notes', 'base', 'dots', 'length', 'tuplet']) delete keep[k];
                if (scaled && !more && first) voice.push(K.makeEvent(notes, scaled.base, scaled.dots, Object.assign(keep, { tuplet: Object.assign({}, e.tuplet), length: now })));
                else voice.push(...K.eventsOf(notes, at.at, now, out.bars[at.bar].time, keep));
                t = t.add(now);
                left = left.sub(now);
                first = false;
            }
        }
        q.bars.forEach((bar, b) => bar.voices.forEach((v, i) => { if (v.length || i % 4 === 0 && i / 4 < q.staves) { pad(v, out.bars[b].length, out.bars[b], Math.floor(i / 4)); } }));
    }
    return out.retime();
}
function voiceAt(part, bar, v) { const vs = part.bars[bar].voices; while (vs.length <= v) vs.push([]); return vs[v]; }
function pad(voice, to, bar, staff) {
    const at = voice.reduce((a, e) => (e.grace ? a : a.add(e.length)), ZERO);
    if (at.cmp(to) >= 0) return;
    if (at.n === 0 && to.eq(bar.length)) { voice.push(K.makeEvent([], 1, 0, { length: bar.length, wholeBar: true, staff })); return; }
    voice.push(...K.eventsOf([], at, to.sub(at), bar.time, { staff }));
}

// ---- voicing a progression ------------------------------------------------------------------------------------

/**
 * Chords into voices that move as little as they can and break no rule they
 * need not: ['C', 'Am', 'F', 'G7'] or roman numerals with a key. Gives a Score
 * (one chord a bar, or options.length each), or with {raw: true} the pitches.
 */
function voiceProgression(chords, options) {
    const o = Object.assign({ key: 'C', voices: ['soprano', 'alto', 'tenor', 'bass'], length: '1/2', time: '4/4' }, options);
    const key = K.parseKey(o.key);
    const list = (typeof chords === 'string' ? chords.split(/[\s,|]+/).filter(Boolean) : chords).map((c) => (typeof c === 'string' && /^[b#]*[IViv]/.test(c) ? K.chordOfRoman(c, key) : K.parseChord(c)));
    const ranges = o.voices.map((v) => { const i = K.instrumentNamed(v); if (!i) throw new TypeError(`bro.score: there is no voice '${v}'`); return i.easy; });
    const n = ranges.length, leading = mod(pc(K.tonicOf(key)) - 1, 12);

    const candidates = list.map((c, ci) => {
        const tones = K.chordPitches(c), pcs = tones.map((t) => pc(Object.assign({ octave: 4 }, t)));
        const bass = c.bass || { step: tones[0].step, alter: tones[0].alter }, bassPc = pc(Object.assign({ octave: 4 }, bass));
        const third = pcs[tones.findIndex((t) => t.degree === 3)], fifthAt = tones.findIndex((t) => t.degree === 5), root = pcs[0];
        const must = pcs.filter((p, i) => i !== fifthAt && !(i === 0 && pcs.length > n));
        const out = [];
        // From the bass up; upper voices stay within an octave of the next.
        const go = (v, chosenNotes) => {
            if (out.length > 4000) return;
            if (v < 0) {
                const have = new Set(chosenNotes.map((m) => m % 12));
                if (!must.slice(0, n).every((p) => have.has(p))) return;
                if (chosenNotes.filter((m) => m % 12 === leading).length > 1 && /7|dim|^$/.test(c.kind)) return;
                let cost = 0;
                if (n >= 4 && !have.has(pcs[fifthAt]) && fifthAt >= 0) cost += 2;
                if (third !== undefined && chosenNotes.filter((m) => m % 12 === third).length > 1) cost += c.tones[1][1] === 4 ? 2.5 : 0.5;
                if (chosenNotes.filter((m) => m % 12 === root).length > 2) cost += 1;
                chosenNotes.forEach((m, i) => { const mid = (ranges[i][0] + ranges[i][1]) / 2; cost += Math.max(0, Math.abs(m - mid) - 5) * 0.12; });
                if (o.melody && o.melody[ci] !== undefined && o.melody[ci] !== null && chosenNotes[0] !== midiOf(K.parsePitch(o.melody[ci]))) return;
                out.push({ notes: chosenNotes, cost });
                return;
            }
            const below = v === n - 1 ? -1 : chosenNotes[0];
            for (let m = Math.max(ranges[v][0], below); m <= ranges[v][1]; m++) {
                if (v === n - 1 ? m % 12 !== bassPc : !pcs.includes(m % 12)) continue;
                if (v < n - 2 && m - below > 12) break;
                go(v - 1, [m, ...chosenNotes]);
            }
        };
        go(n - 1, []);
        if (!out.length) throw new RangeError(`bro.score: ${c.text} cannot be voiced in those ranges`);
        // The cheapest are enough to choose from.
        out.sort((a, b) => a.cost - b.cost);
        return out.slice(0, 400).map((x) => Object.assign(x, { spell: (m) => { const i = pcs.indexOf(m % 12); const t = i >= 0 ? tones[i] : bass; const p = { step: t.step, alter: t.alter, octave: 4 }; p.octave += Math.round((m - midiOf(p)) / 12); return p; } }));
    });

    const motion = (a, b, ca, cb) => {
        let cost = 0;
        const seventh = ca.tones.find((t) => t[0] === 7), rootA = pc(Object.assign({ octave: 4 }, ca.root));
        const home = pc(Object.assign({ octave: 4 }, cb.root)) === mod(leading + 1, 12);
        for (let i = 0; i < n; i++) {
            const d = b[i] - a[i], size = Math.abs(d);
            cost += i === n - 1 ? size * 0.12 : size * 0.45 + (size > 4 ? (size - 4) * 0.8 : 0);
            if (size === 6 || size === 10 || size === 11 || size > 12) cost += 6;
            if (home && a[i] % 12 === leading && d !== 1) cost += i === 0 || i === n - 1 ? 14 : 3;
            if (seventh && a[i] % 12 === (rootA + seventh[1]) % 12 && !(d <= 0 && d >= -2)) cost += 8;
            for (let j = i + 1; j < n; j++) {
                const e = b[j] - a[j], was = mod(a[i] - a[j], 12), now = mod(b[i] - b[j], 12);
                if (d && e && was === now && (now === 0 || now === 7)) cost += d * e > 0 ? 40 : 15;
                if (i === 0 && j === n - 1 && d * e > 0 && Math.abs(d) > 2 && (now === 0 || now === 7)) cost += 5;
                if (j === i + 1 && (b[j] > a[i] || b[i] < a[j])) cost += 4;
            }
        }
        if (b.every((m, i) => (m - a[i]) * (b[0] - a[0]) > 0)) cost += 3;
        return cost;
    };
    let layer = candidates[0].map((c) => ({ c, total: c.cost, back: null }));
    for (let i = 1; i < list.length; i++) {
        // A beam: the best sixty ways here are carried on.
        layer.sort((a, b) => a.total - b.total);
        const from = layer.slice(0, 60);
        layer = candidates[i].map((c) => {
            let best = null;
            for (const f of from) { const total = f.total + motion(f.c.notes, c.notes, list[i - 1], list[i]) + c.cost; if (!best || total < best.total) best = { c, total, back: f }; }
            return best;
        });
    }
    let at = layer.reduce((a, b) => (b.total < a.total ? b : a));
    const path = [];
    for (; at; at = at.back) path.unshift(at.c.notes.map(at.c.spell));
    if (o.raw) return path;

    const s = new K.Score({ title: o.title || '', key: o.key, time: o.time, parts: o.voices.map((v) => ({ name: v[0].toUpperCase() + v.slice(1), instrument: v })), tempo: o.tempo });
    const length = K.frac(o.length);
    s.addBars(1);
    let t = ZERO;
    path.forEach((notes, i) => {
        while (s.length.cmp(t.add(length)) < 0) s.addBars(1);
        let left = length, from = t;
        while (left.n > 0) {
            let b = 0;
            while (b < s.bars.length - 1 && s.bars[b + 1].start.cmp(from) <= 0) b++;
            const inBar = from.sub(s.bars[b].start), room = s.bars[b].length.sub(inBar), now = left.cmp(room) > 0 ? room : left;
            notes.forEach((p, v) => s.parts[v].bars[b].voices[0].push(...K.eventsOf([Object.assign({}, p, { tie: left.cmp(now) > 0 })], inBar, now, s.bars[b].time)));
            if (left === length) s.parts[0].bars[b].chords.push(Object.assign({ at: inBar }, list[i]));
            from = from.add(now);
            left = left.sub(now);
        }
        t = t.add(length);
    });
    s.parts.forEach((p) => p.bars.forEach((b, i) => K.fillBar(b.voices[0], s.bars[i])));
    s.bars[s.bars.length - 1].barline = 'final';
    return s;
}

Object.assign(K, { linesOf, checkVoices, checkRange, invert, retrograde, augment, voiceProgression });
})();
