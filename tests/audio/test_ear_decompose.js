// bro.ear.decompose on graphs whose parts are known: a voice's pitch and
// resonances, a noise band's centre, a gated noise's flutter, and the two
// side by side; and the graph it returns renders and reproduces the voice
// and the band near their ceilings.

function render(desc, seed = 3) {
    const c = new SynthGraph(desc).render({ seed });
    return { samples: c.getChannelData(0), sampleRate: c.sampleRate };
}
const amp = (id) => ({ [id]: { type: "env", start: 0, segments: [{ time: 0.05, level: 1, curve: "linear" }, { time: 1.0, level: 0.8, curve: "linear" }, { time: 0.3, level: 0, curve: "decay" }] } });
const voice = { v: { nodes: { p: { type: "sweep", from: 110, to: 160, time: 1 }, vo: { type: "voice", vowel: "a", freq: "p", breath: 0.02, jitter: 0.002, shimmer: 0.01 }, ...amp("e"), o: { type: "mul", a: "vo", b: "e" } }, output: "o" } };
const hiss = { n: { nodes: { w: { type: "noise", color: "white" }, f: { type: "filter", mode: "bandpass", input: "w", cutoff: 1000, q: 4 }, ...amp("e2"), o2: { type: "mul", a: "f", b: "e2" } }, output: "o2" } };
const rasp = { r: { nodes: { w3: { type: "noise", color: "pink" }, g: { type: "impulses", shape: "hann", rate: 30, jitter: 0.8, length: 0.02, ampJitter: 0.5 }, m: { type: "mul", a: "w3", b: "g" }, ...amp("e3"), o3: { type: "mul", a: "m", b: "e3" } }, output: "o3" } };

const part = (d, kind) => d.parts.find((p) => p.kind === kind);
const near = (list, hz, tol) => list.some((r) => Math.abs(Math.log2(r.hz / hz)) < tol);

{
    const d = bro.ear.decompose(render({ layers: voice }));
    console.log(`voice: ${d.text}`);
    const h = part(d, "harmonic");
    assert(h && h.energyShare > 0.9, `a voice is harmonic (${d.text})`);
    assert(Math.abs(h.f0MinHz - 110) < 8 && Math.abs(h.f0MaxHz - 160) < 8, `its pitch spans 110..160 Hz (${h.f0MinHz.toFixed(0)}..${h.f0MaxHz.toFixed(0)})`);
    assert(near(h.resonances, 730, 0.15), "its first resonance is the vowel's (730 Hz)");
    assert(near(h.resonances, 2440, 0.15), "its third resonance is the vowel's (2440 Hz)");
    assert(d.explained > 0.9, `its graph reproduces what the ear hears of it (${(100 * d.explained).toFixed(0)}%; two seeds 99%)`);
    assert(d.graph && d.graph.layers.h && d.graph.layers.h.nodes.h_o.type === "partials", "the graph has a partials layer");
    const again = new SynthGraph(d.graph).render({ seed: 1 });
    assert(again.length > 0.9 * d.resynthesis.samples.length, "the returned graph renders");
}
{
    const d = bro.ear.decompose(render({ layers: hiss }));
    console.log(`hiss: ${d.text}`);
    const n = part(d, "noise");
    assert(n && n.energyShare > 0.85, `a noise band is noise, not a pitch (${d.text})`);
    assert(near(n.resonances, 1000, 0.1), "its resonance is the band's centre (1 kHz)");
    // Two renders of the band with different seeds score about 0.88.
    assert(d.explained > 0.75, `its graph reproduces it near a noise's ceiling (${(100 * d.explained).toFixed(0)}%)`);
}
{
    const d = bro.ear.decompose(render({ layers: rasp }));
    console.log(`rasp: ${d.text}`);
    const n = part(d, "noise");
    assert(n && n.flutterHz > 20 && n.flutterHz < 40, `gated noise flutters near its 30 Hz rate (${n && n.flutterHz})`);
    assert(n.flutterDepthDb > 6 && n.flutterRegularity < 0.5, "deeply and irregularly");
}
{
    const both = { layers: { ...voice, n: { gain: 3, ...hiss.n } } };
    const d = bro.ear.decompose(render(both));
    console.log(`both: ${d.text}`);
    const h = part(d, "harmonic"), n = part(d, "noise");
    assert(h && n && h.energyShare > 0.15 && n.energyShare > 0.15, "a voice over a noise band is both parts");
    assert(near(n.resonances, 1000, 0.1), "the noise part keeps the band's centre");
    assert(Math.abs(h.f0MinHz - 110) < 8, "the harmonic part keeps the voice's pitch");
}
console.log("test_ear_decompose: ok");
