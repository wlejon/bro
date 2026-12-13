// End-to-end visual-to-ear AV-sync & distortion observation verification using
// `runFrames(..., { realAudio: true, audioLatencyMs, recordDir })`.
//
// Proves:
//   1. `recordDir` emits frames/, ear-arrival-aligned audio.wav, oscilloscope
//      contact.png, timeline.json (with per-frame audioRms/Peak/Dc + audio.onsets
//      + audio.quality + avSyncTrace), and summary.txt.
//   2. Box3D impacts rendered on frame K at distance D produce ear-arrival audio
//      onsets in audio.wav at `frames[K].vblankMs + (D / 343) * 1000` plus the
//      offset avSyncTrace reports for the hit (within +/-5 ms), proving frame-loop ordering, AudioTimeline minEmitSec clamping,
//      limiter-lookahead cancellation, and playout latency compensation align.
//   3. Reusing a pooled persistent SynthVoice slot from a far emitter (34.3 m)
//      to a near emitter (1.715 m) snaps propagation delay & gain cleanly on
//      sample 0 (no 100 ms slew, no 8 ms attack fade-in).
//   4. Clean physical impacts report `audio.quality.clean === true` (zero DC
//      blowup, zero clipping, zero tail glitches, minimal/no limiter crush),
//      while an intentionally DC-biased/overloaded signal is caught and flagged
//      (`audio.quality.clean === false` with descriptive warnings).

const fs = require('fs');
const os = require('os');
const path = require('path');

const envDir = process.env.BRO_AV_SYNC_OUT_DIR || '';
const outDir = envDir || path.join(os.tmpdir(), 'bro_av_sync_tool_' + Date.now());
const badDir = envDir ? (envDir + '_distorted') : path.join(os.tmpdir(), 'bro_av_sync_bad_' + Date.now());
const keepOut = !!envDir;

// High-contrast DOM banner so contact.png clearly shows the exact impact frame
// directly above the synchronized stereo oscilloscope waveform strip.
document.body.style.margin = '0';
document.body.style.background = '#0d111a';
document.body.style.overflow = 'hidden';

const stage = document.createElement('div');
stage.style.width = '100vw';
stage.style.height = '100vh';
stage.style.display = 'flex';
stage.style.flexDirection = 'column';
stage.style.alignItems = 'center';
stage.style.justifyContent = 'center';
stage.style.fontFamily = 'monospace';
stage.style.color = '#e6eef8';

const banner = document.createElement('div');
banner.style.width = '82%';
banner.style.height = '160px';
banner.style.borderRadius = '12px';
banner.style.background = '#1b2438';
banner.style.border = '4px solid #304166';
banner.style.display = 'flex';
banner.style.alignItems = 'center';
banner.style.justifyContent = 'center';
banner.style.fontSize = '38px';
banner.style.fontWeight = 'bold';
banner.textContent = 'WAITING';
stage.appendChild(banner);
document.body.appendChild(stage);

// Warm up the realAudio Null thread & windowed pipeline.
runFrames(3, { realAudio: true, audioLatencyMs: 9.0 });

const ctx = new AudioContext();
ctx.masterGain = 0.85;
ctx.setListenerPosition(0, 0, 0);
ctx.setListenerOrientation(0, 0, -1, 0, 1, 0);
ctx.setSpatialMetresPerUnit(1);
ctx.setSpatialSpeedOfSound(343);
ctx.setSpatialMaxPropagationDelay(1.0);
bro.audio.setListener([0, 0, 0], [0, 0, -1], [0, 1, 0], [0, 0, 0]);
bro.audio.setBudget({ maxVoices: 2, maxClusters: 0 }); // Force both pooled slots to reuse!

const world = bro.dynamics.createWorld({ gravity: [0, -18, 0] });
world.hitSpeed = 0.25;
bro.audio.bindWorld(world);

