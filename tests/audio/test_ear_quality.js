// bro.ear.quality (docs/ear-api.js): what is wrong with a sound, from the
// signal alone, on clips made here with known faults; and the SynthGraph
// shaper's anti-aliasing, judged by it: a bright saw driven hard through the
// shaper carries far less inharmonic hash than the same curve applied
// sample by sample. No playback.

assert(typeof bro.ear.quality === 'function', 'bro.ear.quality is installed');

const sr = 48000;
const clip = (fn, secs = 1) => {
    const s = new Float32Array(Math.floor(secs * sr));
    for (let i = 0; i < s.length; i++) s[i] = fn(i / sr, i);
    return { samples: s, sampleRate: sr };
};
const has = (q, word) => q.verdicts.some((v) => v.startsWith(word));

// A sine: pitched, without a fault (and dull: nothing above its one partial).
{
    const q = bro.ear.quality(clip((t) => 0.5 * Math.sin(2 * Math.PI * 220 * t)));
    console.log(`sine: ${q.text}; hnr ${q.hnrDb.toFixed(1)} dB, f0 ${q.f0Hz.toFixed(1)}, alias ${q.aliasDb}`);
    assert(q.verdicts.length === 1 && has(q, 'dull'), `a 220 Hz sine has no fault, only dullness (${q.text})`);
    assert(Math.abs(q.f0Hz - 220) < 2, `a 220 Hz sine reads its pitch (${q.f0Hz})`);
    assert(q.hnrDb > 20 && q.voicedPercent > 95, 'a sine is periodic through and through');
}

// A naive saw (no band-limiting): its harmonics past Nyquist fold back.
{
    const q = bro.ear.quality(clip((t) => 0.5 * (2 * ((1250 * t) % 1) - 1)));
    console.log(`naive saw: ${q.text}`);
    assert(has(q, 'aliased'), `a naive 1250 Hz saw reads aliased (${q.text})`);
}

// A pitched tone with inharmonic partials over it (at 7.37 and 11.71 times
// its pitch, -15 dB) and a little noise: partials off the harmonic grid are
// not fold-back.
{
    let seed = 3;
    const q = bro.ear.quality(clip((t) => {
        seed = (seed * 1103515245 + 12345) % 2147483648;
        let v = 0;
        for (let h = 1; h <= 12; h++) v += Math.sin(2 * Math.PI * 350 * h * t) / h;
        return 0.2 * v + 0.05 * Math.sin(2 * Math.PI * 350 * 7.37 * t) + 0.04 * Math.sin(2 * Math.PI * 350 * 11.71 * t) + 0.01 * (seed / 1073741824 - 1);
    }));
    console.log(`inharmonic: ${q.text}; alias ${q.aliasDb} dB (${q.aliasContrastDb} over control), ${q.steadyFrames} steady frames, voiced ${q.voicedPercent}%, f0 ${q.f0Hz}, periodicity ${q.periodicity}`);
    assert(q.steadyFrames > 0, 'the bell-like tone is judged for aliasing');
    assert(Math.abs(q.f0Hz - 350) < 3, `its pitch reads 350 Hz, not an octave under (${q.f0Hz})`);
    assert(!has(q, 'aliased'), `inharmonic partials are not aliasing (${q.text})`);
}

// White noise: aperiodic.
{
    let seed = 1;
    const q = bro.ear.quality(clip(() => { seed = (seed * 1103515245 + 12345) % 2147483648; return 0.3 * (seed / 1073741824 - 1); }));
    console.log(`noise: ${q.text}`);
    assert(has(q, 'noisy') && q.noisePercent > 60, `white noise reads noisy (${q.text})`);
}

// A sine driven past full scale and cut off: clipped, flat-topped.
{
    const q = bro.ear.quality(clip((t) => Math.max(-1, Math.min(1, 2 * Math.sin(2 * Math.PI * 110 * t)))));
    console.log(`clipped: ${q.text}`);
    assert(has(q, 'clipped') && has(q, 'flat-topped'), `a hard-clipped sine reads clipped (${q.text})`);
}

// A quiet sine with a one-sample spike: a click, where it is.
{
    const q = bro.ear.quality(clip((t, i) => 0.2 * Math.sin(2 * Math.PI * 330 * t) + (i === 24000 ? 0.6 : 0)));
    console.log(`click: ${q.text}`);
    assert(q.clickTimes.length === 1 && Math.abs(q.clickTimes[0] - 0.5) < 0.001, `the spike reads as one click at 0.5 s (${q.clickTimes})`);
}

// The shaper: a 900 Hz band-limited saw driven 4x into the tanh curve.
{
    const graph = new SynthGraph({
        duration: 1,
        layers: { a: { nodes: { o: { type: 'osc', wave: 'saw', freq: 900 }, d: { type: 'shaper', mode: 'tanh', input: 'o', drive: 4 } }, output: 'd' } },
    });
    const shaped = graph.render({ seed: 1 });
    const qs = bro.ear.quality(shaped);
    // The same curve, sample by sample, on the same saw.
    const plain = new SynthGraph({ duration: 1, layers: { a: { nodes: { o: { type: 'osc', wave: 'saw', freq: 900 } }, output: 'o' } } }).render({ seed: 1 });
    const x = plain.getChannelData(0), naive = new Float32Array(x.length);
    for (let i = 0; i < x.length; i++) {
        const c = Math.max(-3, Math.min(3, 4 * x[i])), c2 = c * c;
        naive[i] = c * (c2 + 27) / (c2 * 9 + 27);
    }
    const qn = bro.ear.quality({ samples: naive, sampleRate: plain.sampleRate });
    const qp = bro.ear.quality(plain);
    const show = (q) => `${q.aliasDb.toFixed(1)} dB (${q.aliasContrastDb.toFixed(1)} over control, spread ${q.aliasSpread.toFixed(2)})`;
    console.log(`shaper: anti-aliased ${show(qs)}, naive ${show(qn)}, the saw undriven ${show(qp)}`);
    assert(qn.aliasDb - qs.aliasDb > 10, `the shaper folds back at least 10 dB less than the naive curve (${qs.aliasDb.toFixed(1)} vs ${qn.aliasDb.toFixed(1)})`);
    // The saw's own band-limiting (a four-point BLEP) keeps a bright saw's fold-back under -55 dB.
    assert(qp.aliasDb < -55, `a 900 Hz saw folds back under -55 dB (${qp.aliasDb.toFixed(1)})`);
}

console.log('test_ear_quality: ok');
