// bro.score's own instruments, on broaudio's synthesis graphs, for when there
// is no SoundFont: strings struck and plucked as banks of ringing partials,
// bowed strings and winds as shaped oscillators through the resonances of a
// body, voices as throats, bars and drums by their modes. One graph for an
// instrument; a note is a set of parameters for it.
(function () {
'use strict';
const K = globalThis.__bro_score;

const hz = (m) => 440 * 2 ** ((m - 69) / 12);
const clamp = (v, a, b) => Math.max(a, Math.min(b, v));
const mix = (a, b, t) => a + (b - a) * clamp(t, 0, 1);

// ---- strings that ring ------------------------------------------------------------

/** Partials of a stiff string, struck or plucked at `at` of its length. */
function stringModes(count, at, tilt, stiff) {
    const out = [];
    for (let n = 1; n <= count; n++) out.push({ ratio: n * Math.sqrt(1 + stiff * n * n), decay: 1, gain: Math.max(0.004, Math.abs(Math.sin(Math.PI * n * at))) / n ** tilt });
    return out;
}
const round = (v) => Math.round(v * 1e5) / 1e5;

/**
 * A string: `ring(m)` seconds the lowest partial takes to die, `damp` how much
 * sooner the high ones do, `contact(m, v)` how long the hammer or finger touches.
 */
function ringing(o) {
    const count = o.partials || 20, modes = stringModes(count, o.at, o.tilt, o.stiff || 0);
    const nodes = {
        k: { type: 'impulses', shape: 'hann', rate: 0, length: 0.002 },
        res: { type: 'resonator', input: 'k', freq: 220, modes },
        e: { type: 'env', attack: 0.0005, decay: 0.01, sustain: 1, release: 0.15 },
    };
    const inputs = ['res'];
    if (o.pair) {
        // The other strings of the note, a little out, and slower to die.
        nodes.two = { type: 'resonator', input: 'k', freq: 220, modes: modes.slice(0, 12) };
        inputs.push({ node: 'two', weight: o.pair });
    }
    if (o.attackNoise) {
        nodes.n = { type: 'noise', color: 'pink', gain: 'ne' };
        nodes.ne = { type: 'env', attack: 0.0005, decay: o.attackNoise.decay, sustain: 0, release: 0.02 };
        nodes.nf = { type: 'filter', mode: 'bandpass', input: 'n', cutoff: o.attackNoise.cutoff, q: 0.8 };
        inputs.push({ node: 'nf', weight: o.attackNoise.level });
    }
    nodes.sum = { type: 'mix', inputs };
    let out = 'sum';
    if (o.drive) {
        nodes.dr = { type: 'shaper', mode: 'tanh', input: 'sum', drive: o.drive };
        nodes.cab = { type: 'filter', mode: 'lowpass', input: 'dr', cutoff: 3400, q: 0.9 };
        nodes.cut = { type: 'filter', mode: 'highpass', input: 'cab', cutoff: 90, q: 0.7 };
        out = 'cut';
    }
    if (o.body) {
        const bodies = [out];
        o.body.forEach(([f, q, w], i) => { nodes[`b${i}`] = { type: 'filter', mode: 'bandpass', input: out, cutoff: f, q }; bodies.push({ node: `b${i}`, weight: w }); });
        nodes.wood = { type: 'mix', inputs: bodies };
        out = 'wood';
    }
    nodes.out = { type: 'mix', inputs: [out], gain: 'e' };
    return {
        graph: { nodes, output: 'out' },
        params(m, v) {
            const f = hz(m), p = { 'res.freq': f, 'k.length': clamp(o.contact(m, v), 0.0003, 0.02), 'e.release': o.release(m) };
            const t = o.ring(m);
            for (let i = 0; i < count; i++) p[`res.modes.${i}.decay`] = round(clamp(t / (1 + o.damp * i ** 1.35 * (f / 220) ** 0.3), 0.02, 40));
            if (o.pair) { p['two.freq'] = f * 2 ** ((o.spread || 1.1) / 1200); for (let i = 0; i < 12; i++) p[`two.modes.${i}.decay`] = round(clamp(2.4 * t / (1 + o.damp * i ** 1.35 * (f / 220) ** 0.3), 0.02, 60)); }
            if (o.drive) p['dr.drive'] = o.drive * mix(0.6, 1.3, v);
            return p;
        },
    };
}

/** Bars, plates and bells: [ratio, how long beside the first, how loud]. */
function modal(o) {
    const nodes = {
        k: { type: 'impulses', shape: 'hann', rate: 0, length: 0.001 },
        res: { type: 'resonator', input: 'k', freq: 440, modes: o.modes.map(([ratio, , gain]) => ({ ratio, decay: 1, gain })) },
        e: { type: 'env', attack: 0.0004, decay: 0.01, sustain: 1, release: 0.3 },
        n: { type: 'noise', color: 'pink', gain: 'ne' },
        ne: { type: 'env', attack: 0.0004, decay: 0.012, sustain: 0, release: 0.01 },
    };
    const inputs = ['res', { node: 'n', weight: o.knock || 0.01 }];
    nodes.sum = { type: 'mix', inputs, gain: 'e' };
    let output = 'sum';
    if (o.motor) {
        nodes.lfo = { type: 'osc', wave: 'sine', freq: o.motor };
        nodes.tr = { type: 'mix', inputs: [0.78, { node: 'lfo', weight: 0.22 }] };
        nodes.out = { type: 'mul', a: 'sum', b: 'tr' };
        output = 'out';
    }
    return {
        graph: { nodes, output },
        params(m, v) {
            const p = { 'res.freq': hz(m), 'k.length': clamp(o.contact(m, v), 0.0002, 0.02), 'e.release': o.release(m) }, t = o.ring(m);
            o.modes.forEach(([, share], i) => { p[`res.modes.${i}.decay`] = round(clamp(t * share, 0.01, 60)); });
            return p;
        },
    };
}

// ---- what is blown and bowed ----------------------------------------------------------------

/**
 * An oscillator with vibrato that comes in late, breath or bow noise beside
 * it, a lowpass that opens with loudness (and at the attack by `bite`), and the
 * resonances of the body: [[Hz, q, level], ...].
 */
function sustained(o) {
    const voices = o.voices || [0];
    const nodes = {
        e: { type: 'env', attack: o.attack, decay: o.settle || 0.2, sustain: o.hold === undefined ? 0.85 : o.hold, release: o.release },
        ve: { type: 'env', start: 0, segments: [{ time: o.vibratoDelay || 0.25, level: 0, curve: 'linear' }, { time: 0.45, level: 1, curve: 'linear' }, { time: 0.1, level: 0.6, curve: 'linear' }], hold: 1 },
        lfo: { type: 'osc', wave: 'sine', freq: { value: o.vibrato || 5.4, jitter: 0.05 }, gain: 've' },
        ce: { type: 'env', attack: o.attack * 0.8, decay: o.settle || 0.2, sustain: o.keep === undefined ? 0.6 : o.keep, release: o.release },
        cut: { type: 'mix', inputs: [1000, { node: 'ce', weight: 1000 }] },
        n: { type: 'noise', color: 'pink' },
        nf: { type: 'filter', mode: 'bandpass', input: 'n', cutoff: 2000, q: o.noiseQ || 0.9 },
    };
    const inputs = [];
    voices.forEach((cents, i) => {
        nodes[`f${i}`] = { type: 'mix', inputs: [440, { node: 'lfo', weight: 2 }] };
        nodes[`o${i}`] = o.db ? { type: 'partials', freq: `f${i}`, frames: [{ time: 0, db: o.db }] } : { type: 'osc', wave: o.wave || 'saw', freq: `f${i}`, ...(o.width ? { pw: o.width } : null) };
        inputs.push({ node: `o${i}`, weight: 1 / Math.sqrt(voices.length) });
    });
    inputs.push({ node: 'nf', weight: o.noise || 0.02 });
    nodes.raw = { type: 'mix', inputs };
    nodes.lp = { type: 'filter', mode: 'lowpass', input: 'raw', cutoff: 'cut', q: o.q || 0.75 };
    let out = 'lp';
    if (o.body) {
        const list = [{ node: 'lp', weight: o.dry === undefined ? 0.5 : o.dry }];
        o.body.forEach(([f, q, w], i) => { nodes[`b${i}`] = { type: 'filter', mode: 'bandpass', input: 'lp', cutoff: f, q }; list.push({ node: `b${i}`, weight: w }); });
        nodes.wood = { type: 'mix', inputs: list };
        out = 'wood';
    }
    nodes.out = { type: 'mix', inputs: [out], gain: 'e' };
    const noiseAt = voices.length;
    return {
        graph: { nodes, output: 'out' },
        params(m, v, seconds) {
            const f = hz(m), p = {}, wobble = f * (2 ** ((o.depth === undefined ? 14 : o.depth) / 1200) - 1);
            voices.forEach((cents, i) => { p[`f${i}.inputs.0`] = f * 2 ** (cents / 1200); p[`f${i}.inputs.1.weight`] = wobble; });
            const open = clamp(o.bright(m, v), 200, 17000);
            p['cut.inputs.0'] = open;
            p['cut.inputs.1.weight'] = open * (o.bite || 0.3);
            p['nf.cutoff'] = clamp(o.noiseAt ? o.noiseAt(f) : f * 4, 100, 15000);
            p[`raw.inputs.${noiseAt}.weight`] = (o.noise || 0.02) * mix(1.4, 0.8, v);
            // A short note speaks sooner, and so does a loud one.
            const attack = clamp(o.attack * mix(1.35, 0.7, v), 0.004, Math.max(0.006, (seconds || 1) * 0.35));
            p['e.attack'] = attack;
            p['ce.attack'] = attack * 0.8;
            return p;
        },
    };
}

/** Throats: some of them, not quite together. */
function sung(o) {
    const nodes = {
        e: { type: 'env', attack: o.attack || 0.09, decay: 0.2, sustain: 0.9, release: 0.18 },
        ve: { type: 'env', start: 0, segments: [{ time: 0.25, level: 0, curve: 'linear' }, { time: 0.5, level: 1, curve: 'linear' }, { time: 0.1, level: 0.5, curve: 'linear' }], hold: 1 },
    };
    const inputs = [], n = o.singers || 1;
    for (let i = 0; i < n; i++) {
        nodes[`l${i}`] = { type: 'osc', wave: 'sine', freq: 5.1 + i * 0.37, gain: 've' };
        nodes[`f${i}`] = { type: 'mix', inputs: [220, { node: `l${i}`, weight: 2 }] };
        nodes[`v${i}`] = { type: 'voice', vowel: o.vowel || 'a', freq: `f${i}`, open: 0.62, breath: 0.12, jitter: 0.004, shimmer: 0.03, tract: 1 + (i - (n - 1) / 2) * 0.03 };
        inputs.push({ node: `v${i}`, weight: 1 / Math.sqrt(n) });
    }
    nodes.sum = { type: 'mix', inputs };
    nodes.warm = { type: 'filter', mode: 'lowpass', input: 'sum', cutoff: 5200, q: 0.7, gain: 'e' };
    return {
        graph: { nodes, output: 'warm' },
        params(m, v, seconds) {
            const f = hz(m), p = {};
            // Higher voices have shorter throats.
            const tract = clamp(1 + (m - 52) / 90, 0.95, 1.28);
            for (let i = 0; i < n; i++) {
                p[`f${i}.inputs.0`] = f * 2 ** (((i - (n - 1) / 2) * 9) / 1200);
                p[`f${i}.inputs.1.weight`] = f * 0.012;
                p[`v${i}.tract`] = tract * (1 + (i - (n - 1) / 2) * 0.03);
                p[`v${i}.open`] = mix(0.8, 0.52, v);
            }
            p['warm.cutoff'] = mix(2200, 7000, v);
            p['e.attack'] = clamp((o.attack || 0.09) * mix(1.3, 0.7, v), 0.02, Math.max(0.02, (seconds || 1) * 0.4));
            return p;
        },
    };
}

/** Two sine operators: [ratio, index, how fast the index falls, level, how fast it dies]. */
function fmPair(o) {
    const nodes = { e: { type: 'env', attack: 0.001, decay: 0.01, sustain: 1, release: o.release || 0.12 } }, inputs = [];
    o.pairs.forEach(([ratio, index, fall, level, die], i) => {
        nodes[`i${i}`] = { type: 'env', attack: 0.001, decay: fall, sustain: 0.12, release: 0.2, peak: index };
        nodes[`a${i}`] = { type: 'env', attack: 0.001, decay: die, sustain: 0, release: 0.2 };
        nodes[`c${i}`] = { type: 'fm', freq: 440, ratio, index: `i${i}`, gain: `a${i}` };
        inputs.push({ node: `c${i}`, weight: level });
    });
    nodes.out = { type: 'mix', inputs, gain: 'e' };
    return {
        graph: { nodes, output: 'out' },
        params(m, v) {
            const p = {}, f = hz(m);
            o.pairs.forEach(([, index, , , die], i) => { p[`c${i}.freq`] = f; p[`i${i}.peak`] = index * mix(0.25, 1.5, v) * clamp(1.4 - (m - 48) / 60, 0.35, 1.5); p[`a${i}.decay`] = clamp(die * 2 ** ((60 - m) / 24), 0.05, 20); });
            return p;
        },
    };
}

/** Pipes and reeds that hold: sines at the drawbars' ratios. */
function pipes(o) {
    const db = new Array(16).fill(-120);
    for (const [h, level] of o.stops) db[h - 1] = level;
    const nodes = {
        e: { type: 'env', attack: o.attack || 0.02, decay: 0.01, sustain: 1, release: o.release || 0.09 },
        t: { type: 'partials', freq: 440, frames: [{ time: 0, db }] },
        t2: { type: 'partials', freq: 440, frames: [{ time: 0, db }] },
        n: { type: 'noise', color: 'pink', gain: 'ce' },
        ce: { type: 'env', attack: 0.002, decay: 0.05, sustain: 0.05, release: 0.03 },
        nf: { type: 'filter', mode: 'bandpass', input: 'n', cutoff: 1500, q: 1.5 },
    };
    nodes.out = { type: 'mix', inputs: ['t', { node: 't2', weight: o.second || 0.5 }, { node: 'nf', weight: o.chiff || 0.05 }], gain: 'e' };
    // Halved, so that a stop an octave below the key has a place.
    return { graph: { nodes, output: 'out' }, params: (m) => { const f = hz(m) / 2; return { 't.freq': f, 't2.freq': f * 2 ** ((o.beat || 3) / 1200), 'nf.cutoff': clamp(f * 8, 100, 12000) }; } };
}

// ---- the instruments ------------------------------------------------------------------------------------

const STRING_BODY = {
    violin: [[285, 6, 0.7], [460, 7, 0.9], [560, 7, 0.8], [1100, 4, 0.5], [2700, 2.2, 0.9]], viola: [[220, 6, 0.8], [350, 6, 0.9], [600, 5, 0.7], [1500, 3, 0.5], [2200, 2.2, 0.6]],
    cello: [[100, 5, 0.7], [175, 6, 0.8], [250, 5, 0.7], [500, 4, 0.6], [1500, 2.4, 0.5]], bass: [[65, 4, 0.8], [110, 5, 0.8], [220, 4, 0.6], [600, 3, 0.4]],
};
const bowed = (body, more) => sustained(Object.assign({ wave: 'saw', attack: 0.075, settle: 0.25, hold: 0.9, keep: 0.5, release: 0.14, noise: 0.035, body: STRING_BODY[body], dry: 0.45, vibrato: 5.6, depth: 16, bright: (m, v) => mix(1300, 6500, v) + hz(m) * 1.5 }, more));
const wind = (more) => sustained(Object.assign({ attack: 0.045, hold: 0.95, release: 0.07, depth: 9 }, more));
const brass = (more) => sustained(Object.assign({ wave: 'saw', attack: 0.04, settle: 0.15, hold: 0.88, keep: 0.45, bite: 0.9, release: 0.09, depth: 7, vibratoDelay: 0.4, noise: 0.012, q: 0.9 }, more));

const RECIPES = {
    piano: () => ringing({ partials: 22, at: 0.12, tilt: 0.55, stiff: 0.00035, damp: 0.11, pair: 0.45, spread: 0.9, contact: (m, v) => mix(0.0046, 0.0016, v) * 2 ** ((60 - m) / 40), ring: (m) => clamp(14 * 2 ** ((30 - m) / 19), 0.5, 15), release: (m) => (m > 88 ? 1.4 : mix(0.2, 0.1, (m - 30) / 58)), attackNoise: { decay: 0.03, cutoff: 420, level: 0.35 } }),
    'electric piano': () => fmPair({ pairs: [[1, 1.3, 1.2, 1, 5], [14, 0.6, 0.08, 0.13, 0.5], [2, 0.4, 0.5, 0.15, 2.5]], release: 0.14 }),
    harpsichord: () => ringing({ partials: 24, at: 0.09, tilt: 0.1, stiff: 0.00006, damp: 0.035, contact: () => 0.0004, ring: (m) => clamp(6 * 2 ** ((48 - m) / 20), 0.5, 7), release: () => 0.07, attackNoise: { decay: 0.008, cutoff: 3200, level: 0.12 } }),
    celesta: () => modal({ modes: [[1, 1, 1], [3.98, 0.35, 0.18], [9.3, 0.12, 0.08]], contact: (m, v) => mix(0.0014, 0.0007, v), ring: (m) => clamp(2.6 * 2 ** ((72 - m) / 24), 0.4, 4), release: () => 0.25 }),
    organ: () => pipes({ stops: [[1, -10], [2, 0], [4, -4], [6, -16], [8, -8], [12, -20], [16, -15]], attack: 0.03, release: 0.12, chiff: 0.08 }),
    accordion: () => sustained({ wave: 'square', width: 0.28, voices: [-7, 6], attack: 0.04, hold: 0.95, release: 0.06, depth: 0, noise: 0.008, bright: (m, v) => mix(1800, 5200, v), body: [[900, 1.5, 0.6], [2400, 2, 0.5]] }),
    guitar: () => ringing({ partials: 20, at: 0.22, tilt: 0.75, stiff: 0.00004, damp: 0.12, contact: (m, v) => mix(0.0024, 0.0011, v), ring: (m) => clamp(4.5 * 2 ** ((48 - m) / 22), 0.7, 6), release: () => 0.11, body: [[105, 5, 0.8], [205, 5, 0.6], [410, 4, 0.35]], attackNoise: { decay: 0.012, cutoff: 1500, level: 0.1 } }),
    'steel guitar': () => ringing({ partials: 24, at: 0.17, tilt: 0.4, stiff: 0.0001, damp: 0.055, contact: (m, v) => mix(0.0014, 0.0005, v), ring: (m) => clamp(7 * 2 ** ((48 - m) / 22), 0.9, 9), release: () => 0.12, body: [[110, 5, 0.7], [220, 5, 0.5], [2600, 2, 0.25]], attackNoise: { decay: 0.008, cutoff: 3000, level: 0.12 } }),
    'electric guitar': () => ringing({ partials: 20, at: 0.2, tilt: 0.5, stiff: 0.00008, damp: 0.07, drive: 0.9, contact: (m, v) => mix(0.0018, 0.0007, v), ring: (m) => clamp(8 * 2 ** ((48 - m) / 24), 1.2, 10), release: () => 0.1 }),
    'distorted guitar': () => ringing({ partials: 20, at: 0.2, tilt: 0.4, stiff: 0.00008, damp: 0.05, drive: 14, contact: () => 0.0008, ring: (m) => clamp(14 * 2 ** ((48 - m) / 30), 3, 16), release: () => 0.08 }),
    'bass guitar': () => ringing({ partials: 18, at: 0.18, tilt: 0.7, stiff: 0.00012, damp: 0.12, contact: (m, v) => mix(0.0036, 0.0014, v), ring: (m) => clamp(6 * 2 ** ((33 - m) / 24), 1, 8), release: () => 0.09, attackNoise: { decay: 0.012, cutoff: 900, level: 0.12 } }),
    banjo: () => ringing({ partials: 22, at: 0.14, tilt: 0.25, stiff: 0.00005, damp: 0.1, contact: () => 0.0005, ring: (m) => clamp(1.4 * 2 ** ((55 - m) / 24), 0.35, 2), release: () => 0.08, body: [[330, 4, 0.9], [780, 4, 0.7]] }),
    harp: () => ringing({ partials: 18, at: 0.4, tilt: 0.95, stiff: 0.00002, damp: 0.12, contact: (m, v) => mix(0.0026, 0.0012, v), ring: (m) => clamp(6 * 2 ** ((45 - m) / 20), 0.6, 9), release: (m) => clamp(1.6 - (m - 36) / 60, 0.4, 1.6), attackNoise: { decay: 0.01, cutoff: 1100, level: 0.07 } }),
    violin: () => bowed('violin'), viola: () => bowed('viola', { attack: 0.085 }), cello: () => bowed('cello', { attack: 0.09, vibrato: 5.1, bright: (m, v) => mix(900, 4500, v) + hz(m) * 2 }),
    'double bass': () => bowed('bass', { attack: 0.11, vibrato: 4.6, depth: 9, bright: (m, v) => mix(600, 2800, v) + hz(m) * 3 }),
    strings: () => bowed('viola', { voices: [-9, -3, 4, 10], attack: 0.13, release: 0.3, noise: 0.05, bright: (m, v) => mix(1500, 5500, v) + hz(m) }),
    pizzicato: () => ringing({ partials: 14, at: 0.27, tilt: 0.95, stiff: 0.00005, damp: 0.3, contact: (m, v) => mix(0.003, 0.0014, v), ring: (m) => clamp(1.1 * 2 ** ((55 - m) / 20), 0.2, 2), release: () => 0.25, body: [[280, 5, 0.7], [520, 5, 0.5]] }),
    trumpet: () => brass({ bright: (m, v) => mix(900, 6800, v) + hz(m), body: [[1200, 1.6, 0.6], [2400, 1.8, 0.5]] }),
    trombone: () => brass({ attack: 0.05, bright: (m, v) => mix(600, 4200, v) + hz(m), body: [[600, 1.6, 0.7], [1500, 1.8, 0.35]] }),
    tuba: () => brass({ attack: 0.06, bright: (m, v) => mix(300, 1500, v) + hz(m) * 1.5, body: [[250, 1.5, 0.8]] }),
    horn: () => brass({ attack: 0.06, bright: (m, v) => mix(450, 2600, v) + hz(m) * 0.8, body: [[340, 1.6, 0.8], [750, 2, 0.4]], depth: 3 }),
    flute: () => wind({ db: [0, -9, -17, -27, -34, -42, -48, -54], attack: 0.055, noise: 0.16, noiseQ: 2.5, noiseAt: (f) => f * 2, vibrato: 5.2, depth: 11, bright: (m, v) => mix(1800, 7000, v) }),
    piccolo: () => wind({ db: [0, -14, -24, -36, -44], attack: 0.035, noise: 0.12, noiseQ: 2, noiseAt: (f) => f * 1.5, bright: (m, v) => mix(4000, 12000, v) }),
    recorder: () => wind({ db: [0, -22, -14, -34, -30, -44], attack: 0.025, noise: 0.1, noiseQ: 2, noiseAt: (f) => f * 2, depth: 4, bright: () => 7000 }),
    oboe: () => wind({ db: [-9, -4, 0, -2, -8, -14, -17, -20, -23, -26, -30, -34, -37, -40, -44, -48], attack: 0.03, noise: 0.015, bright: (m, v) => mix(2600, 8500, v), body: [[1050, 2.5, 0.7], [2900, 3, 0.4]], dry: 0.7 }),
    'english horn': () => wind({ db: [-6, 0, -1, -6, -11, -17, -21, -25, -28, -32, -36, -40], attack: 0.035, noise: 0.015, bright: (m, v) => mix(1800, 5500, v), body: [[930, 2.5, 0.7], [2300, 3, 0.2]], dry: 0.7 }),
    clarinet: () => wind({ db: [0, -32, -7, -30, -14, -26, -19, -24, -24, -27, -30, -32, -35, -38], attack: 0.035, noise: 0.02, depth: 2, bright: (m, v) => mix(1200, 6200, v) + hz(m) }),
    'bass clarinet': () => wind({ db: [0, -30, -5, -28, -9, -24, -13, -22, -17, -22, -21, -24, -27, -30], attack: 0.045, noise: 0.025, depth: 2, bright: (m, v) => mix(700, 3400, v) + hz(m) }),
    bassoon: () => wind({ db: [-10, -4, 0, -1, -4, -8, -13, -15, -18, -20, -22, -25, -29, -32, -35, -38], attack: 0.04, noise: 0.02, depth: 5, bright: (m, v) => mix(900, 3600, v) + hz(m), body: [[480, 3, 0.9], [1200, 3, 0.35]], dry: 0.6 }),
    sax: () => wind({ db: [-2, 0, -3, -5, -8, -10, -13, -15, -18, -20, -23, -26, -28, -31, -34, -36], attack: 0.035, noise: 0.05, noiseAt: (f) => f * 5, vibrato: 5.2, depth: 13, bright: (m, v) => mix(1300, 7000, v) + hz(m), body: [[620, 2, 0.5], [1500, 2, 0.5], [2900, 2.5, 0.3]], dry: 0.7 }),
    glockenspiel: () => modal({ modes: [[1, 1, 1], [2.76, 0.6, 0.35], [5.4, 0.3, 0.18], [8.93, 0.15, 0.08]], contact: () => 0.0003, ring: (m) => clamp(3.4 * 2 ** ((84 - m) / 24), 0.8, 5), release: () => 1.5, knock: 0.004 }),
    vibraphone: () => modal({ modes: [[1, 1, 1], [3.984, 0.35, 0.22], [10.1, 0.08, 0.06]], contact: (m, v) => mix(0.0028, 0.0011, v), ring: (m) => clamp(7 * 2 ** ((60 - m) / 24), 1.5, 9), release: () => 0.25, motor: 5.2 }),
    marimba: () => modal({ modes: [[1, 1, 1], [3.932, 0.22, 0.3], [9.24, 0.07, 0.12]], contact: (m, v) => mix(0.0032, 0.0014, v), ring: (m) => clamp(1.5 * 2 ** ((48 - m) / 17), 0.12, 2.4), release: () => 0.6, knock: 0.03 }),
    xylophone: () => modal({ modes: [[1, 1, 1], [3, 0.45, 0.45], [6.1, 0.2, 0.25], [9.9, 0.1, 0.1]], contact: () => 0.0005, ring: (m) => clamp(0.8 * 2 ** ((66 - m) / 20), 0.12, 1), release: () => 0.5, knock: 0.03 }),
    'tubular bells': () => modal({ modes: [[0.5, 0.8, 0.25], [1, 1, 0.9], [1.5, 0.8, 0.7], [2, 0.7, 0.8], [2.61, 0.5, 0.45], [3.3, 0.35, 0.3], [4.05, 0.25, 0.2]], contact: (m, v) => mix(0.0018, 0.0008, v), ring: () => 6, release: () => 1.6 }),
    timpani: () => modal({ modes: [[1, 1, 1], [1.504, 0.9, 0.7], [1.742, 0.3, 0.25], [2, 0.7, 0.45], [2.494, 0.45, 0.25], [2.98, 0.3, 0.15]], contact: (m, v) => mix(0.009, 0.004, v), ring: (m) => clamp(2.2 * 2 ** ((45 - m) / 24), 1, 3), release: () => 0.5, knock: 0.05 }),
    voice: () => sung({ singers: 1, vowel: 'a' }), choir: () => sung({ singers: 4, vowel: 'a', attack: 0.16 }),
    lead: () => sustained({ voices: [-5, 5], attack: 0.006, hold: 0.8, release: 0.08, depth: 8, bite: 1, noise: 0.001, bright: (m, v) => mix(1200, 7000, v), q: 1.4 }),
    pad: () => sustained({ voices: [-11, -4, 5, 12], attack: 0.5, settle: 1.5, hold: 0.9, release: 0.9, depth: 4, noise: 0.004, bright: (m, v) => mix(700, 3200, v) }),
    'synth bass': () => sustained({ wave: 'square', voices: [-4, 4], attack: 0.004, settle: 0.22, hold: 0.7, keep: 0.1, bite: 3, release: 0.06, depth: 0, noise: 0.001, q: 2, bright: (m, v) => mix(220, 900, v) }),
};
const SAME = { recorder: 'recorder', 'clarinet in a': 'clarinet', contrabassoon: 'bassoon', 'soprano sax': 'sax', 'alto sax': 'sax', 'tenor sax': 'sax', 'baritone sax': 'sax', 'trumpet in c': 'trumpet', 'bass trombone': 'trombone', soprano: 'voice', alto: 'voice', tenor: 'voice', bass: 'voice' };

// ---- drums ------------------------------------------------------------------------------------------------------

const hit = (decay, more) => Object.assign({ type: 'env', attack: 0.0005, decay, sustain: 0, release: 0.05 }, more);
function skin(from, to, bend, decay, noise, noiseDecay, cutoff) {
    return { layers: {
        head: { nodes: { sw: { type: 'sweep', from, to, time: bend }, o: { type: 'osc', wave: 'sine', freq: 'sw', gain: 'e' }, e: hit({ value: decay, jitter: 0.05 }), sh: { type: 'shaper', mode: 'tanh', input: 'o', drive: 1.6 } }, output: 'sh' },
        stick: { gain: noise, nodes: { n: { type: 'noise', color: 'white', gain: 'ne' }, ne: hit(noiseDecay), nf: { type: 'filter', mode: 'bandpass', input: 'n', cutoff: { value: cutoff, jitter: 0.06 }, q: 0.7 } }, output: 'nf' },
    } };
}
function metal(decay, low, tone, ring) {
    const nodes = { n: { type: 'noise', color: 'white' }, e: hit({ value: decay, jitter: 0.06 }), k: { type: 'impulses', shape: 'decay', rate: 0, length: 0.002 } };
    nodes.res = { type: 'resonator', input: 'k', freq: tone, modes: [1, 1.34, 1.79, 2.21, 2.77, 3.42, 4.1, 5.3].map((ratio, i) => ({ ratio, decay: decay * (1 - i * 0.08), gain: ring * (0.12 - i * 0.008) })) };
    nodes.m = { type: 'mix', inputs: [{ node: 'n', weight: 0.5 }, { node: 'res', weight: 1 }] };
    nodes.hp = { type: 'filter', mode: 'highpass', input: 'm', cutoff: { value: low, jitter: 0.03 }, q: 0.7, gain: 'e' };
    return { nodes, output: 'hp' };
}
function snare(tone, decay, noise) {
    return { layers: {
        head: { gain: 0.7, nodes: { k: { type: 'impulses', shape: 'hann', rate: 0, length: 0.0012 }, r: { type: 'resonator', input: 'k', freq: { value: tone, jitter: 0.01 }, modes: [{ ratio: 1, decay: 0.16, gain: 0.06 }, { ratio: 1.59, decay: 0.12, gain: 0.05 }, { ratio: 2.3, decay: 0.08, gain: 0.03 }] }, e: hit(0.3), o: { type: 'mix', inputs: ['r'], gain: 'e' } }, output: 'o' },
        wires: { gain: noise, nodes: { n: { type: 'noise', color: 'white', gain: 'ne' }, ne: hit({ value: decay, jitter: 0.06 }), hp: { type: 'filter', mode: 'highpass', input: 'n', cutoff: 1300, q: 0.7 }, lp: { type: 'filter', mode: 'lowpass', input: 'hp', cutoff: 9500, q: 0.7 } }, output: 'lp' },
    } };
}
function struck(freq, modes, decay) {
    return { nodes: { k: { type: 'impulses', shape: 'hann', rate: 0, length: 0.0006 }, r: { type: 'resonator', input: 'k', freq, modes: modes.map(([ratio, gain]) => ({ ratio, decay, gain })) }, e: hit(decay * 1.4), o: { type: 'mix', inputs: ['r'], gain: 'e' } }, output: 'o' };
}
const CLAP = { layers: { a: clapAt(0, 0.012), b: clapAt(0.011, 0.012), c: clapAt(0.023, 0.13) } };
function clapAt(offset, decay) { return { offset, nodes: { n: { type: 'noise', color: 'white', gain: 'e' }, e: hit(decay), f: { type: 'filter', mode: 'bandpass', input: 'n', cutoff: 1250, q: 1.4 } }, output: 'f' }; }

// GM key: [graph, how loud beside the others, where it stands]
const DRUM_KIT = {
    35: [() => skin(110, 42, 0.05, 0.42, 0.12, 0.008, 2200), 1.5, 0], 36: [() => skin(140, 50, 0.045, 0.34, 0.2, 0.008, 3000), 1.5, 0], 37: [() => struck(1650, [[1, 0.5], [1.52, 0.3], [2.4, 0.2]], 0.05), 0.6, -0.1],
    38: [() => snare(185, 0.19, 0.55), 1.15, -0.05], 39: [() => CLAP, 0.8, 0.1], 40: [() => snare(230, 0.14, 0.5), 1.1, -0.05], 41: [() => skin(120, 72, 0.09, 0.55, 0.08, 0.01, 1500), 1.1, 0.45], 42: [() => metal(0.07, 7200, 3300, 0.7), 0.42, -0.35],
    43: [() => skin(140, 86, 0.09, 0.5, 0.08, 0.01, 1600), 1.1, 0.4], 44: [() => metal(0.055, 6000, 2900, 0.6), 0.36, -0.35], 45: [() => skin(170, 108, 0.08, 0.45, 0.08, 0.01, 1800), 1.05, 0.2], 46: [() => metal(0.6, 6500, 3300, 0.7), 0.42, -0.35],
    47: [() => skin(205, 132, 0.08, 0.4, 0.08, 0.01, 1900), 1.05, 0.05], 48: [() => skin(245, 162, 0.07, 0.36, 0.08, 0.01, 2100), 1, -0.15], 49: [() => metal(1.9, 3600, 2100, 0.8), 0.62, -0.4], 50: [() => skin(290, 196, 0.07, 0.32, 0.08, 0.01, 2300), 1, -0.25],
    51: [() => metal(1.1, 5200, 2700, 2.6), 0.4, 0.4], 52: [() => metal(1.2, 2600, 1500, 1.2), 0.6, 0.5], 53: [() => struck(3300, [[1, 0.5], [1.49, 0.35], [2.13, 0.2]], 0.9), 0.45, 0.4], 54: [() => metal(0.16, 7800, 4400, 1.8), 0.4, 0.2],
    55: [() => metal(0.8, 4600, 2600, 0.8), 0.55, -0.2], 56: [() => struck(562, [[1, 0.5], [1.5, 0.5], [2.6, 0.12]], 0.24), 0.5, 0.15], 57: [() => metal(1.6, 4000, 2400, 0.8), 0.6, 0.45], 59: [() => metal(1, 5600, 3000, 2.2), 0.4, 0.45],
    69: [() => metal(0.05, 5200, 5200, 0.1), 0.35, -0.2], 70: [() => metal(0.04, 6200, 6200, 0.1), 0.35, 0.25], 75: [() => struck(2500, [[1, 0.6], [2.02, 0.15]], 0.06), 0.6, 0.2], 76: [() => struck(1150, [[1, 0.6], [2.3, 0.2]], 0.05), 0.6, 0.2],
    77: [() => struck(850, [[1, 0.6], [2.3, 0.2]], 0.06), 0.6, 0.2], 80: [() => struck(3900, [[1, 0.5], [2.7, 0.3]], 0.06), 0.4, 0.3], 81: [() => struck(3900, [[1, 0.5], [2.7, 0.3]], 1.6), 0.4, 0.3],
};
const DRUM_NEAR = { 58: 55, 60: 48, 61: 45, 62: 48, 63: 48, 64: 45, 65: 50, 66: 47, 67: 56, 68: 56, 71: 81, 72: 81, 73: 37, 74: 37, 78: 48, 79: 45 };

// ---- as something to play --------------------------------------------------------------------------------------------

const TARGET = 0.085;

/** An instrument made of a synthesis graph: `params(midi, loudness 0..1, seconds)` gives a note's parameters. */
class SynthInstrument {
    constructor(name, recipe, options) {
        this.name = name;
        this.recipe = recipe;
        this.range = (options && options.range) || [36, 84];
        this.gain = (options && options.gain) || 1;
        this.graph = null;
        this.levels = null;
    }
    ready() {
        if (this.graph) return;
        this.graph = K.graph(JSON.stringify(this.recipe.graph));
        // Every key to one loudness: five are heard, the rest lie between.
        const [low, high] = this.range;
        this.levels = [0, 1, 2, 3, 4].map((i) => {
            const m = Math.round(low + (high - low) * i / 4);
            const level = this.graph.level(JSON.stringify(this.recipe.params(m, 0.6, 1)), 1, 0.6);
            return [m, level > 1e-7 ? clamp(TARGET / level, 1e-4, 1000) : 1];
        });
    }
    note(midi, velocity, seconds) {
        this.ready();
        const v = clamp(velocity / 127, 0.01, 1), l = this.levels;
        let i = 0;
        while (i < 3 && midi > l[i + 1][0]) i++;
        const [m0, g0] = l[i], [m1, g1] = l[i + 1], t = clamp((midi - m0) / (m1 - m0 || 1), 0, 1);
        const even = g0 * (g1 / g0) ** t;
        return { graph: this.graph, params: JSON.stringify(this.recipe.params(midi, v, seconds)), gain: even * this.gain * (v / 0.6) ** 1.7, pan: 0 };
    }
}

class DrumKit {
    constructor() { this.name = 'drums'; this.made = new Map(); }
    ready() {}
    note(midi, velocity) {
        const key = DRUM_KIT[midi] ? midi : DRUM_NEAR[midi] || 38;
        let d = this.made.get(key);
        if (!d) {
            const graph = K.graph(JSON.stringify(DRUM_KIT[key][0]()));
            const level = graph.level('', 1, 0.3);
            this.made.set(key, d = { graph, gain: DRUM_KIT[key][1] * clamp(TARGET * 1.6 / Math.max(level, 1e-6), 1e-4, 200) });
        }
        const v = clamp(velocity / 127, 0.01, 1);
        return { graph: d.graph, params: '', gain: d.gain * (v / 0.6) ** 1.7, pan: DRUM_KIT[key][2], oneShot: true, cuts: key === 42 || key === 44 ? 46 : 0, key };
    }
}

const builtIn = new Map();
/** The built-in instrument for a name or a General MIDI program. */
function builtInInstrument(name) {
    const info = typeof name === 'number' ? K.instrumentOfProgram(name) : K.instrumentNamed(name);
    const id = RECIPES[name] ? name : info ? info.name : null;
    if (!id) throw new RangeError(`bro.score: there is no instrument '${name}'`);
    if (!builtIn.has(id)) {
        const recipe = RECIPES[id] || RECIPES[SAME[id]];
        const quiet = { choir: 0.8, strings: 0.8, pad: 0.6, lead: 0.7, 'distorted guitar': 0.55, organ: 0.7, accordion: 0.7 }[id];
        builtIn.set(id, id === 'drums' ? new DrumKit() : new SynthInstrument(id, recipe(), { range: info ? info.easy : [43, 88], gain: quiet }));
    }
    return builtIn.get(id);
}

/** A program's own: {name, graph, params(midi, loudness, seconds) or freq: 'o.freq', range, gain}. */
function synthInstrument(o) {
    if (!o || !o.graph) throw new TypeError('bro.score: an instrument needs a synthesis graph');
    const names = o.freq === undefined ? [] : [].concat(o.freq);
    if (!names.length && typeof o.params !== 'function') throw new TypeError("bro.score: say which parameter is the pitch (freq: 'osc.freq') or give params(midi, loudness, seconds)");
    const params = (m, v, seconds) => { const p = {}; for (const n of names) p[n] = hz(m); return Object.assign(p, o.params ? o.params(m, v, seconds) : null); };
    const i = new SynthInstrument(o.name || 'instrument', { graph: o.graph, params }, o);
    i.ready();
    return i;
}

Object.assign(K, { builtInInstrument, synthInstrument, SynthInstrument, DrumKit, BUILT_IN: Object.keys(RECIPES).concat(Object.keys(SAME), 'drums').filter((n, i, a) => a.indexOf(n) === i) });
})();