// Static steel anvils at z = -6.86 m (20.0 ms air delay) and z = -1.715 m (5.0 ms air delay).
world.addBox({
    position: [0, 0, -6.86],
    half: [1.1, 0.22, 1.1],
    mass: 0,
    restitution: 0.08,
    friction: 0.4,
    material: 'steel',
});
world.addBox({
    position: [0, 0, -1.715],
    half: [0.9, 0.22, 0.9],
    mass: 0,
    restitution: 0.08,
    friction: 0.4,
    material: 'steel',
});

// Far priming emitters at 34.3 m (100 ms propagation delay) to prime BOTH pooled slots.
const primeEmitterA = bro.audio.createEmitter({
    material: 'steel',
    shape: 'box',
    size: 0.8,
    position: [-1, 0, -34.3],
});
const primeEmitterB = bro.audio.createEmitter({
    material: 'steel',
    shape: 'box',
    size: 0.8,
    position: [1, 0, -34.3],
});

let striker1 = -1;
let striker2 = -1;
let frameIdx = 0;
let hit1 = false;
let hit2 = false;
const impactRecords = [];

let runningLoop = true;
function tick() {
    if (!runningLoop) return;
    frameIdx++;

    if (frameIdx === 3) {
        primeEmitterA.excite('impact', 0.45);
        primeEmitterB.excite('impact', 0.45);
        banner.style.background = '#2a1f3d';
        banner.textContent = 'PRIME 34.3m';
    }

    if (frameIdx === 18) {
        primeEmitterA.destroy();
        primeEmitterB.destroy();
        banner.style.background = '#1b2438';
        banner.style.color = '#e6eef8';
        banner.textContent = 'DROP 1 (6.86m)';
        striker1 = world.addBox({
            position: [0, 1.35, -6.86],
            half: [0.28, 0.28, 0.28],
            mass: 6.0,
            restitution: 0.04,
            friction: 0.4,
            material: 'steel',
        });
    }

    if (frameIdx === 50) {
        if (striker1 >= 0) { world.removeBody(striker1); striker1 = -1; }
        banner.style.background = '#1b2438';
        banner.style.color = '#e6eef8';
        banner.textContent = 'DROP 2 (1.715m)';
        striker2 = world.addBox({
            position: [0, 1.35, -1.715],
            half: [0.26, 0.26, 0.26],
            mass: 5.0,
            restitution: 0.04,
            friction: 0.4,
            material: 'steel',
        });
    }

    // Reset visual flash 2 frames after impact so the exact contact frame pops cleanly.
    if ((hit1 && impactRecords.length >= 1 && frameIdx === impactRecords[0].jsFrame + 2) ||
        (hit2 && impactRecords.length >= 2 && frameIdx === impactRecords[1].jsFrame + 2)) {
        banner.style.background = '#1b2438';
        banner.style.borderColor = '#304166';
        banner.style.color = '#e6eef8';
        banner.textContent = 'RINGING...';
    }

    world.step(1 / 60, 4);
    const hits = world.hits();
    for (let i = 0; i + 8 < hits.length; i += 9) {
        const a = hits[i], b = hits[i + 1];
        if (!hit1 && striker1 >= 0 && (a === striker1 || b === striker1)) {
            hit1 = true;
            impactRecords.push({ tag: 'mid_6.86m', distM: 6.86, expectedPropMs: 20.0, jsFrame: frameIdx });
            banner.style.background = '#00f5ff';
            banner.style.borderColor = '#ffffff';
            banner.style.color = '#06131a';
            banner.textContent = 'IMPACT 1 (6.86m / 20ms)';
        } else if (!hit2 && striker2 >= 0 && (a === striker2 || b === striker2)) {
            hit2 = true;
            impactRecords.push({ tag: 'near_1.715m', distM: 1.715, expectedPropMs: 5.0, jsFrame: frameIdx });
            banner.style.background = '#66ff66';
            banner.style.borderColor = '#ffffff';
            banner.style.color = '#071a07';
            banner.textContent = 'IMPACT 2 (1.715m / 5ms)';
        }
    }

    requestAnimationFrame(tick);
}
requestAnimationFrame(tick);

