// The listener's audio output (docs/audio-output-api.js): the audio.* settings
// drive the output stage, sounds carry groups, the app's policy turns parts
// off, and bro.audio.output reads it back (meters, response, latency,
// correction files).

const out = bro.audio.output;
assert(typeof out === 'object', 'bro.audio.output exists');
assert(out.groups.join() === 'music,effects,voice,ambience,interface', 'the groups, in order');
const allOn = out.policy();
for (const p of out.parts) assert(allOn[p] === true, 'every part applies by default: ' + p);

const ctx = new AudioContext();
const v = ctx.createVoice();
ctx.setVoiceWaveform(v, 'sine');
ctx.setVoiceFrequency(v, 1000);
ctx.setVoiceGain(v, 0.1);
ctx.setVoiceAttack(v, 0.005);
ctx.setVoiceSustain(v, 1.0);
ctx.startVoice(v, ctx.currentTime);

function peak() {
    sleep(250);
    const m = out.meters();
    return Math.max(m.out.peak[0], m.out.peak[1]);
}
const near = (a, b, tol, what) => assert(Math.abs(a - b) <= tol, `${what}: ${a} vs ${b}`);
const db = (x) => 20 * Math.log10(x);

const base = peak();
assert(base > 0.01, 'the tone reaches the output, peak ' + base);
assert(out.meters().active === true, 'meters read a live engine');

// An untagged sound is an effect: effects' volume scales it.
bro.settings.set('audio.effects.volume', 0.5);
near(db(peak() / base), -6.02, 0.3, 'effects at half volume');
bro.settings.set('audio.effects.volume', 1);

// Tagged music, music muted: silent; effects unaffected by music's volume.
ctx.setVoiceGroup(v, 'music');
bro.settings.set('audio.music.muted', true);
assert(peak() < base * 0.01, 'muted music is silent');
bro.settings.set('audio.music.muted', false);
bro.settings.set('audio.effects.volume', 0.25);
near(db(peak() / base), 0, 0.3, "music ignores effects' volume");
bro.settings.set('audio.effects.volume', 1);
let threw = false;
try { ctx.setVoiceGroup(v, 'drums'); } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'an unknown group is a TypeError');

// The tone equalizer, and its response agreeing.
bro.settings.set('audio.eq.bands', [{ type: 'bell', freq: 1000, gain: 6, q: 1 }]);
near(db(peak() / base), 6, 0.4, 'a +6 dB bell at the tone');
const r = out.response('eq', 64, 20, 20000);
const i1k = r.freqs.findIndex((f) => f > 1000);
assert(r.left[i1k] > 4 && r.left[i1k] < 6.1, 'response near 1 kHz is about +6, got ' + r.left[i1k]);
near(out.response({ bands: [{ type: 'highshelf', freq: 1000, gain: -12 }] }, 8).left[7], -12, 0.5, 'a curve object');

// Bypass sets the shaping aside, keeps the volumes.
bro.settings.set('audio.bypass', true);
near(db(peak() / base), 0, 0.3, 'bypassed');
bro.settings.set('audio.bypass', false);

// The app turns the equalizer off: the listener's curve stops applying.
assert(out.allow({ eq: false }).eq === false, 'allow returns the policy');
near(db(peak() / base), 0, 0.3, 'eq off in this app');
assert(out.policy().eq === false && out.policy().correction === true, 'policy reads back');
const exact = out.allow('exact');
assert(!exact.groups && !exact.eq && !exact.spatial && !exact.dynamics && exact.correction && exact.hearing,
       '"exact" keeps only correction and hearing');
out.allow(true);
near(db(peak() / base), 6, 0.4, 'eq back');
bro.settings.set('audio.eq.bands', []);

// Mono: a hard-left sound in both ears.
ctx.setVoicePan(v, -1);
sleep(250);
let m = out.meters();
assert(m.out.peak[1] < m.out.peak[0] * 0.1, 'hard left before mono');
bro.settings.set('audio.stereo.mono', true);
sleep(250);
m = out.meters();
near(m.out.peak[0], m.out.peak[1], m.out.peak[0] * 0.02, 'mono');
bro.settings.set('audio.stereo.mono', false);
ctx.setVoicePan(v, 0);

