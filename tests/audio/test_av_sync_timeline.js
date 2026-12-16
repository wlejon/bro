// AV-sync timeline test: verifies (1) distance/c is NOT double-counted when
// scheduling emission time with PropagationDelay enabled, (2) limiter lookahead
// is accounted for in totalOutputLatency & recorded PCM onset, and (3) real-paced
// runFrames with Null realtime audio detects injected GPU stall lateness cleanly.

const ctx = new AudioContext();
assert(bro.audio.available === true, 'bro.audio.available is true');
assert(typeof ctx.totalOutputLatency === 'number', 'ctx.totalOutputLatency exists');
assert(ctx.outputLatency === 0, 'headless outputLatency contract stays 0');
// The instant limiter (the default) adds no delay; the listener's lookahead
// limiter adds its 5 ms, which the rest of this test accounts for.
assert(ctx.totalOutputLatency === 0, 'instant limiter: headless totalOutputLatency 0, got ' + ctx.totalOutputLatency);
bro.settings.set('audio.limiter.mode', 'lookahead');
sleep(30);  // settings apply on the next frame
assert(ctx.totalOutputLatency > 0.004 && ctx.totalOutputLatency < 0.007,
    'headless totalOutputLatency equals ~5 ms limiter lookahead, got ' + ctx.totalOutputLatency);

// 1. Offline propagation-delay + limiter-lookahead sample precision test (no 2*d/c bug).
ctx.masterGain = 1.0;
ctx.resetLimiterStats();
const lim0 = ctx.getLimiterStats();
assert(lim0 && lim0.lookAheadSeconds > 0.004 && lim0.lookAheadSeconds < 0.007, 'getLimiterStats lookAheadSeconds ~5ms');
ctx.setListenerPosition(0, 0, 0);
ctx.setListenerOrientation(0, 0, -1, 0, 1, 0);
ctx.setSpatialMetresPerUnit(1);
ctx.setSpatialSpeedOfSound(343);
ctx.setSpatialMaxPropagationDelay(1.0);

const sr = ctx.sampleRate;
const impulse = new Float32Array(256);
impulse[0] = 1.0;
const clipId = ctx.createClip(impulse, 1);
assert(clipId > 0, 'created impulse clip');

const clockId = bro.audio.registerClock('sim', { simLead: 0.02 });
assert(clockId >= 1, 'registered draw clock');

const recStartSample = Math.round(ctx.currentTime * sr);
ctx.startRecording({ channels: 1, seconds: 2.0 });
advanceTime(16); // prime engine frame & timeline
bro.audio.setClockTime(clockId, 1.0);

// Schedule an event at simTime = 1.020 (20 ms ahead of current drawT) at distance = 34.3 m (100 ms in air).
const sched = bro.audio.scheduleTime({ clock: clockId, simTime: 1.020, distance: 34.3, speedOfSound: 343 });
console.log('stepped sched:', JSON.stringify(sched));
assert(sched.pipelineLateMs < 0.5, 'on-time lead event has 0 pipelineLateMs, got ' + sched.pipelineLateMs);

// Emit at sched.emitTime into a spatial playback with PropagationDelay ON.
const pb = ctx.playClipAt(clipId, sched.emitTime, 1.0, false);
ctx.setPlaybackSpatialEnabled(pb, true);
ctx.setPlaybackSpatialPosition(pb, 0, 0, -34.3);
ctx.setPlaybackSpatialRefDistance(pb, 100);
ctx.setPlaybackSpatialPropagationDelay(pb, true);

// Advance 300 ms so the delayed impulse + limiter lookahead lands in the recording.
advanceTime(300);
const rec = ctx.stopRecording();
assert(rec instanceof Float32Array && rec.length > 0, 'stopRecording returned Float32Array');

let peakIdx = -1, peakVal = 0;
for (let i = 0; i < rec.length; i++) {
    const a = Math.abs(rec[i]);
    if (a > peakVal) { peakVal = a; peakIdx = i; }
}
assert(peakVal > 0.05, 'recorded impulse audible, peak=' + peakVal);

// Recorded buffer starts at recStartSample.
const expectedArrivalSample = (sched.emitSample - recStartSample) + Math.round(0.100 * sr) + Math.round(ctx.totalOutputLatency * sr);
const errSamples = Math.abs(peakIdx - expectedArrivalSample);
console.log('impulse peakIdx:', peakIdx, 'expected:', expectedArrivalSample, 'errSamples:', errSamples);
// If distance/c had been double-counted, peakIdx would be off by +4410 samples (+100 ms)!
assert(errSamples <= 64, 'impulse arrival matches emit + d/c + limiterLookahead (no 2*d/c bug), err=' + errSamples);

// 2. Real-paced headless runFrames with simulated device latency + injected GPU stall.
bro.audio.clearSyncTrace();
let onTimeLate = -1;
let stalledLate = -1;
let frameCount = 0;
function onRaf() {
    frameCount++;
    const simNow = frameCount * (1 / 60);
    bro.audio.setClockTime(clockId, simNow);
    if (frameCount === 10) {
        // Event at current drawT + 1 frame lead: should have 0 pipelineLateMs!
        const s = bro.audio.scheduleTime({ clock: clockId, simTime: simNow + 0.016, distance: 10 });
        onTimeLate = s.pipelineLateMs;
    }
    if (frameCount < 25) requestAnimationFrame(onRaf);
}
requestAnimationFrame(onRaf);
const run1 = runFrames(15, { realAudio: true, audioLatencyMs: 12, gpuLatencyMs: 0 });
assert(run1.frames === 15, 'runFrames ran 15 frames');
assert(onTimeLate >= 0 && onTimeLate < 5.0, 'real-paced on-time event has low pipelineLateMs: ' + onTimeLate);

// Now inject 35 ms of simulated GPU readback stall and verify pipelineLateMs detects it!
let stallFrames = 0;
function onRafStall() {
    stallFrames++;
    const simNow = (20 + stallFrames) * (1 / 60);
    bro.audio.setClockTime(clockId, simNow);
    if (stallFrames === 5) {
        const s = bro.audio.scheduleTime({ clock: clockId, simTime: simNow, distance: 10 });
        stalledLate = s.pipelineLateMs;
    }
    if (stallFrames < 10) requestAnimationFrame(onRafStall);
}
requestAnimationFrame(onRafStall);
runFrames(10, { realAudio: true, audioLatencyMs: 12, gpuLatencyMs: 35 });
console.log('real-paced onTimeLate:', onTimeLate, 'stalledLate:', stalledLate);
// The event's display lead takes up part of the stall: about a frame here,
// a little more on a slow runner (macOS CI read 16.6 ms). Still far above
// the on-time event's few ms.
assert(stalledLate > 10.0, 'injected 35 ms GPU stall produces pipelineLateMs > 10 ms, got ' + stalledLate);

const stats = bro.audio.timelineStats();
assert(stats.totalScheduled >= 2, 'timelineStats tracked scheduled events');
assert(stats.pipelineLateEvents >= 1, 'timelineStats counted pipeline-late event');
const trace = bro.audio.syncTrace(16);
assert(trace.length >= 2, 'syncTrace recorded entries');

bro.audio.unregisterClock(clockId);
bro.settings.reset('audio');
console.log('PASS: test_av_sync_timeline');
