// Standard MIDI files in and out of a Score. A file has keys and times, not
// notation: reading it finds the rhythm that was meant (sixteenths or triplets,
// beat by beat), the voices, the hands and the spelling.
(function () {
'use strict';
const K = globalThis.__bro_score;
const { Fraction, ZERO, makeEvent, midiOf, writtenAs } = K;

// ---- the file --------------------------------------------------------------------

function parseFile(bytes) {
    const b = bytes instanceof ArrayBuffer ? new Uint8Array(bytes) : ArrayBuffer.isView(bytes) ? new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength) : null;
    if (!b) throw new TypeError("bro.score: a MIDI file's bytes are needed");
    let at = 0;
    const u32 = (i) => ((b[i] << 24) | (b[i + 1] << 16) | (b[i + 2] << 8) | b[i + 3]) >>> 0;
    const id = (i) => String.fromCharCode(b[i], b[i + 1], b[i + 2], b[i + 3]);
    if (b.length >= 20 && id(0) === 'RIFF' && id(8) === 'RMID') at = 20;
    if (b.length < at + 14 || id(at) !== 'MThd') throw new SyntaxError('bro.score: not a Standard MIDI file');
    const division = (b[at + 12] << 8) | b[at + 13];
    if (division & 0x8000) throw new SyntaxError('bro.score: the MIDI file counts film frames (SMPTE), not beats');
    const file = { ppq: division || 480, tracks: [], tempos: [], times: [], keys: [] };
    at += 8 + u32(at + 4);
    while (at + 8 <= b.length) {
        const size = u32(at + 4), end = Math.min(b.length, at + 8 + size);
        if (id(at) === 'MTrk') file.tracks.push(parseTrack(b, at + 8, end, file));
        at = at + 8 + size;
    }
    for (const list of [file.tempos, file.times, file.keys]) list.sort((x, y) => x.tick - y.tick);
    return file;
}

function parseTrack(b, at, end, file) {
    const track = { name: '', notes: [], programs: {}, pedals: [], lyrics: [], volume: {}, pan: {} };
    const open = new Map();
    let tick = 0, status = 0;
    const vlq = () => { let v = 0, c; do { c = b[at++]; v = v * 128 + (c & 127); } while (c & 128 && at < end); return v; };
    const text = (from, n) => { try { return new globalThis.TextDecoder().decode(b.slice(from, from + n)); } catch (e) { return ''; } };
    while (at < end) {
        tick += vlq();
        if (b[at] & 128) status = b[at++];
        if (status === 0xff) {
            const type = b[at++], n = vlq(), p = at;
            at += n;
            if (type === 3 && !track.name) track.name = text(p, n).replace(/\0/g, '').trim();
            else if (type === 5) track.lyrics.push({ tick, text: text(p, n) });
            else if (type === 0x51) file.tempos.push({ tick, bpm: 60e6 / ((b[p] << 16) | (b[p + 1] << 8) | b[p + 2] || 500000) });
            else if (type === 0x58) file.times.push({ tick, time: { beats: [b[p] || 4], unit: 2 ** Math.min(6, b[p + 1]), symbol: '' } });
            else if (type === 0x59) file.keys.push({ tick, key: { fifths: Math.max(-7, Math.min(7, (b[p] << 24) >> 24)), mode: b[p + 1] ? 'minor' : 'major' } });
            else if (type === 0x2f) break;
            status = 0;
            continue;
        }
        if (status === 0xf0 || status === 0xf7) { const n = vlq(); at += n; continue; }
        const kind = status >> 4, channel = status & 15;
        if (kind < 8) { at++; continue; }
        const x = b[at++], y = kind === 12 || kind === 13 ? 0 : b[at++];
        const key = channel * 128 + x;
        if (kind === 9 && y > 0) {
            if (!open.has(key)) open.set(key, []);
            open.get(key).push({ tick, end: tick, midi: x, velocity: y, channel });
        } else if (kind === 8 || kind === 9) {
            const n = open.has(key) && open.get(key).shift();
            if (n) { n.end = tick; track.notes.push(n); }
        } else if (kind === 12) { if (track.programs[channel] === undefined) track.programs[channel] = x; }
        else if (kind === 11 && x === 64) track.pedals.push({ tick, down: y >= 64, channel });
        else if (kind === 11 && x === 7 && track.volume[channel] === undefined) track.volume[channel] = y;
        else if (kind === 11 && x === 10 && track.pan[channel] === undefined) track.pan[channel] = y;
    }
    for (const list of open.values()) for (const n of list) { n.end = tick; track.notes.push(n); }
    track.notes.sort((p, q) => p.tick - q.tick || q.midi - p.midi);
    return track;
}

// ---- the rhythm that was meant ------------------------------------------------------------

// For every beat (a quarter) whether its notes sit on sixteenths or on
// triplets, from how far they are from each.
function gridOf(notes, ppq, opts) {
    const beats = new Map();
    for (const n of notes) {
        const q = n.tick / ppq, beat = Math.floor(q + 0.04), f = Math.max(0, q - beat);
        let s = beats.get(beat);
        if (!s) beats.set(beat, s = { count: 0, straight: 0, triple: 0, off: 0 });
        const d4 = Math.abs(f - Math.round(f * 4) / 4), d3 = Math.abs(f - Math.round(f * 3) / 3);
        s.count++;
        s.straight += d4;
        s.triple += d3;
        if (f > 0.1 && f < 0.9) s.off++;
    }
    const triple = new Set();
    if (opts.triplets !== false) for (const [beat, s] of beats) if (s.off && s.triple < s.straight * 0.6 && s.straight / s.count > 0.02) triple.add(beat);
    const fine = opts.finest || 16;
    return {
        triple,
        // Quarters as an exact fraction of a whole note.
        snap(q, isEnd) {
            const beat = Math.floor(q + (isEnd ? -0.04 : 0.04));
            const f = q - beat, d = triple.has(beat) ? 3 : fine / 4;
            return new Fraction(beat * d + Math.round(f * d), d * 4);
        },
    };
}

/** Groups notes that start and end together, and gives each group a voice. */
function voicesOf(notes, most) {
    const groups = [];
    const byTime = new Map();
    for (const n of notes) {
        const id = `${n.start}-${n.end}`, same = byTime.get(id);
        if (same) same.notes.push(n);
        else { const g = { start: n.start, end: n.end, notes: [n] }; byTime.set(id, g); groups.push(g); }
    }
    groups.sort((a, b) => a.start.cmp(b.start) || Math.max(...b.notes.map((n) => n.midi)) - Math.max(...a.notes.map((n) => n.midi)));
    // A note held a little into the next is the player's legato, not a voice.
    let next = null;
    for (let i = groups.length - 1; i >= 0; i--) {
        const g = groups[i];
        if (i + 1 < groups.length && !groups[i + 1].start.eq(g.start)) next = groups[i + 1].start;
        if (!next || g.end.cmp(next) <= 0) continue;
        const over = g.end.sub(next).valueOf(), own = next.sub(g.start).valueOf();
        if (over <= own * 0.35 || over <= 1 / 32) g.end = next;
    }
    const voices = [];
    for (const g of groups) {
        let v = voices.find((x) => x[x.length - 1].end.cmp(g.start) <= 0);
        if (!v && voices.length < most) voices.push(v = []);
        if (!v) {
            // No voice left: into the chord that sounds at the time, or it cuts what is before it.
            const same = voices.map((x) => x[x.length - 1]).find((x) => x.start.eq(g.start));
            if (same) { same.notes.push(...g.notes); if (g.end.cmp(same.end) < 0) same.end = g.end; continue; }
            v = voices[voices.length - 1];
            v[v.length - 1].end = g.start;
        }
        v.push(g);
    }
    return voices;
}

function writeVoice(part, index, staff, groups, score, grid, key) {
    let from = ZERO;
    const stretches = [];
    for (const g of groups) {
        if (g.start.cmp(from) > 0) stretches.push({ start: from, end: g.start, notes: [] });
        stretches.push(g);
        from = g.end;
    }
    if (from.cmp(score.length) < 0) stretches.push({ start: from, end: score.length, notes: [] });
    let i = 0;
    score.bars.forEach((bar, b) => {
        const voices = part.bars[b].voices;
        while (voices.length <= index) voices.push([]);
        const out = voices[index], end = bar.start.add(bar.length);
        const inside = [];
        while (i < stretches.length && stretches[i].start.cmp(end) < 0) {
            const s = stretches[i];
            const start = s.start.cmp(bar.start) < 0 ? bar.start : s.start, stop = s.end.cmp(end) > 0 ? end : s.end;
            if (stop.cmp(start) > 0) inside.push({ start, stop, notes: s.notes, more: s.end.cmp(stop) > 0 });
            if (s.end.cmp(end) > 0) break;
            i++;
        }
        if (!inside.some((s) => s.notes.length)) {
            if (index % 4 === 0) out.push(makeEvent([], 1, 0, { length: bar.length, wholeBar: true, staff }));
            return;
        }
        // Cut where a triplet beat begins and ends.
        const pieces = [];
        for (const s of inside) {
            let at = s.start;
            while (at.cmp(s.stop) < 0) {
                const beat = Math.floor(at.valueOf() * 4 + 1e-9);
                let stop = s.stop;
                if (grid.triple.has(beat)) {
                    const over = new Fraction(beat + 1, 4);
                    if (stop.cmp(over) > 0) stop = over;
                } else for (let t = beat + 1; t < s.stop.valueOf() * 4; t++) if (grid.triple.has(t) && s.stop.cmp(new Fraction(t + 1, 4)) < 0) { stop = new Fraction(t, 4); break; }
                if (stop.cmp(at) <= 0) stop = s.stop;
                pieces.push({ at, stop, notes: s.notes, tie: s.notes.length > 0 && (stop.cmp(s.stop) < 0 || s.more), beat });
                at = stop;
            }
        }
        for (const p of pieces) {
            const length = p.stop.sub(p.at);
            const notes = p.notes.map((n) => Object.assign(K.spellMidi(n.midi, key(b)), { tie: p.tie }));
            const third = length.d % 3 === 0, hidden = index % 4 > 0 && !notes.length;
            if (third) {
                const w = writtenAs(length.mul(new Fraction(3, 2))) || { base: 8, dots: 0 };
                const first = !pieces.some((q) => q.beat === p.beat && q.at.cmp(p.at) < 0), last = !pieces.some((q) => q.beat === p.beat && q.at.cmp(p.at) > 0);
                out.push(makeEvent(notes, w.base, w.dots, { length, staff, hidden, tuplet: { n: 3, of: 2, start: first, stop: last } }));
            } else for (const e of K.eventsOf(notes, p.at.sub(bar.start), length, bar.time, { staff, hidden })) out.push(e);
        }
    });
}

function readMidi(bytes, options) {
    const o = options || {};
    const file = parseFile(bytes);
    const all = [];
    for (const t of file.tracks) {
        const byChannel = new Map();
        for (const n of t.notes) { if (!byChannel.has(n.channel)) byChannel.set(n.channel, []); byChannel.get(n.channel).push(n); }
        for (const [channel, notes] of byChannel) all.push({ name: t.name, channel, notes, program: t.programs[channel], pedals: t.pedals.filter((p) => p.channel === channel), track: t });
    }
    if (!all.length) throw new SyntaxError('bro.score: the MIDI file has no notes');
    const everything = all.filter((a) => a.channel !== 9).flatMap((a) => a.notes);
    const score = new K.Score({ title: o.title || (file.tracks[0].notes.length ? '' : file.tracks[0].name) });
    const time0 = file.times[0] && file.times[0].tick === 0 ? file.times[0].time : K.parseTime(o.time || '4/4');
    // A file that says C, or nothing, may be in another key: the notes tell.
    let key0 = o.key ? K.parseKey(o.key) : file.keys.length && !(file.keys[0].key.fifths === 0 && file.keys[0].key.mode === 'major') ? file.keys[0].key : null;
    if (!key0) key0 = K.findKey(everything.map((n) => ({ midi: n.midi, weight: (n.end - n.tick) / file.ppq })));
    score._first = { time: time0, key: key0 };

    let last = 0;
    for (const a of all) for (const n of a.notes) last = Math.max(last, n.end);
    const lastWhole = last / file.ppq / 4 - 0.02;
    let bi = 0;
    score.addBars(1);
    while (score.length.valueOf() < lastWhole && bi < 20000) { score.addBars(1); bi++; }
    const barAt = (tick) => { const w = tick / file.ppq / 4 + 1e-6; let i = 0; while (i < score.bars.length - 1 && score.bars[i + 1].start.valueOf() <= w) i++; return i; };
    for (const t of file.times) if (t.tick) score.setTime(barAt(t.tick), t.time);
    while (score.length.valueOf() < lastWhole) score.addBars(1);
    while (score.bars.length > 1 && score.bars[score.bars.length - 1].start.valueOf() >= lastWhole) { score.bars.pop(); }
    if (file.keys.length > 1 && !o.key) for (const k of file.keys) if (k.tick) score.setKey(barAt(k.tick), k.key);
    let before = 0;
    for (const t of file.tempos) {
        if (Math.abs(t.bpm - before) < 0.5) continue;
        const b = barAt(t.tick), at = new Fraction(Math.max(0, Math.round((t.tick / file.ppq / 4 - score.bars[b].start.valueOf()) * 16)), 16);
        if (at.cmp(score.bars[b].length) < 0) score.setTempo(b, { bpm: Math.round(t.bpm * 100) / 100 }, at);
        before = t.bpm;
    }

    for (const a of all) {
        const drums = a.channel === 9, program = a.program === undefined ? 0 : a.program;
        const named = !drums && K.instrumentNamed(a.name), kind = drums ? K.INSTRUMENTS.drums : named && named.family !== 'drums' ? named : K.instrumentOfProgram(program);
        const low = Math.min(...a.notes.map((n) => n.midi)), high = Math.max(...a.notes.map((n) => n.midi));
        const grand = !drums && kind.clefs.length > 1 && low < 55 && high > 64;
        const middle = a.notes.reduce((s, n) => s + n.midi, 0) / a.notes.length;
        const clefs = drums ? ['percussion'] : grand ? ['treble', 'bass'] : kind.clefs.length > 1 ? [middle < 57 ? 'bass' : 'treble'] : kind.clefs;
        const part = score.addPart({ name: a.name || kind.name[0].toUpperCase() + kind.name.slice(1), instrument: kind.name, program, percussion: drums, clefs });
        if (a.track.volume[a.channel] !== undefined) part.volume = Math.round((a.track.volume[a.channel] / 100) ** 2 * 100) / 100;
        if (a.track.pan[a.channel] !== undefined) part.pan = Math.round((a.track.pan[a.channel] - 64) / 63 * 100) / 100;
        const grid = gridOf(a.notes, file.ppq, o);
        const step = new Fraction(1, o.finest || 16);
        const notes = a.notes.map((n) => {
            const start = grid.snap(n.tick / file.ppq, false);
            let end = grid.snap(n.end / file.ppq, true);
            if (end.cmp(start) <= 0) end = start.add(grid.triple.has(Math.floor(start.valueOf() * 4)) ? new Fraction(1, 12) : step);
            return { start, end, midi: n.midi };
        });
        const key = (b) => score.bars[b].key.fifths;
        if (grand) {
            const hands = handsOf(notes);
            hands.forEach((list, s) => voicesOf(list, 2).forEach((v, i) => writeVoice(part, s * 4 + i, s, v, score, grid, key)));
        } else voicesOf(notes, 2).forEach((v, i) => writeVoice(part, i, 0, v, score, grid, key));
        part.bars.forEach((b, i) => {
            for (let s = 0; s < part.staves; s++) {
                while (b.voices.length <= s * 4) b.voices.push([]);
                if (!b.voices[s * 4].length) b.voices[s * 4].push(makeEvent([], 1, 0, { length: score.bars[i].length, wholeBar: true, staff: s }));
            }
        });
        dynamicsOf(part, a.notes, barAt);
        let down = null;
        for (const p of a.pedals) {
            const b = barAt(p.tick), at = new Fraction(Math.max(0, Math.round((p.tick / file.ppq / 4 - score.bars[b].start.valueOf()) * 16)), 16);
            if (p.down && !down) { down = { at, staff: part.staves - 1, kind: 'pedal', end: null }; part.bars[b].marks.push(down); }
            else if (!p.down && down) { down.end = { bar: b, at }; down = null; }
        }
        if (down) down.end = { bar: score.bars.length - 1, at: score.bars[score.bars.length - 1].length };
        for (const l of a.track.lyrics) {
            const w = grid.snap(l.tick / file.ppq, false), t = l.text.replace(/[\r\n]/g, '');
            for (const x of score.events(part)) if (x.event.notes.length && x.time.eq(w)) {
                if (!x.event.lyrics && t.trim()) x.event.lyrics = [{ verse: 1, text: t.trim().replace(/-$/, ''), hyphen: /-$/.test(t.trim()) }];
                break;
            }
        }
    }
    return score.retime();
}

// Two hands: the split moves with the music, in the widest gap near where the
// hands were, and a hand spans no more than a tenth or so.
function handsOf(notes) {
    const right = [], left = [];
    let split = 60;
    for (let i = 0; i < notes.length;) {
        let j = i;
        while (j < notes.length && notes[j].start.eq(notes[i].start)) j++;
        const chord = notes.slice(i, j).sort((a, b) => a.midi - b.midi);
        let best = split, widest = -1;
        for (let k = 0; k <= chord.length; k++) {
            const lo = k ? chord[k - 1].midi : chord[0].midi - 12, hi = k < chord.length ? chord[k].midi : chord[chord.length - 1].midi + 12;
            const at = (lo + hi) / 2, spanL = k ? chord[k - 1].midi - chord[0].midi : 0, spanR = k < chord.length ? chord[chord.length - 1].midi - chord[k].midi : 0;
            const good = Math.min(hi - lo, 12) - Math.abs(at - split) * 0.9 - Math.max(0, spanL - 16) * 3 - Math.max(0, spanR - 16) * 3;
            if (widest < 0 && k === 0 || good > widest) { widest = good; best = at; }
        }
        for (const n of chord) (n.midi >= best ? right : left).push(n);
        split = Math.max(52, Math.min(68, split * 0.8 + best * 0.2));
        i = j;
    }
    return [right, left];
}

const LEVELS = [[24, 'ppp'], [40, 'pp'], [54, 'p'], [68, 'mp'], [84, 'mf'], [100, 'f'], [116, 'ff'], [128, 'fff']];
function dynamicsOf(part, notes, barAt) {
    // One mark where the mean loudness of a bar settles somewhere else.
    const sums = new Map();
    for (const n of notes) { const b = barAt(n.tick), s = sums.get(b) || [0, 0]; s[0] += n.velocity; s[1]++; sums.set(b, s); }
    let now = null;
    for (const [b, [sum, count]] of [...sums].sort((x, y) => x[0] - y[0])) {
        const v = sum / count;
        if (now !== null && Math.abs(v - now) < 12) continue;
        part.bars[b].marks.push({ at: ZERO, staff: 0, kind: 'dynamic', value: LEVELS.find((l) => v < l[0])[1] });
        now = v;
    }
}

// ---- out ---------------------------------------------------------------------------------

function writeMidi(score, options) {
    const o = options || {};
    const performed = !!o.performed, ppq = o.ppq || 480;
    const p = K.perform(score, performed ? o : Object.assign({}, o, { human: 0, phrasing: 0 }));
    const tick = performed ? (t) => Math.round(t.time * 2 * ppq) : (t) => Math.round(t.quarter * ppq);
    const tracks = [];

    const vlq = (v) => { const a = [v & 127]; while ((v = Math.floor(v / 128)) > 0) a.unshift((v & 127) | 128); return a; };
    const text = (type, s) => { const b = [...new globalThis.TextEncoder().encode(s)]; return [0xff, type, ...vlq(b.length), ...b]; };
    const finish = (events) => {
        events.sort((a, b) => a.tick - b.tick || a.order - b.order);
        const out = [];
        let at = 0;
        for (const e of events) { const d = Math.max(0, e.tick - at); for (const x of vlq(d)) out.push(x); for (const x of e.data) out.push(x); at += d; }
        out.push(0, 0xff, 0x2f, 0);
        return out;
    };

    const first = [];
    if (score.title) first.push({ tick: 0, order: 0, data: text(3, score.title) });
    const tempo = (at, bpm) => { const u = Math.min(0xffffff, Math.round(60e6 / bpm)); first.push({ tick: at, order: 2, data: [0xff, 0x51, 3, u >> 16, (u >> 8) & 255, u & 255] }); };
    if (performed) tempo(0, 120);
    else for (const t of p.tempos) tempo(tick(t), t.bpm);
    let lastTime = '', lastKey = '';
    for (const b of p.bars) {
        const bar = score.bars[b.bar], t = `${bar.time.beats.reduce((x, y) => x + y, 0)}/${bar.time.unit}`, k = `${bar.key.fifths}${bar.key.mode}`;
        if (t !== lastTime && !performed) first.push({ tick: tick(b), order: 1, data: [0xff, 0x58, 4, bar.time.beats.reduce((x, y) => x + y, 0), Math.log2(bar.time.unit), 24, 8] });
        if (k !== lastKey) first.push({ tick: tick(b), order: 1, data: [0xff, 0x59, 2, bar.key.fifths & 255, (K.MODES[bar.key.mode] || 0) >= 2 ? 1 : 0] });
        lastTime = t;
        lastKey = k;
    }
    tracks.push(finish(first));

    let next = 0;
    score.parts.forEach((part, i) => {
        const channel = part.percussion ? 9 : next === 9 ? (next = 11, 10) : next++ % 16;
        const events = [{ tick: 0, order: 0, data: text(3, part.name) }];
        if (!part.percussion) events.push({ tick: 0, order: 1, data: [0xc0 | channel, part.program & 127] });
        events.push({ tick: 0, order: 1, data: [0xb0 | channel, 7, Math.max(0, Math.min(127, Math.round(100 * Math.sqrt(part.volume))))] });
        if (part.pan !== null) events.push({ tick: 0, order: 1, data: [0xb0 | channel, 10, Math.max(0, Math.min(127, Math.round(64 + 63 * part.pan)))] });
        for (const n of p.notes) {
            if (n.part !== i) continue;
            const on = tick(n), off = performed ? Math.round((n.time + n.duration) * 2 * ppq) : Math.round((n.quarter + n.quarters * 0.98) * ppq);
            events.push({ tick: on, order: 4, data: [0x90 | channel, n.midi, Math.max(1, Math.min(127, Math.round(n.velocity)))] });
            events.push({ tick: Math.max(on + 1, off), order: 3, data: [0x80 | channel, n.midi, 64] });
        }
        for (const c of p.controls) if (c.part === i && (c.number === 64 || c.number === 11 && performed)) events.push({ tick: tick(c), order: 2, data: [0xb0 | channel, c.number, Math.round(c.value)] });
        for (const x of p.lyrics || []) if (x.part === i) events.push({ tick: tick(x), order: 2, data: text(5, x.text) });
        tracks.push(finish(events));
    });

    const size = tracks.reduce((s, t) => s + 8 + t.length, 14);
    const out = new Uint8Array(size);
    let at = 0;
    const put = (...v) => { for (const x of v) out[at++] = x; };
    const chunk = (name, n) => { for (const c of name) out[at++] = c.charCodeAt(0); put((n >>> 24) & 255, (n >>> 16) & 255, (n >>> 8) & 255, n & 255); };
    chunk('MThd', 6);
    put(0, 1, tracks.length >> 8, tracks.length & 255, ppq >> 8, ppq & 255);
    for (const t of tracks) { chunk('MTrk', t.length); out.set(t, at); at += t.length; }
    return out;
}

Object.assign(K, { readMidi, writeMidi, parseMidiFile: parseFile });
})();