// The limiter adds no delay unless the listener asks for its lookahead.
ctx.setLimiterEnabled(true);
assert(out.latency().lookaheadMs === 0, 'instant limiter: no lookahead');
bro.settings.set('audio.limiter.mode', 'lookahead');
sleep(30);  // settings apply on the next frame
near(out.latency().lookaheadMs, 5, 0.3, 'lookahead limiter: 5 ms');

// The spectrum finds the tone.
const spec = out.spectrum('out', 48, 20, 20000);
assert(Array.isArray(spec) && spec.length === 48, 'spectrum bands');
const top = spec.indexOf(Math.max(...spec));
const lo = 20 * Math.pow(1000, top / 48), hi = 20 * Math.pow(1000, (top + 1) / 48);
assert(lo <= 1000 && 1000 <= hi, `spectrum peaks at the tone (${lo}-${hi} Hz)`);

// Group meters while watched.
out.watchGroups(true);
sleep(250);
m = out.meters();
assert(m.groupsRouted && m.groups.music > 0.01 && m.groups.effects < 1e-6, 'group meters');
out.watchGroups(false);

// A headphone correction in Equalizer APO's form.
const c = out.parseCorrection([
    'Preamp: -6.2 dB',
    'Filter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70',
    'Filter 2: ON PK Fc 2264 Hz Gain -2.3 dB Q 1.45',
    'Filter 3: OFF HSC Fc 10000 Hz Gain -3.0 dB Q 0.70',
].join('\n'));
near(c.preamp, -6.2, 0.01, 'preamp');
assert(c.bands.length === 3 && c.bands[0].type === 'lowshelf' && c.bands[1].type === 'bell' && c.bands[2].on === false,
       'the bands: ' + JSON.stringify(c.bands));
threw = false;
try { out.parseCorrection('hello'); } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'text with no filters is a TypeError');

// Hearing: nine audiogram frequencies; a 3 kHz lift shows at 3 kHz, scaled by strength.
assert(out.hearingHz.length === 9 && out.hearingHz[5] === 3000, 'audiogram frequencies');
bro.settings.set('audio.hearing.on', true);
bro.settings.set('audio.hearing.left', JSON.stringify([0, 0, 0, 0, 0, 12, 0, 0, 0]));
bro.settings.set('audio.hearing.strength', 0.5);
const hr = out.response('hearing', 1, 3000, 3000.01);
near(hr.left[0], 6, 0.3, 'hearing at 3 kHz, half strength');
near(hr.right[0], 0, 0.01, 'the other ear');

// Night mode's law follows its amounts.
bro.settings.set('audio.night.compress', 0);
bro.settings.set('audio.night.lift', 0);
let nc = out.nightCurve(-30, -80, 0, 9);
assert(nc.levels.length === 9 && nc.gains.every(g => Math.abs(g) < 1e-4), 'no compress, no lift: flat');
bro.settings.set('audio.night.compress', 1);
bro.settings.set('audio.night.lift', 1);
nc = out.nightCurve(-30, -80, 0, 9);   // levels -80, -70, ..., 0
assert(nc.gains[8] < -10 && nc.gains[3] > 5, 'loud comes down, quiet comes up: ' + nc.gains);

// The test tone silences the program while it plays, and gives it back.
out.testTone({ freq: 1000, level: -20, ear: 'right', pulsed: false });
sleep(250);
m = out.meters();
assert(m.out.peak[0] < 1e-4 && m.out.peak[1] > 0.05, 'tone in the right ear only: ' + JSON.stringify(m.out.peak));
out.testTone(null);
assert(waitUntil(() => out.meters().out.peak[0] > 0.01), 'the program returns');

ctx.stopVoice(v, ctx.currentTime);
bro.settings.reset('audio');
sleep(30);
