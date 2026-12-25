// bro.score: performances, and instruments rendered offline. Nothing is played.
const S = bro.score;
const RATE = 48000;

// ---- performance
const s = S.parse('@tempo 120\n@part Violin\n!p C4:4 D4 E4 F4 | !f G4:4* A4 B4 C5 |]');
const flat = s.perform({ human: 0, phrasing: 0 });
assert(flat.notes.length === 8 && Math.abs(flat.notes[2].time - 1) < 1e-6, 'a beat is half a second: ' + flat.notes[2].time);
assert(flat.notes[4].velocity > flat.notes[3].velocity + 20, 'forte is louder');
assert(flat.notes[4].duration < 0.3, 'staccato is short: ' + flat.notes[4].duration);
const times = (o) => s.perform(o).notes.map((n) => n.time).join();
assert(times({ seed: 3 }) === times({ seed: 3 }) && times({ seed: 3 }) !== times({ seed: 4 }), 'a seed fixes the unevenness');
const round = S.parse('|: C4:1 |1 D4 :|2 E4 |]').perform().bars.map((b) => b.bar).join();
assert(round === '0,1,0,2', 'repeats and endings: ' + round);
const swung = S.parse('@tempo 60\n@swing 0.667\nC4:8 D4 E4 F4 G4:2 |]').perform({ human: 0, phrasing: 0 });
assert(Math.abs(swung.notes[1].time - 0.667) < 1e-3, 'swing: ' + swung.notes[1].time);

// ---- sound
const level = (r, from, to) => { let sum = 0, n = 0; for (let i = Math.floor(from * RATE) * 2; i < Math.floor(to * RATE) * 2; i++) { sum += r.samples[i] ** 2; n++; } return Math.sqrt(sum / n); };
// The pitch of a plain wave, by its rising crossings on the left.
const pitch = (r, from, to) => {
    let first = -1, last = 0, count = 0;
    for (let i = Math.floor(from * RATE) + 1; i < to * RATE; i++) {
        const a = r.samples[(i - 1) * 2], b = r.samples[i * 2];
        if (a < 0 && b >= 0) { const at = i - 1 + a / (a - b); if (first < 0) first = at; else count++; last = at; }
    }
    return count * RATE / (last - first);
};
const near = (a, b, cents, what) => assert(Math.abs(1200 * Math.log2(a / b)) < cents, `${what}: ${a} Hz, not ${b}`);
const one = S.parse('@tempo 60\n@part Piano instrument=piano clefs=treble\nA4:2 r:2 |]');
const dry = { human: 0, phrasing: 0, pedal: 'marked', reverb: 0 };

for (const name of ['piano', 'violin', 'flute', 'trumpet', 'guitar', 'organ', 'choir', 'drums']) {
    const r = one.render(Object.assign({}, dry, { instruments: [name] }));
    const loud = level(r, 0, 0.6);
    assert(loud > (name === 'drums' ? 0.0005 : 0.003) && r.samples.every((v) => Math.abs(v) <= 1), `${name} sounds: ${loud}`);
}

// A looped sine as the program's own samples.
const sine = new Float32Array(480);
for (let i = 0; i < 480; i++) sine[i] = 0.5 * Math.sin(2 * Math.PI * i * 4 / 480);     // 400 Hz
const own = S.sampled('sine', [{ samples: sine, sampleRate: RATE, key: 69, loop: 'forever', loopStart: 0, loopEnd: 480, amp: { sustain: 1, release: 0.05 } }]);
const a = one.render(Object.assign({}, dry, { instruments: [own] }));
near(pitch(a, 0.2, 1.5), 400, 3, 'at its own key');
assert(level(a, 2.6, 3) < level(a, 0.5, 1) / 1000, 'silent after its release');
near(pitch(one.transpose(12).render(Object.assign({}, dry, { instruments: [own] })), 0.2, 1.5), 800, 3, 'an octave up');