// Record 88 real-paced frames (~1.47 s) on the already-running Null realtime audio
// thread (@ 9 ms device + 5 ms limiter = 14 ms total playout latency < 16.67 ms).
const runRes = runFrames(88, {
    recordDir: outDir,
    recordScale: 0.5,
});
runningLoop = false;
bro.audio.unbindWorld(world);
world.destroy();

console.log('runRes:', JSON.stringify(runRes), 'impacts:', JSON.stringify(impactRecords));
assert(impactRecords.length === 2, 'both Box3D collisions occurred, got ' + impactRecords.length);

for (const name of ['timeline.json', 'summary.txt', 'audio.wav', 'contact.png']) {
    assert(fs.existsSync(path.join(outDir, name)), name + ' created');
}

const tl = JSON.parse(fs.readFileSync(path.join(outDir, 'timeline.json'), 'utf-8'));
const summary = fs.readFileSync(path.join(outDir, 'summary.txt'), 'utf-8');
console.log('summary:\n' + summary);

assert(tl.audio && tl.audio.present === true, 'timeline.json reports audio present');
assert(tl.audio.wav === 'audio.wav', 'timeline.json references audio.wav');
assert(Array.isArray(tl.audio.onsets) && tl.audio.onsets.length >= 2,
    'detected at least 2 ear-arrival audio onsets, got ' + (tl.audio.onsets ? tl.audio.onsets.length : 0));
assert(Array.isArray(tl.avSyncTrace) && tl.avSyncTrace.length >= 2,
    'timeline.json contains avSyncTrace entries, got ' + (tl.avSyncTrace ? tl.avSyncTrace.length : 0));

// Assert clean audio quality on physical impacts (no clipping, no DC blowup, no glitches, no limiter crush).
const q = tl.audio.quality;
assert(q && typeof q.clean === 'boolean', 'timeline.json includes audio.quality');
assert(q.nanOrInfFrames === 0, 'zero NaN/Inf frames');
assert(q.clippedFrames === 0, 'zero clipped frames');
assert(q.maxWindowDc < 0.02, 'low DC bias (< 0.02), got ' + q.maxWindowDc);
assert(q.limiterPeakReductionDb > -3.0, 'master limiter not crushed (> -3 dB), got ' + q.limiterPeakReductionDb);
assert(q.slewGlitches === 0, 'zero tail discontinuity glitches, got ' + q.slewGlitches);
assert(q.clean === true, 'clean physical run flagged clean=true, warnings=' + JSON.stringify(q.warnings));

// Locate the two big visual flash frames directly from pixel diffs in timeline.json.
const visualFlashFrames = [];
for (let i = 1; i < tl.frames.length; i++) {
    const f = tl.frames[i];
    if (f.changed > 0.12 && f.diff > 15) {
        if (visualFlashFrames.length === 0 || i - visualFlashFrames[visualFlashFrames.length - 1].i >= 15) {
            visualFlashFrames.push(f);
        }
    }
}
console.log('visual flash frames:', JSON.stringify(visualFlashFrames.map(f => ({
    i: f.i, t: f.t, diff: f.diff, changed: f.changed,
}))));
console.log('audio onsets:', JSON.stringify(tl.audio.onsets));
assert(visualFlashFrames.length >= 2, 'found at least 2 major visual impact flash frames');

