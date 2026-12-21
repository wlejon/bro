// tape.audioPerceptualLoss measures each Bark band over all of its width:
//   1. Two noises of one spectrum are near to each other, and far from the same noise with its top
//      (above 3 kHz) taken away: a band's power is the power of every bin in it, not one bin's.
//   2. A tone is heard wherever it falls in a band: moved half a band, it is still near itself, and
//      far from silence.
//   3. Its gradient matches finite differences (the levels of a low and a high noise, mixed).
const T = bro.tensor;
T.init();
const dev = T.defaultDevice ? T.defaultDevice() : 'cpu';
const SR = 24000, N = 8192;
const makeT = (arr, rows, cols) => { const t = T.createTensor(rows, cols); t.upload(Float32Array.from(arr)); return t; };
const noise = (seed) => { let a = seed >>> 0; return Float32Array.from({ length: N }, () => { a = (Math.imul(a, 1664525) + 1013904223) >>> 0; return 0.3 * (a / 4294967296 - 0.5); }); };
// A one-pole lowpass at `hz`, run twice; and what it leaves out.
const low = (x, hz) => { const k = 1 - Math.exp(-2 * Math.PI * hz / SR), y = Float32Array.from(x); for (let pass = 0; pass < 2; pass++) { let s = 0; for (let i = 0; i < N; i++) { s += k * (y[i] - s); y[i] = s; } } return y; };
const high = (x, hz) => { const l = low(x, hz); return x.map((v, i) => v - l[i]); };
const loss = (a, b) => { const tp = T.createTape(); tp.begin(); return tp.audioPerceptualLoss(makeT(a, N, 1), makeT(b, N, 1), { sampleRate: SR }); };

{
    const a = noise(1), b = noise(2), dark = low(noise(2), 3000);
    const same = loss(a, b), apart = loss(a, dark);
    assert(same < 0.25 * apart, `noises of one spectrum are near (${same.toFixed(4)}), the noise without its top far (${apart.toFixed(4)})`);
    console.log(`  [PASS] bands over their width (${dev}): same spectrum ${same.toFixed(4)}, top taken away ${apart.toFixed(4)}`);
}
{
    const tone = (hz) => Float32Array.from({ length: N }, (_, i) => 0.2 * Math.sin(2 * Math.PI * hz * i / SR));
    const quiet = Float32Array.from(noise(3), (v) => 1e-4 * v);
    // (Bark bands near 2 kHz are about 250 Hz wide.)
    const moved = loss(tone(2000), tone(2110)), gone = loss(tone(2000), quiet);
    assert(moved < 0.2 * gone, `a tone moved within its band is near itself (${moved.toFixed(4)}), far from silence (${gone.toFixed(4)})`);
    console.log(`  [PASS] a tone anywhere in a band: moved ${moved.toFixed(4)}, against silence ${gone.toFixed(4)}`);
}
{
    const lo = low(noise(4), 800), hi = high(noise(5), 4000), tlo = low(noise(6), 800), thi = high(noise(7), 4000);
    const target = makeT(tlo.map((v, i) => 0.5 * v + 0.2 * thi[i]), N, 1);
    const basis = makeT(Float32Array.from({ length: 2 * N }, (_, k) => (k % 2 ? hi[k >> 1] : lo[k >> 1])), N, 2);
    const at = (g) => { const tp = T.createTape(); tp.begin(); return tp.audioPerceptualLoss(tp.matmul(basis, makeT(g, 2, 1)), target, { sampleRate: SR }); };
    const g0 = [1.3, 0.6], tape = T.createTape(), p = tape.param(makeT(g0, 2, 1));
    tape.begin(); tape.audioPerceptualLoss(tape.matmul(basis, p), target, { sampleRate: SR }); tape.backward();
    const g = Array.from(tape.gradOf(p).download());
    for (let i = 0; i < 2; i++) {
        const e = 1e-2, up = g0.slice(), dn = g0.slice(); up[i] += e; dn[i] -= e;
        const fd = (at(up) - at(dn)) / (2 * e), rel = Math.abs(g[i] - fd) / Math.max(Math.abs(g[i]), Math.abs(fd), 1e-6);
        assert(rel < 0.03, `level ${i}: gradient ${g[i].toFixed(5)}, finite difference ${fd.toFixed(5)}`);
    }
    console.log(`  [PASS] gradient matches finite differences: ${g.map((v) => v.toFixed(4)).join(', ')}`);
}
