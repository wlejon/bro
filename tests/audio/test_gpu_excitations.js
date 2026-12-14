// GPU excitation reporting (`import std::audio;`),
// dual top-K + 128-bucket regional cluster compaction, persistent body
// inheritance (`inheritBody`), and `simLead` AV-sync under async readback.

const ctx = new AudioContext();
ctx.masterGain = 0.85;

assert(bro.kernel.gpu, 'GPU compute must be available for test_gpu_excitations');

bro.audio.setListener([0, 2, 0], [0, 0, -1], [0, 1, 0]);
bro.audio.setBudget({ maxVoices: 24, maxClusters: 12, clusterCellSize: 12, clusterDistance: 35 });

// 1. Register a GPU sim draw clock with 50 ms simLead (covers async readback).
const simClock = bro.audio.registerClock('gpu_sim', { simLead: 0.05 });
bro.audio.setClockTime(simClock, 0.0);
runFrames(2);

const stream = bro.audio.createGpuStream({
    clock: simClock,
    maxDiscrete: 1024,
    topK: 128,
    clusterCellSize: 12,
    minAudible: 0.0001,
    smallClusterThreshold: 0.005,
});
assert(stream !== null, 'createGpuStream returns a valid stream');

// Compile a user GPU kernel that imports `std::audio` and blasts 12,000 excitations.
const mod = bro.kernel.compile(`
import std::audio;

@kernel @grid(1)
fn k_rubble_storm(g: grid<1>, EX: rw_store<f32, 1>, EXC: rw_store<i32, 1>, sim_t: f32, n: i32) {
    let i: i32 = g.x();
    if i >= n { return; }
    // First 64 are loud near bodies; the remaining 11,936 are dense rubble
    // across a 120 m field that overflow discrete capacity and fold into clusters.
    let near: bool = i < 64;
    let angle: f32 = f32(i) * 0.6180339 * 6.2831853;
    let ring: f32 = near ? (4.0 + f32(i % 16) * 0.5) : (18.0 + f32(i % 90));
    let px: f32 = cos(angle) * ring;
    let pz: f32 = -sin(angle) * ring;
    let py: f32 = 1.0 + f32(i % 5) * 0.4;
    let mag: f32 = near ? 1.15 : 0.25;
    let sz: f32 = near ? 1.8 : 0.35;
    let kind: i32 = (i % 7 == 0) ? audio::FRACTURE : audio::IMPACT;
    audio::excite(EX, EXC, 1000 + i, sim_t, kind, mag, vec3<f32>(px, py, pz), sz, 0);
}

@kernel @grid(1)
fn k_single_body(g: grid<1>, EX: rw_store<f32, 1>, EXC: rw_store<i32, 1>, body_id: i32, sim_t: f32, mag: f32) {
    if g.x() > 0 { return; }
    audio::excite(EX, EXC, body_id, sim_t, audio::IMPACT, mag, vec3<f32>(0.0, 2.0, -3.0), 1.0, 0);
}
`, { file: 'test_gpu_excitations.bk' });

const kStorm = mod.kernel('k_rubble_storm');
const kSingle = mod.kernel('k_single_body');

// --- Test A: 12,000 simultaneous GPU excitations -> top-K + conserved cluster energy ---
bro.audio.clearSyncTrace();
const stormSimT = 0.06; // slightly ahead of drawT=0 so simLead covers async readback
const slot0 = stream.beginSlot();
assert(slot0 !== null, 'beginSlot returned a free slot');
slot0.reset();
kStorm.dispatch(12000, slot0.ex, slot0.exc, stormSimT, 12000);
assert(stream.submitSlot(slot0.index), 'submitSlot succeeded');

// Pump frames until the async readback harvests (no blocking GPU read!). A
// software Vulkan (Lavapipe) can take longer than a handful of frames to run
// the storm, so the bound is wall time, not a frame count; the sim clock stops
// at frame 8 so a slow GPU does not leave the excitations further behind it.
const harvestDeadline = Date.now() + 5000;
for (let f = 0; Date.now() < harvestDeadline; f++) {
    bro.audio.setClockTime(simClock, Math.min(f + 1, 8) * (1 / 60));
    runFrames(1);
    if (stream.stats().harvestedBatches >= 1) break;
}
// One more frame tick so WorldAudio schedules & activates the harvested batch.
runFrames(1);

const gStats = stream.stats();
const wStats = bro.audio.stats();
console.log('gpu storm stats:', JSON.stringify({ gStats, wStats }));