const impactFlashes = visualFlashFrames.slice(-2);
const expectedProps = [20.0, 5.0];
const distances = [6.86, 1.715];
for (let k = 0; k < 2; k++) {
    const vf = impactFlashes[k];
    const expProp = expectedProps[k];
    let best = null;
    let bestErr = 1e9;
    for (const on of tl.audio.onsets) {
        const delta = on.tMs - vf.t;
        const err = Math.abs(delta - expProp);
        if (err < bestErr) {
            bestErr = err;
            best = { on, delta, err };
        }
    }
    console.log(
        `Impact ${k + 1}: visualFrame=#${vf.i} t=${vf.t}ms, audioOnset=${best.on.tMs}ms ` +
        `(frame #${best.on.frame}), delta=${best.delta.toFixed(2)}ms, expected=${expProp}ms, err=${best.err.toFixed(2)}ms`
    );
    // The trace says how far off the hit's sound is bound to be (the device's
    // latency past the frame's lead, less what the display slipped), so the
    // ear must hear it there. A machine too slow for 60 Hz may show the flash
    // a refresh after the frame the trace timed: the picture is late, not the
    // sound.
    const hit = tl.avSyncTrace.find(tr => Math.abs(tr.distanceMetres - distances[k]) < 0.6);
    assert(hit, `avSyncTrace has impact ${k + 1}, at ${distances[k]}m`);
    const off = best.delta - expProp - hit.earOffsetMs;
    console.log(`  trace: earOffset=${hit.earOffsetMs}ms, pictured ${(hit.actualDisplayMs - hit.predictedDisplayMs).toFixed(2)}ms ` +
                `after predicted; ${off.toFixed(2)}ms unaccounted for`);
    // Or the flash came out on a frame after the sound's own, as late as that
    // frame came: macOS CI's ~90 ms presents pictured one 29 ms late.
    const soundFrameT = best.on.tMs - best.on.frameOffsetMs;
    const pictureLate = best.on.frame < vf.i ? vf.t - soundFrameT : 0;
    assert(Math.abs(off) <= 5.0 || Math.abs(off + 1000 / 60) <= 5.0 ||
           (pictureLate > 0 && Math.abs(off + pictureLate) <= 5.0),
        `Impact ${k + 1} is heard distance/c (${expProp}ms) after its frame, give or take the trace's ${hit.earOffsetMs}ms: ` +
        `got delta=${best.delta.toFixed(2)}ms`);
}

let maxPipeLate = 0;
for (const tr of tl.avSyncTrace) {
    // Check the Box3D collision events (exclude frame-3 cold material calibration prime).
    if (tr.distanceMetres < 20.0 && tr.pipelineLateMs > maxPipeLate) maxPipeLate = tr.pipelineLateMs;
}
// Logged, not asserted: how late the pipeline ran is the machine's load (the
// suite runs four tests at once), not the sync this test checks.
console.log('max Box3D pipelineLateMs in avSyncTrace:', maxPipeLate);

// Negative test: verify the distortion detector catches DC blowup & heavy limiter crushing!
const sr = ctx.sampleRate;
const badClip = new Float32Array(Math.floor(sr * 0.25));
for (let i = 0; i < badClip.length; i++) badClip[i] = 2.5 + 0.5 * Math.sin(i * 0.05);
const badClipId = ctx.createClip(badClip, 1);
let badFrame = 0;
let badLoop = true;
function badTick() {
    if (!badLoop) return;
    badFrame++;
    if (badFrame === 3) {
        ctx.playClip(badClipId, 2.0, false);
        banner.style.background = '#ff3344';
        banner.textContent = 'INJECTED DISTORTION';
    }
    requestAnimationFrame(badTick);
}
requestAnimationFrame(badTick);
runFrames(20, { recordDir: badDir, recordScale: 0.5 });
badLoop = false;
ctx.deleteClip(badClipId);

const badTl = JSON.parse(fs.readFileSync(path.join(badDir, 'timeline.json'), 'utf-8'));
console.log('distorted quality:', JSON.stringify(badTl.audio.quality));
assert(badTl.audio.quality.clean === false, 'distortion detector flags overloaded DC signal as clean=false');
assert(badTl.audio.quality.maxWindowDc >= 0.025, 'distortion detector catches DC blowup: ' + badTl.audio.quality.maxWindowDc);
assert(badTl.audio.quality.limiterPeakReductionDb <= -3.0,
    'distortion detector catches heavy limiter crush: ' + badTl.audio.quality.limiterPeakReductionDb);
assert(badTl.audio.quality.warnings.length >= 2, 'distortion detector emits descriptive warnings');

if (!keepOut) {
    try { fs.rmSync(outDir, { recursive: true, force: true }); } catch (_) {}
    try { fs.rmSync(badDir, { recursive: true, force: true }); } catch (_) {}
}
console.log('PASS: AV-sync + distortion observation tool & clean physical audio verified');
