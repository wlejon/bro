// SynthGraph's voice node (docs/audio-synth-graph-api.js): a glottal source
// through four formants, judged by bro.ear.quality: it sounds at its pitch
// without folding back, its vowels and throat settings move the spectrum
// the way a throat's do, `sub` sounds the octave below, and breath adds
// aperiodic sound. No playback.

const render = (v, secs = 0.8, sampleRate) => new SynthGraph({
    nodes: { v: { type: 'voice', ...v, gain: 'e' }, e: { type: 'env', attack: 0.03, decay: secs, sustain: 0, release: 0.05 } },
    output: 'v',
}).render({ seed: 1, ...(sampleRate ? { sampleRate } : {}) });
const quality = (v, sampleRate) => bro.ear.quality(render(v, 0.8, sampleRate));
const dry = { breath: 0, jitter: 0, shimmer: 0 };

// A dry voice: at its pitch, periodic, nothing folded back (as periodic at
// 48 kHz as at 192, and nothing on the fold-back grid of a steady pitch).
for (const freq of [110, 440]) {
    const q = quality({ ...dry, freq, open: 0.35 });
    const hi = quality({ ...dry, freq, open: 0.35 }, 192000);
    console.log(`dry ${freq} Hz: f0 ${q.f0Hz.toFixed(1)}, hnr ${q.hnrDb.toFixed(1)}/${hi.hnrDb.toFixed(1)} dB, alias ${q.aliasDb}, ${q.text}`);
    assert(Math.abs(q.f0Hz - freq) < freq * 0.01, `a ${freq} Hz voice reads its pitch (${q.f0Hz})`);
    assert(q.hnrDb >= hi.hnrDb - 0.5 && q.noisePercent < 2, `a dry ${freq} Hz voice is as periodic at 48 kHz as at 192 (${q.hnrDb} vs ${hi.hnrDb})`);
    assert(q.aliasDb === null || q.aliasDb < -60, `a dry ${freq} Hz voice folds nothing back (${q.aliasDb})`);
}

// Vowels: /i/ (F2 2290) carries more presence than /u/ (F2 870); a pressed
// throat more than a lax one; a larger throat (tract 0.6) less.
{
    const i = quality({ ...dry, vowel: 'i' }), u = quality({ ...dry, vowel: 'u' });
    console.log(`presence: i ${i.bands.presenceDb.toFixed(1)}, u ${u.bands.presenceDb.toFixed(1)} dB`);
    assert(i.bands.presenceDb > u.bands.presenceDb + 10, '/i/ is far brighter than /u/');
    const pressed = quality({ ...dry, vowel: 'a', open: 0.35 }), lax = quality({ ...dry, vowel: 'a', open: 0.85 });
    console.log(`presence: pressed ${pressed.bands.presenceDb.toFixed(1)}, lax ${lax.bands.presenceDb.toFixed(1)} dB`);
    assert(pressed.bands.presenceDb > lax.bands.presenceDb + 6, 'a pressed throat is brighter than a lax one');
    const big = quality({ ...dry, vowel: 'a', tract: 0.6 }), man = quality({ ...dry, vowel: 'a' });
    assert(big.bands.presenceDb < man.bands.presenceDb - 3, 'a larger throat is darker');
}

// sub 1: alternate periods silent, the pitch an octave down.
{
    const q = quality({ ...dry, freq: 200, sub: 1 });
    console.log(`sub 1 at 200 Hz: f0 ${q.f0Hz.toFixed(1)}`);
    assert(Math.abs(q.f0Hz - 100) < 2, `sub 1 sounds the octave below (${q.f0Hz})`);
}

// Breath: aperiodic sound grows with it.
{
    const none = quality({ ...dry }), some = quality({ ...dry, breath: 1 });
    console.log(`breath 0: ${none.noisePercent.toFixed(0)}% aperiodic, breath 1: ${some.noisePercent.toFixed(0)}%`);
    assert(some.noisePercent > none.noisePercent + 10, 'breath adds aperiodic sound');
}

// A wired first formant (a jaw opening) and pitch glide render, deterministically.
{
    const g = new SynthGraph({
        nodes: {
            p: { type: 'sweep', from: 90, to: 150, time: 0.4 },
            j: { type: 'sweep', from: 400, to: 800, time: 0.3 },
            v: { type: 'voice', vowel: 'a', freq: 'p', f1: 'j', sub: 0.4, breath: 0.3, gain: 'e' },
            e: { type: 'env', attack: 0.05, decay: 0.6, sustain: 0, release: 0.05 },
        }, output: 'v',
    });
    const a = g.render({ seed: 3 }).getChannelData(0), b = g.render({ seed: 3 }).getChannelData(0);
    let same = a.length === b.length, peak = 0;
    for (let k = 0; k < a.length; k++) { same = same && a[k] === b[k]; peak = Math.max(peak, Math.abs(a[k])); }
    assert(same && peak > 0.05 && peak < 4, `a gliding voice renders the same every time, at a sane level (${peak})`);
}

console.log('test_synth_voice: ok');