assert(gStats.harvestedBatches >= 1, 'async GPU readback harvested without stalling');
assert(gStats.totalSubmittedGpu === 12000, 'all 12,000 GPU excitations accounted for, got ' + gStats.totalSubmittedGpu);
assert(gStats.totalDiscreteHarvested <= 128 && gStats.totalDiscreteHarvested >= 64,
       'top-K discrete compaction kept top loud sources, got ' + gStats.totalDiscreteHarvested);
assert(gStats.totalClusterEvents >= 11000,
       'overflow & far excitations folded into GPU cluster buckets, got ' + gStats.totalClusterEvents);
assert(gStats.totalClusterEnergy > 2000.0,
       'total acoustic energy conserved in GPU clusters, got ' + gStats.totalClusterEnergy);
assert(wStats.clusteredVoices >= 1, 'WorldAudio activated cluster texture voices, got ' + wStats.clusteredVoices);
assert(wStats.activeVoices <= 24, 'WorldAudio respected voice budget, active=' + wStats.activeVoices);

// --- Test B: Persistent body identity & material inheritance (parent building -> cut piece) ---
// Clean stream for isolated spectral check via deterministic capture + replay.
stream.destroy();
runFrames(2);

const stream2 = bro.audio.createGpuStream({ clock: simClock, maxDiscrete: 256, topK: 64 });
stream2.setBodyInfo(500, { material: 'steel', size: 3.6, shape: 'slab', mass: 800 });
const inherited = stream2.inheritBody(501, 500, { size: 0.45, shape: 'box', mass: 12 });
assert(inherited === true, 'inheritBody returns true for known parent');

function captureBodyHit(bodyId) {
    bro.audio.startCapture();
    const sl = stream2.beginSlot();
    sl.reset();
    kSingle.dispatch(1, sl.ex, sl.exc, bodyId, 0.25, 1.2);
    stream2.submitSlot(sl.index);
    // Until the slot reads back: under load (four tests at once) six frames
    // were not always enough.
    for (let f = 0; f < 200; f++) {
        runFrames(1);
        if (stream2.poll() > 0) break;
    }
    runFrames(2);
    const cap = bro.audio.stopCapture();
    assert(cap.events.length >= 1, 'captured excitation for body ' + bodyId);
    const replay = bro.audio.renderReplay(cap, { duration: 1.0, sampleRate: 48000 });
    return { cap, meas: bro.ear.measure(replay) };
}

const parentHit = captureBodyHit(500);
const childHit = captureBodyHit(501);
console.log('inheritBody spectral check:', JSON.stringify({
    parentMat: parentHit.cap.events[0].material,
    childMat: childHit.cap.events[0].material,
    parentCentroidHz: parentHit.meas.centroidHz,
    childCentroidHz: childHit.meas.centroidHz,
}));
assert(parentHit.cap.events[0].material === 'steel', 'parent body material is steel');
assert(childHit.cap.events[0].material === 'steel', 'child piece inherited steel material');
assert(childHit.meas.centroidHz > parentHit.meas.centroidHz * 1.5,
       `smaller inherited piece (${childHit.meas.centroidHz.toFixed(1)} Hz) rings higher than parent (${parentHit.meas.centroidHz.toFixed(1)} Hz)`);

// --- Test C: simLead covers async readback so GPU excitations are not pipeline-late ---
bro.audio.clearSyncTrace();
bro.audio.setClockLead(simClock, 0.08); // 80 ms lead
const baseSimT = 1.0;
bro.audio.setClockTime(simClock, baseSimT);
const slLead = stream2.beginSlot();
slLead.reset();
// Stamp event at baseSimT + 0.05 s (inside lead window) so it arrives on time after readback.
kSingle.dispatch(1, slLead.ex, slLead.exc, 501, baseSimT + 0.05, 1.0);
stream2.submitSlot(slLead.index);
for (let f = 0; f < 5; f++) {
    runFrames(1);
    if (stream2.poll() > 0) break;
}
runFrames(1);
const trace = bro.audio.syncTrace(32);
console.log('simLead sync trace count:', trace.length, 'maxPipelineLateMs:',
            trace.reduce((m, e) => Math.max(m, e.pipelineLateMs), 0));
assert(trace.length >= 1, 'sync trace recorded GPU-driven excitation');
for (const e of trace) {
    assert(e.pipelineLateMs === 0, 'simLead prevented pipeline lateness, got ' + e.pipelineLateMs);
}

stream2.destroy();
bro.audio.unregisterClock(simClock);
console.log('PASS: test_gpu_excitations');