// ---- SFZ: two keys, two velocities, round robin
const wav = (hz, gain) => {
    const n = 4800, b = new Uint8Array(44 + n * 2), v = new DataView(b.buffer), put = (at, t) => { for (let i = 0; i < 4; i++) b[at + i] = t.charCodeAt(i); };
    put(0, 'RIFF'); v.setUint32(4, 36 + n * 2, true); put(8, 'WAVE'); put(12, 'fmt '); v.setUint32(16, 16, true); v.setUint16(20, 1, true); v.setUint16(22, 1, true);
    v.setUint32(24, RATE, true); v.setUint32(28, RATE * 2, true); v.setUint16(32, 2, true); v.setUint16(34, 16, true); put(36, 'data'); v.setUint32(40, n * 2, true);
    for (let i = 0; i < n; i++) v.setInt16(44 + i * 2, Math.round(32000 * gain * Math.sin(2 * Math.PI * hz * i / RATE)), true);
    return b;
};
const files = { 'soft.wav': wav(500, 0.5), 'one.wav': wav(1000, 0.5), 'two.wav': wav(2000, 0.5) };
const sfz = S.sfz(`
<global> loop_mode=loop_continuous loop_start=0 loop_end=4799 ampeg_release=0.05
<group> lovel=0 hivel=60 pitch_keycenter=69 // soft
<region> sample=soft.wav
<group> lovel=61 hivel=127 pitch_keycenter=69 seq_length=2
<region> sample=one.wav seq_position=1
<region> sample=two.wav seq_position=2
`, { read: (name) => files[name] });
const twice = (mark) => S.parse(`@tempo 60\n@part Piano instrument=piano clefs=treble\n!${mark} A4:4 r A4 r |]`).render(Object.assign({}, dry, { instruments: [sfz] }));
near(pitch(twice('pp'), 0.2, 0.7), 500, 3, 'the soft layer');
const loudTwice = twice('ff'), turns = [pitch(loudTwice, 0.2, 0.7), pitch(loudTwice, 2.2, 2.7)].sort((x, y) => x - y);
near(turns[0], 1000, 3, 'round robin');
near(turns[1], 2000, 3, 'round robin, the other');

// ---- a SoundFont made here: one looped sine at key 69, tuned an octave up by its zone
function soundFont() {
    const bytes = [], u16 = (v) => bytes.push(v & 255, (v >> 8) & 255), u32 = (v) => { u16(v & 0xffff); u16(v >>> 16); };
    const name = (t, n) => { for (let i = 0; i < n; i++) bytes.push(i < t.length ? t.charCodeAt(i) : 0); };
    const chunk = (id, body) => { name(id, 4); const at = bytes.length; u32(0); body(); const size = bytes.length - at - 4; for (let i = 0; i < 4; i++) bytes[at + i] = (size >>> (8 * i)) & 255; if (size & 1) bytes.push(0); };
    const list = (id, body) => chunk('LIST', () => { name(id, 4); body(); });
    const gens = (l) => { for (const [g, v] of l) { u16(g); u16(v); } };
    const count = 480 + 46;
    chunk('RIFF', () => {
        name('sfbk', 4);
        list('INFO', () => { chunk('ifil', () => { u16(2); u16(1); }); chunk('INAM', () => name('Made Here', 10)); });
        list('sdta', () => chunk('smpl', () => { for (let i = 0; i < count; i++) u16(i < 480 ? Math.round(16000 * Math.sin(2 * Math.PI * i * 4 / 480)) & 0xffff : 0); }));
        list('pdta', () => {
            chunk('phdr', () => { name('Sine', 20); u16(0); u16(0); u16(0); u32(0); u32(0); u32(0); name('EOP', 20); u16(0); u16(0); u16(1); u32(0); u32(0); u32(0); });
            chunk('pbag', () => { u16(0); u16(0); u16(1); u16(0); });
            chunk('pmod', () => name('', 10));
            chunk('pgen', () => gens([[41, 0], [0, 0]]));
            chunk('inst', () => { name('Sine', 20); u16(0); name('EOI', 20); u16(1); });
            chunk('ibag', () => { u16(0); u16(0); u16(3); u16(0); });
            chunk('imod', () => name('', 10));
            chunk('igen', () => gens([[51, 12], [54, 1], [53, 0], [0, 0]]));
            chunk('shdr', () => { name('sine', 20); u32(0); u32(480); u32(0); u32(480); u32(RATE); bytes.push(69, 0); u16(0); u16(1); name('EOS', 46); });
        });
    });
    return new Uint8Array(bytes);
}
const font = S.soundFont(soundFont());
assert(font.presets.length === 1 && font.presets[0].name === 'Sine', 'presets: ' + JSON.stringify(font.presets));
near(pitch(one.render(Object.assign({}, dry, { soundfont: font })), 0.2, 1.5), 800, 3, 'the SoundFont, tuned up');
let refused = null;
try { S.soundFont(new Uint8Array(100)); } catch (e) { refused = e.message; }
assert(refused, 'bytes that are no SoundFont are refused');
console.log('score sound ok');
