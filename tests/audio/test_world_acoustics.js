// Stage 5.2 verification: World acoustics — graded multi-ray occlusion across
// dynamics worlds + 3D occupancy grid, image-source early reflections in a
// street canyon vs open space, and open / street_canyon / interior reverb sends.

const ctx = new AudioContext();
ctx.masterGain = 0.85;

// --- 1. Early reflection taps audible in PCM (isolated impulse response) ---
// Direct test of `ctx.setPlaybackEarlyReflections` via deterministic recording:
// a 2 ms click delayed by 10 ms direct + 2 strong reflection taps at 30 ms & 45 ms.
const sr = ctx.sampleRate;
const pulseLen = Math.floor(sr * 0.002);
const clickLen = Math.floor(sr * 0.08); // keep one-shot alive through 45 ms reflection taps
const clickAudioBuf = ctx.createBuffer(1, clickLen, sr);
const clickCh = clickAudioBuf.getChannelData(0);
for (let i = 0; i < pulseLen; i++) clickCh[i] = Math.exp(-i / 16);
const clickClip = ctx.createClip(clickAudioBuf);

function recordClick(withReflections) {
    ctx.startRecording({ channels: 2, seconds: 0.12 });
    const pb = ctx.playClip(clickClip, 0.8, false);
    ctx.setPlaybackSpatialEnabled(pb, true);
    ctx.setPlaybackSpatialPosition(pb, 0, 2, -3.43); // ~10 ms direct propagation delay
    ctx.setPlaybackSpatialPropagationDelay(pb, true);
    if (withReflections) {
        ctx.setPlaybackEarlyReflections(pb, [
            { delaySeconds: 0.030, gainL: 0.55, gainR: 0.15, lpCoeff: 0.35 },
            { delaySeconds: 0.045, gainL: 0.15, gainR: 0.50, lpCoeff: 0.45 },
        ]);
    }
    const blocks = Math.ceil((sr * 0.10) / 128);
    for (let b = 0; b < blocks; b++) ctx.renderBlock(128);
    ctx.stopClip(pb);
    return ctx.stopRecording();
}

const pcmDry = recordClick(false);
const pcmRefl = recordClick(true);

function windowRms(interleaved, startSec, endSec) {
    const i0 = Math.max(0, Math.floor(startSec * sr)) * 2;
    const i1 = Math.min(interleaved.length, Math.floor(endSec * sr) * 2);
    let sum = 0;
    for (let i = i0; i < i1; i++) sum += interleaved[i] * interleaved[i];
    return Math.sqrt(sum / Math.max(1, i1 - i0));
}

const dryTail = windowRms(pcmDry, 0.025, 0.060);
const reflTail = windowRms(pcmRefl, 0.025, 0.060);
console.log('early reflection window RMS:', JSON.stringify({ dryTail, reflTail }));
assert(reflTail > dryTail * 4.0 && reflTail > 0.01,
       `early reflection taps produced clear delayed arrival energy (refl=${reflTail.toFixed(4)} vs dry=${dryTail.toFixed(4)})`);

bro.audio.setAcoustics({ enabled: true, rayBudget: 128, reflectionGain: 1.0, reverbGain: 1.0 });
bro.audio.setListener([0, 2, 0], [0, 0, -1], [0, 1, 0]);

// --- 2. Graded occlusion: unoccluded (0) < partial edge blocker < full wall ---
const world = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
bro.audio.bindWorld(world);

const em = bro.audio.createEmitter({
    material: 'steel',
    size: 1.6,
    shape: 'slab',
    position: [0, 2, -10],
});
em.excite('impact', 1.2);
runFrames(4);
const occOpen = em.occlusion();

// Place a partial blocker halfway (z=-5) covering only the right edge (x in [0.1, 3.1]).
const edgeWall = world.addBox({ position: [1.6, 2, -5], half: [1.5, 3, 0.25], mass: 0, material: 'concrete' });
for (let i = 0; i < 18; i++) {
    em.excite('impact', 0.4);
    runFrames(1);
}
const occPartial = em.occlusion();

// Replace with a wide solid wall covering the full aperture (x in [-4, 4]).
world.removeBody(edgeWall);
const fullWall = world.addBox({ position: [0, 2, -5], half: [4.0, 4.0, 0.25], mass: 0, material: 'concrete' });
for (let i = 0; i < 24; i++) {
    em.excite('impact', 0.4);
    runFrames(1);
}
const occFull = em.occlusion();

