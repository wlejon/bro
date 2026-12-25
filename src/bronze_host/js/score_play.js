// bro.score's sound: SoundFont and SFZ files as instruments, and a performance
// sent to the native player (src/score/player.h), offline into samples or live
// with a clock to follow.
(function () {
'use strict';
const K = globalThis.__bro_score;
const clamp = (v, a, b) => Math.max(a, Math.min(b, v));
const isBytes = (v) => v instanceof ArrayBuffer || ArrayBuffer.isView(v);
const readFile = (path) => globalThis.__bro_office.readFile(path);

// ---- SoundFonts ------------------------------------------------------------------

class SampledInstrument {
    constructor(name, handle) { this.name = name; this.handle = handle; }
}

class SoundFontFile {
    constructor(font) {
        this.font = font;
        this.name = font.name;
        this.presets = font.presets;
        this.made = new Map();
    }
    /** By name, by General MIDI program, or {bank, program}; bank 128 has the drums. */
    instrument(which) {
        let i = -1;
        if (typeof which === 'string') {
            const t = which.toLowerCase();
            i = this.presets.findIndex((p) => p.name.toLowerCase() === t);
            if (i < 0) i = this.presets.findIndex((p) => p.name.toLowerCase().includes(t));
        } else {
            const bank = typeof which === 'object' ? which.bank || 0 : 0, program = typeof which === 'object' ? which.program || 0 : which;
            i = this.presets.findIndex((p) => p.bank === bank && p.program === program);
            if (i < 0) i = this.presets.findIndex((p) => (p.bank >= 128) === (bank >= 128) && (bank >= 128 || p.program === program));
        }
        if (i < 0) throw new RangeError(`bro.score: the SoundFont has no preset ${typeof which === 'object' ? JSON.stringify(which) : `'${which}'`}`);
        if (!this.made.has(i)) this.made.set(i, new SampledInstrument(this.presets[i].name, this.font.instrument(i)));
        return this.made.get(i);
    }
}
/** A .sf2 or .sf3, from a path or its bytes. */
function openSoundFont(source) { return new SoundFontFile(K.openFont(isBytes(source) ? source : readFile(String(source)))); }

// ---- SFZ ----------------------------------------------------------------------------

const NOTE = { c: 0, d: 2, e: 4, f: 5, g: 7, a: 9, b: 11 };
function keyOf(v) {
    const m = /^([a-g])([#b]?)(-?\d+)$/i.exec(v);
    return m ? NOTE[m[1].toLowerCase()] + (m[2] === '#' ? 1 : m[2] === 'b' ? -1 : 0) + (Number(m[3]) + 1) * 12 : Number(v);
}

/** The regions of an SFZ file, each with the opcodes of its headers. */
function parseSfz(text, include) {
    const defines = [];
    const expand = (t, depth) => t.replace(/\/\*[\s\S]*?\*\//g, '').split(/\r?\n/).map((raw) => {
        let line = raw.replace(/\/\/.*$/, '');
        const d = /^\s*#define\s+\$(\w+)\s+(\S+)/.exec(line);
        if (d) { defines.push([d[1], d[2]]); defines.sort((a, b) => b[0].length - a[0].length); return ''; }
        for (const [k, v] of defines) line = line.split(`$${k}`).join(v);
        const inc = /^\s*#include\s+"([^"]+)"/.exec(line);
        if (inc) { if (depth > 8 || !include) throw new SyntaxError(`bro.score: the SFZ includes ${inc[1]}, which cannot be read here`); return expand(include(inc[1]), depth + 1); }
        return line;
    }).join('\n');

    const levels = { control: {}, global: {}, master: {}, group: {} }, regions = [];
    let now = null;
    for (const line of expand(text, 0).split('\n')) {
        for (const m of line.matchAll(/<(\w+)>|(\w+)=(.*?)(?=\s+\w+=|\s*<\w+>|\s*$)/g)) {
            if (m[1]) {
                const h = m[1].toLowerCase();
                if (h === 'region') { now = Object.assign({}, levels.global, levels.master, levels.group); regions.push(now); }
                else {
                    now = levels[h] = h === 'control' ? levels.control : {};
                    if (h === 'global') { levels.master = {}; levels.group = {}; }
                    if (h === 'master') levels.group = {};
                }
            } else if (now) now[m[2].toLowerCase()] = m[3].trim();
        }
    }
    return { control: levels.control, regions };
}

/** The loop in a WAV file's own sampler chunk: [start, end) in frames, or null. */
function wavLoop(b) {
    const u32 = (i) => (b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) | (b[i + 3] << 24)) >>> 0;
    if (b.length < 44 || u32(0) !== 0x46464952) return null;
    for (let at = 12; at + 8 <= b.length;) {
        const size = u32(at + 4);
        if (u32(at) === 0x6c706d73 && at + 8 + 52 <= b.length && u32(at + 36) > 0) return [u32(at + 52), u32(at + 56) + 1];
        at += 8 + size + (size & 1);
    }
    return null;
}

const FILTERS = { lpf_1p: 'lowpass', lpf_2p: 'lowpass', lpf_4p: 'lowpass', lpf_6p: 'lowpass', hpf_1p: 'highpass', hpf_2p: 'highpass', hpf_4p: 'highpass', bpf_1p: 'bandpass', bpf_2p: 'bandpass' };

/** One region of the file as the native player's (src/score/instrument.h). */
function sfzRegion(o, sample, control) {
    const num = (k, or) => { const v = Number(o[k]); return o[k] !== undefined && isFinite(v) ? v : or; };
    const shift = (Number(control.note_offset) || 0) + 12 * (Number(control.octave_offset) || 0);
    const key = (k, or) => (o[k] === undefined ? or : keyOf(o[k]) < 0 ? -1 : keyOf(o[k]) + shift);
    const one = key('key', undefined);
    const envelope = (p) => ({
        delay: num(`${p}_delay`, 0), attack: num(`${p}_attack`, 0), hold: num(`${p}_hold`, 0),
        // Its times are to about -78 dB; the player's are to -100.
        decay: num(`${p}_decay`, 0) * 1.28, sustain: num(`${p}_sustain`, p === 'ampeg' ? 100 : 0) / 100, release: num(`${p}_release`, 0.001) * 1.28,
    });
    const r = {
        lowKey: key('lokey', one === undefined ? 0 : one), highKey: key('hikey', one === undefined ? 127 : one), lowVelocity: num('lovel', 0), highVelocity: num('hivel', 127),
        rootKey: key('pitch_keycenter', one === undefined ? 60 : one), keyTrack: num('pitch_keytrack', 100), tune: num('tune', num('pitch', 0)) + 100 * num('transpose', 0),
        gain: num('volume', 0) + num('group_volume', 0) + num('master_volume', 0) + num('global_volume', 0) + (o.amplitude !== undefined ? 20 * Math.log10(Math.max(1e-5, num('amplitude', 100) / 100)) : 0),
        pan: num('pan', 0) / 100, velocityTrack: num('amp_veltrack', 100) / 100, start: num('offset', 0), amp: envelope('ampeg'),
        turns: num('seq_length', 1), turn: num('seq_position', 1), lowRandom: num('lorand', 0), highRandom: num('hirand', 1),
        group: num('group', 0), silencedBy: num('off_by', 0), releaseDecay: num('rt_decay', 0), trigger: o.trigger || 'attack',
        switchLow: key('sw_lokey', -1), switchHigh: key('sw_hikey', -1), switchKey: key('sw_last', -1),
        fadeInLow: num('xfin_lovel', 0), fadeInHigh: num('xfin_hivel', 0), fadeOutLow: num('xfout_lovel', 127), fadeOutHigh: num('xfout_hivel', 127),
        wheelVibrato: 0, gates: [],
    };
    if (o.end !== undefined) r.end = num('end', 0) + 1;
    const mode = o.loop_mode || o.loopmode || (sample.loop && r.trigger === 'attack' ? 'loop_continuous' : 'no_loop');
    r.loop = { loop_continuous: 'forever', loop_sustain: 'held', one_shot: 'oneshot' }[mode] || 'none';
    r.loopStart = num('loop_start', num('loopstart', sample.loop ? sample.loop[0] : 0));
    r.loopEnd = o.loop_end !== undefined || o.loopend !== undefined ? num('loop_end', num('loopend', 0)) + 1 : sample.loop ? sample.loop[1] : sample.frames;
    if (o.cutoff !== undefined) {
        r.filter = FILTERS[o.fil_type || o.filtype] || 'lowpass';
        r.cutoff = num('cutoff', 20000);
        r.resonance = num('resonance', 0);
        r.cutoffKeyTrack = num('fil_keytrack', 0);
        r.cutoffVelocity = num('fil_veltrack', 0);
    }
    if (o.fileg_depth !== undefined) { r.mod = envelope('fileg'); r.modToCutoff = num('fileg_depth', 0); }
    else if (o.pitcheg_depth !== undefined) { r.mod = envelope('pitcheg'); r.modToPitch = num('pitcheg_depth', 0); }
    if (o.pitchlfo_freq !== undefined) { r.vibratoRate = num('pitchlfo_freq', 0); r.vibratoPitch = num('pitchlfo_depth', 0); r.vibratoDelay = num('pitchlfo_delay', 0); r.wheelVibrato = num('pitchlfo_depthcc1', 0); }
    const other = o.amplfo_freq !== undefined ? 'amplfo' : o.fillfo_freq !== undefined ? 'fillfo' : null;
    if (other) { r.lfoRate = num(`${other}_freq`, 0); r.lfoDelay = num(`${other}_delay`, 0); r[other === 'amplfo' ? 'lfoGain' : 'lfoCutoff'] = num(`${other}_depth`, 0); }
    const gates = {};
    for (const k of Object.keys(o)) { const m = /^(lo|hi)cc(\d+)$/.exec(k); if (m) (gates[m[2]] || (gates[m[2]] = [0, 127]))[m[1] === 'lo' ? 0 : 1] = num(k, m[1] === 'lo' ? 0 : 127); }
    for (const k of Object.keys(gates)) r.gates.push(Number(k), gates[k][0], gates[k][1]);
    return r;
}

/**
 * An .sfz with its samples. From a path the samples are read beside it; from
 * text, options.read(name) gives their bytes, or options.folder says where.
 */
function openSfz(source, options) {
    const o = options || {};
    const isText = /[\r\n<]/.test(source);
    const folder = o.folder !== undefined ? o.folder : isText ? '' : source.replace(/[^\\/]*$/, '');
    const read = o.read || ((name) => readFile((folder && !/[\\/]$/.test(folder) ? `${folder}/` : folder) + name));
    const decode = (b) => (typeof b === 'string' ? b : new globalThis.TextDecoder().decode(b));
    const { control, regions } = parseSfz(isText ? source : decode(readFile(source)), (name) => decode(read(name)));
    const bank = K.bank(), samples = new Map(), left = [];
    let first = -1, made = 0;
    for (const r of regions) {
        if (r.trigger && !['attack', 'release', 'first', 'legato'].includes(r.trigger)) { left.push(`trigger=${r.trigger}`); continue; }
        if (!r.sample || r.sample[0] === '*' || Number(r.end) === -1) { if (r.sample && r.sample[0] === '*') left.push(`sample=${r.sample}`); continue; }
        const name = ((control.default_path || '') + r.sample).replace(/\\/g, '/');
        if (!samples.has(name)) {
            const data = read(name), bytes = data instanceof ArrayBuffer ? new Uint8Array(data) : new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
            samples.set(name, Object.assign({ loop: wavLoop(bytes) }, bank.addFile(bytes)));
        }
        const s = samples.get(name);
        if (r.sw_default !== undefined) first = keyOf(r.sw_default);
        bank.addRegion(s.index, sfzRegion(r, s, control));
        made++;
    }
    if (!made) throw new SyntaxError('bro.score: the SFZ has no region with a sample');
    const i = new SampledInstrument(o.name || (isText ? 'sfz' : source.replace(/^.*[\\/]/, '').replace(/\.sfz$/i, '')), bank.instrument(o.name || 'sfz', first));
    i.leftOut = [...new Set(left)];
    return i;
}

/**
 * Samples a program has as one instrument: [{samples: Float32Array, sampleRate,
 * channels, key, lowKey, highKey, ...}], the other names those of a region.
 */
function sampledInstrument(name, zones) {
    const bank = K.bank();
    for (const z of zones) {
        const index = bank.addSamples(z.samples, z.channels || 1, z.sampleRate);
        const r = Object.assign({ rootKey: z.key === undefined ? 60 : z.key }, z);
        for (const k of ['samples', 'channels', 'sampleRate', 'key']) delete r[k];
        bank.addRegion(index, r);
    }
    return new SampledInstrument(name, bank.instrument(name, -1));
}

// ---- a performance as events ------------------------------------------------------------

function instrumentFor(part, index, o) {
    const table = o.instruments || {};
    let i = table[part.name] !== undefined ? table[part.name] : Array.isArray(table) || table[index] !== undefined ? table[index] : undefined;
    if (i === undefined && o.soundfont) i = o.soundfont.instrument(part.percussion ? { bank: 128, program: 0 } : part.program);
    if (i === undefined || i === null) i = part.percussion ? 'drums' : part.instrument;
    return typeof i === 'string' || typeof i === 'number' ? K.builtInInstrument(i) : i;
}

// Where strings are plucked: the marks and words of the part, in order.
function pluckedAt(part) {
    const turns = [];
    part.bars.forEach((b, bar) => {
        for (const m of b.marks) if (m.kind === 'words') { if (/\bpizz/i.test(m.text)) turns.push([bar, m.at, true]); if (/\barco\b/i.test(m.text)) turns.push([bar, m.at, false]); }
    });
    if (!turns.length) return () => false;
    return (n) => { let on = false; for (const [bar, at, v] of turns) if (bar < n.bar || bar === n.bar && at.cmp(n.at) <= 0) on = v; return on; };
}

/** {setup, events, channels}: what every channel begins with, the timed rest in order, and each part's channels. */
function eventsFor(score, performance, o) {
    const setup = [], events = [], channelsOf = [], count = score.parts.length;
    let spare = count;
    score.parts.forEach((part, pi) => {
        const main = instrumentFor(part, pi, o), channel = pi % 64;
        const strings = ['violin', 'viola', 'cello', 'double bass', 'strings'].includes(part.instrument) && main instanceof K.SynthInstrument;
        const isPlucked = strings ? pluckedAt(part) : null;
        // An orchestra sits from left to right; one instrument is in the middle.
        const pan = part.pan !== null && part.pan !== undefined ? part.pan : count > 1 ? (pi / (count - 1) - 0.5) * 0.7 : 0;
        const channels = new Map();
        channelsOf.push(channels);
        const open = (offset) => {
            const id = Math.round(offset * 20);
            if (channels.has(id)) return channels.get(id);
            const c = channels.size && spare < 64 ? spare++ : channel;
            channels.set(id, c);
            if (main instanceof SampledInstrument) setup.push({ kind: 'program', channel: c, handle: main.handle });
            setup.push({ kind: 'control', channel: c, number: 7, value: 127 * Math.sqrt(clamp(part.volume, 0, 1)) });
            setup.push({ kind: 'control', channel: c, number: 10, value: 64 + 63 * clamp(pan + offset, -1, 1) });
            setup.push({ kind: 'control', channel: c, number: 91, value: 127 * clamp(o.reverb === undefined ? 0.32 : o.reverb, 0, 1) });
            return c;
        };
        open(0);
        let ringing = [];
        for (const n of performance.notes) {
            if (n.part !== pi) continue;
            if (main instanceof SampledInstrument) {
                const note = { sampled: true, channel, midi: n.midi, velocity: n.velocity };
                events.push({ time: n.time, order: 2, kind: 'on', note }, { time: n.time + n.duration, order: 0, kind: 'off', note });
                continue;
            }
            const played = isPlucked && isPlucked(n) ? K.builtInInstrument('pizzicato') : main;
            const s = played.note(n.midi, n.velocity, n.duration);
            const note = { channel: s.pan ? open(s.pan) : channel, graph: s.graph, params: s.params, gain: s.gain };
            events.push({ time: n.time, order: 2, kind: 'on', note });
            if (!s.oneShot) events.push({ time: n.time + n.duration, order: 0, kind: 'off', note });
            else {
                // A closed hi-hat stops the open one.
                if (s.cuts) { for (const r of ringing) if (r.key === s.cuts) events.push({ time: n.time, order: 0, kind: 'off', note: r.note }); ringing = ringing.filter((r) => r.key !== s.cuts); }
                if (s.key === 46) ringing.push({ key: 46, note });
            }
        }
        for (const c of performance.controls) if (c.part === pi) for (const ch of new Set(channels.values())) events.push({ time: c.time, order: 1, kind: 'control', channel: ch, number: c.number, value: c.value });
    });
    events.sort((a, b) => a.time - b.time || a.order - b.order);
    return { setup, events, channels: channelsOf.map((m) => [...new Set(m.values())]) };
}

/** Sends events to a player ahead of its clock, and keeps which notes are down. */
class Feed {
    constructor(player, plan, seed) {
        this.player = player;
        this.plan = plan;
        this.seed = seed;
        this.next = 0;
        this.id = 1;
        this.down = new Map();
    }
    begin(at) { for (const e of this.plan.setup) this.send(e, at); }
    send(e, at) {
        const p = this.player;
        if (e.kind === 'program') return p.program(at, e.channel, e.handle);
        if (e.kind === 'control') return p.control(at, e.channel, e.number, e.value);
        const n = e.note;
        if (e.kind === 'on') {
            const id = this.id++;
            const sent = n.sampled ? p.on(at, n.channel, id, n.midi, n.velocity) : p.graphOn(at, n.channel, id, n.graph, n.params, (this.seed * 7919 + id) >>> 0, n.gain);
            if (sent) this.down.set(n, id);
            return sent;
        }
        const id = this.down.get(n);
        if (id === undefined) return true;
        if (!p.off(at, n.channel, id)) return false;
        this.down.delete(n);
        return true;
    }
    /** Everything before `until` in the score's seconds, `base` later on the player's clock. False when it did not all fit. */
    until(until, base) {
        const list = this.plan.events;
        while (this.next < list.length && list[this.next].time < until) {
            if (!this.send(list[this.next], list[this.next].time + base)) return false;
            this.next++;
        }
        return true;
    }
    release(at) { for (const [n, id] of this.down) this.player.off(at, n.channel, id); this.down.clear(); }
    /** To a place: the controllers as they stand there, and no note that began before. */
    to(time, at) {
        const list = this.plan.events, last = new Map();
        this.next = 0;
        while (this.next < list.length && list[this.next].time < time - 1e-6) { const e = list[this.next++]; if (e.kind === 'control') last.set(`${e.channel}/${e.number}`, e); }
        for (const e of last.values()) this.send(e, at);
    }
}

const performed = (score, o) => (o.performance && o.performance.notes ? o.performance : K.perform(score, o));

function roomOf(player, o) {
    const room = typeof o.room === 'object' && o.room ? o.room : { size: typeof o.room === 'number' ? o.room : 0.6 };
    player.reverb(room.size === undefined ? 0.6 : room.size, room.damping === undefined ? 0.45 : room.damping, room.level === undefined ? 1 : room.level);
}

/** The piece as samples: {samples: Float32Array of pairs, sampleRate, channels: 2, duration}. Nothing is heard. */
function render(score, options) {
    const o = options || {}, rate = o.sampleRate || 48000, p = performed(score, o);
    const from = o.from || 0, to = Math.min(o.to === undefined ? Infinity : o.to, p.duration), seconds = Math.max(0, to - from) + (o.tail === undefined ? 2.5 : o.tail);
    const frames = Math.ceil(seconds * rate);
    if (frames * 2 * 4 >= 2 ** 28) throw new RangeError(`bro.score: ${Math.round(seconds)} s at ${rate} Hz is more than one array holds; render it in parts with from and to`);
    const player = K.player(rate, o.seed === undefined ? 1 : o.seed), feed = new Feed(player, eventsFor(score, p, o), o.seed === undefined ? 1 : o.seed);
    roomOf(player, o);
    feed.begin(0);
    if (from) feed.to(from, 0);
    const out = new Float32Array(frames * 2), step = Math.round(rate / 5), gain = o.gain === undefined ? 0.7 : o.gain;
    let released = false;
    for (let at = 0; at < frames; at += step) {
        const n = Math.min(step, frames - at), end = (at + n) / rate + from;
        feed.until(Math.min(end, to + 1e-6), -from);
        if (!released && end >= to) { feed.release(Math.max(0, to - from)); released = true; }
        out.set(player.render(n), at * 2);
    }
    let peak = 0;
    for (let i = 0; i < out.length; i++) { const v = Math.abs(out[i]); if (v > peak) peak = v; }
    const scale = o.normalize === true ? 0.89 / (peak || 1) : Math.min(gain, 0.98 / (peak || 1));
    if (scale !== 1) for (let i = 0; i < out.length; i++) out[i] *= scale;
    return { samples: out, sampleRate: rate, channels: 2, duration: frames / rate, performance: p };
}

const AHEAD = 0.8;

/** A piece being played: its clock, and pause, seek, loop and stop. */
class Playback {
    constructor(score, options) {
        const o = this.options = options || {};
        this.score = score;
        this.performance = performed(score, o);
        this.duration = this.performance.duration;
        this.player = K.player(0, o.seed === undefined ? 1 : o.seed);
        roomOf(this.player, o);
        this.feed = new Feed(this.player, eventsFor(score, this.performance, o), o.seed === undefined ? 1 : o.seed);
        this.loop = null;
        this.paused = false;
        this.stopped = false;
        this.onended = null;
        this.jumps = [];
        this.ended = new Promise((resolve) => { this.finish = resolve; });
        this.start(o.from || 0);
        if (o.loop) this.setLoop(o.loop);
        this.pump();
        this.id = this.player.play(o.gain === undefined ? 0.7 : o.gain, o.bus || 0);
        this.timer = globalThis.setInterval(() => this.pump(), 100);
    }
    start(from) {
        const at = this.player.position + 0.06;
        this.base = at - from;
        // [player's time, base]: which base holds from when, for the clock.
        this.jumps = [[at, this.base]];
        this.feed.down.clear();
        this.feed.begin(at - 0.01);
        this.feed.to(from, at - 0.005);
        this.told = false;
    }
    pump() {
        if (this.stopped || this.paused) return;
        const now = this.player.position, until = now + AHEAD;
        for (let guard = 0; guard < 64; guard++) {
            const wrap = this.loop ? this.loop.to : Infinity;
            if (!this.feed.until(Math.min(until - this.base, wrap), this.base)) return;
            if (!this.loop || until - this.base < wrap) break;
            const at = wrap + this.base;
            this.feed.release(at);
            this.base = at - this.loop.from;
            this.jumps.push([at, this.base]);
            this.feed.to(this.loop.from, at);
        }
        while (this.jumps.length > 1 && this.jumps[1][0] < now - 2) this.jumps.shift();
        if (!this.loop && now - this.base > this.duration + 2.5 && !this.told) { this.told = true; this.stop(); if (this.onended) this.onended(); }
    }
    /** Seconds into the performance, as heard: what the device has yet to play is taken off. */
    get position() {
        const heard = this.player.position - (this.stopped ? 0 : this.player.latency);
        let base = this.jumps[0][1];
        for (const [at, b] of this.jumps) if (heard >= at) base = b;
        return clamp(heard - base, 0, this.duration);
    }
    set position(t) { this.seek(t); }
    get playing() { return !this.paused && !this.stopped; }
    pause() { if (!this.stopped) { this.paused = true; this.player.pause(true); } return this; }
    resume() { if (!this.stopped) { this.paused = false; this.player.pause(false); this.pump(); } return this; }
    /** To a time in seconds, or {bar} the first time it is played. */
    seek(to) {
        if (this.stopped) return this;
        this.player.clear();
        this.start(clamp(this.placeOf(to), 0, this.duration));
        if (!this.paused) this.pump();
        return this;
    }
    placeOf(v) {
        if (typeof v === 'number') return v;
        const b = this.performance.bars.find((x) => x.bar === v.bar);
        if (!b) throw new RangeError(`bro.score: bar ${v.bar} is not played`);
        return b.time;
    }
    /** Round and round between two places (seconds or {bar}, the end bar left out), or null for on to the end. */
    setLoop(loop) {
        if (!loop) { this.loop = null; return this; }
        const from = this.placeOf(loop.from || 0), to = loop.to === undefined ? this.duration : this.placeOf(loop.to);
        if (to - from < 0.1) throw new RangeError('bro.score: a loop is a tenth of a second or more');
        this.loop = { from, to };
        if (this.position >= to) this.seek(from);
        return this;
    }
    setGain(gain) { this.player.gain(gain); return this; }
    /** A part louder or softer than it began, and moved left or right of where it stands; heard at once. */
    mix(part, level, shift) {
        const i = typeof part === 'string' ? this.score.parts.findIndex((p) => p.name === part) : part, channels = this.feed.plan.channels[i];
        if (!channels) throw new RangeError(`bro.score: there is no part ${part}`);
        for (const c of channels) this.player.mix(c, clamp(level === undefined ? 1 : level, 0, 8), clamp(shift || 0, -2, 2));
        return this;
    }
    stop() {
        if (this.stopped) return;
        this.stopped = true;
        globalThis.clearInterval(this.timer);
        this.player.stop();
        this.finish(this);
    }
    /** What is sounding, as notes of the performance. */
    sounding() { const t = this.position; return this.performance.notes.filter((n) => n.time <= t && n.time + n.duration > t); }
}

Object.assign(K, { openSoundFont, openSfz, parseSfz, sampledInstrument, SampledInstrument, SoundFontFile, eventsFor, render, Playback, play: (score, options) => new Playback(score, options) });
})();