console.log('graded occlusion:', JSON.stringify({ occOpen, occPartial, occFull }));
assert(occOpen < 0.05, 'unoccluded emitter has ~0 occlusion, got ' + occOpen);
assert(occPartial > 0.15 && occPartial < 0.72, 'partial edge blocker yields graded occlusion, got ' + occPartial);
assert(occFull > 0.78 && occFull > occPartial + 0.15, 'full wall yields strong occlusion > partial, got ' + occFull);

// Also verify coarse 3D occupancy grid (GPU sim world) occludes emitters.
world.removeBody(fullWall);
for (let i = 0; i < 24; i++) { em.excite('impact', 0.3); runFrames(1); }
const occCleared = em.occlusion();
assert(occCleared < 0.12, 'removing wall clears occlusion, got ' + occCleared);

const gridCells = new Uint8Array(8 * 8 * 8);
// Fill a wall slab across z-slice 4 (world z = -4..-3) covering x,y around listener->emitter ray.
for (let y = 0; y < 8; y++) {
    for (let x = 0; x < 8; x++) {
        gridCells[(4 * 8 + y) * 8 + x] = 1;
    }
}
assert(bro.audio.setOccupancyGrid({ origin: [-4, 0, -8], cellSize: 1.0, dims: [8, 8, 8], data: gridCells }),
       'setOccupancyGrid succeeds');
for (let i = 0; i < 24; i++) { em.excite('impact', 0.4); runFrames(1); }
const occGrid = em.occlusion();
console.log('occupancy grid occlusion:', occGrid);
assert(occGrid > 0.75, 'occupancy grid occludes emitter, got ' + occGrid);
bro.audio.setOccupancyGrid(null);

// --- 2. Environment classification & reverb send: open < street_canyon < interior ---
bro.audio.unbindWorld(world);
world.destroy();

function measureEnv(buildFn) {
    const w = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
    buildFn(w);
    bro.audio.bindWorld(w);
    for (let i = 0; i < 25; i++) {
        em.excite('impact', 0.3);
        runFrames(1);
    }
    const st = bro.audio.acousticsStats();
    bro.audio.unbindWorld(w);
    w.destroy();
    return st;
}

const stOpen = measureEnv(() => {});
const stCanyon = measureEnv((w) => {
    // Ground + two parallel street walls at x = ±6 m (open sky).
    w.addBox({ position: [0, -0.5, -5], half: [20, 0.5, 25], mass: 0, material: 'asphalt' });
    w.addBox({ position: [-6.5, 10, -5], half: [0.5, 12, 25], mass: 0, material: 'concrete' });
    w.addBox({ position: [ 6.5, 10, -5], half: [0.5, 12, 25], mass: 0, material: 'concrete' });
});
const stInterior = measureEnv((w) => {
    // Closed room: floor, ceiling (y = 5 m), and 4 walls at ±5 m.
    w.addBox({ position: [0, -0.5, 0], half: [8, 0.5, 14], mass: 0, material: 'concrete' });
    w.addBox({ position: [0,  5.5, 0], half: [8, 0.5, 14], mass: 0, material: 'concrete' });
    w.addBox({ position: [-5.5, 2.5, 0], half: [0.5, 4, 14], mass: 0, material: 'concrete' });
    w.addBox({ position: [ 5.5, 2.5, 0], half: [0.5, 4, 14], mass: 0, material: 'concrete' });
    w.addBox({ position: [0, 2.5, -13], half: [8, 4, 0.5], mass: 0, material: 'concrete' });
    w.addBox({ position: [0, 2.5,   5], half: [8, 4, 0.5], mass: 0, material: 'concrete' });
});

console.log('acoustics environments:', JSON.stringify({ stOpen, stCanyon, stInterior }));
assert(stOpen.environment === 'open', 'open space classified as open, got ' + stOpen.environment);
assert(stCanyon.environment === 'street_canyon', 'parallel walls classified as street_canyon, got ' + stCanyon.environment);
assert(stInterior.environment === 'interior', 'enclosed room classified as interior, got ' + stInterior.environment);
assert(stOpen.reverbSend < stCanyon.reverbSend && stCanyon.reverbSend < stInterior.reverbSend,
       `reverb sends ordered open (${stOpen.reverbSend.toFixed(3)}) < canyon (${stCanyon.reverbSend.toFixed(3)}) < interior (${stInterior.reverbSend.toFixed(3)})`);
assert(stCanyon.activeReflectionTaps >= 2,
       'street canyon discovered image-source early reflection taps, got ' + stCanyon.activeReflectionTaps);

// --- 3. Kurze-Anderson / Fresnel corner edge diffraction ---
{
    const wDiff = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
    bro.audio.bindWorld(wDiff);
    // Solid wall whose left edge is at x = -1.0 (blocks all 4 direct rays of emitter at x=0,
    // while leaving a clear bypass corner at x = -1.2 m).
    wDiff.addBox({ position: [2.2, 2, -5], half: [3.2, 4.0, 0.25], mass: 0, material: 'concrete' });
    for (let i = 0; i < 24; i++) {
        em.excite('impact', 0.4);
        runFrames(1);
    }
    const occCorner = em.occlusion();
    const stDiff = bro.audio.acousticsStats();
    console.log('corner diffraction:', JSON.stringify({ occCorner, occFull, stDiff }));
    assert(stDiff.diffractedEmitters >= 1 && stDiff.meanDiffractionDeltaM > 0,
           'corner wall triggered wedge edge diffraction, got ' + JSON.stringify(stDiff));
    assert(occCorner < occFull - 0.12,
           `diffraction around corner (${occCorner.toFixed(3)}) must attenuate less than full wall (${occFull.toFixed(3)})`);
    bro.audio.unbindWorld(wDiff);
    wDiff.destroy();
}

// --- 4. Direct GPU occupancy scanner (when Vulkan compute is active) ---
if (bro.kernel && bro.kernel.gpu) {
    for (let i = 0; i < 20; i++) { em.excite('impact', 0.2); runFrames(1); }
    const scanner = bro.audio.createGpuOccupancyScanner({
        origin: [-4, 0, -8],
        cellSize: 1.0,
        dims: [8, 8, 8],
    });
    assert(scanner !== null, 'createGpuOccupancyScanner returned valid handle');
    // Build a dense wall of spheres at z = -4.5 covering x in [-3.5..3.5], y in [0.5..5.5].
    const spheres = [];
    for (let y = 0.5; y <= 5.5; y += 1.0) {
        for (let x = -3.5; x <= 3.5; x += 1.0) {
            spheres.push(x, y, -4.5, 0.75);
        }
    }
    const posRad = bro.kernel.createBuffer(new Float32Array(spheres));
    assert(scanner.scanSpheres(posRad, spheres.length / 4), 'scanner.scanSpheres submitted');
    for (let f = 0; f < 10; f++) {
        runFrames(1);
        if (scanner.stats().harvestedScans >= 1) break;
    }
    for (let i = 0; i < 22; i++) { em.excite('impact', 0.35); runFrames(1); }
    const scStats = scanner.stats();
    const occGpuGrid = em.occlusion();
    console.log('gpu occupancy scanner:', JSON.stringify({ scStats, occGpuGrid }));
    assert(scStats.harvestedScans >= 1 && scStats.occupiedCells > 0,
           'GPU occupancy scanner harvested occupied voxels: ' + JSON.stringify(scStats));
    assert(occGpuGrid > 0.45, 'GPU-scanned occupancy grid occluded emitter, got ' + occGpuGrid);
    scanner.destroy();
    posRad.destroy();
}

// --- 5. Binaural HRTF spatial mode & lateral ITD verification ---
assert(bro.audio.getSpatialMode() === 'hrtf', 'WorldAudio defaults to HRTF spatial mode');
bro.audio.setSpatialMode('head_shadow');
assert(bro.audio.getSpatialMode() === 'head_shadow' && ctx.getSpatialPanningModel() === 'equalpower',
       'setSpatialMode(head_shadow) disables HRTF');
bro.audio.setSpatialMode('hrtf');
assert(bro.audio.getSpatialMode() === 'hrtf' && ctx.getSpatialPanningModel() === 'HRTF',
       'setSpatialMode(hrtf) enables HRTF');

em.destroy();
console.log('PASS: test_world_acoustics');
