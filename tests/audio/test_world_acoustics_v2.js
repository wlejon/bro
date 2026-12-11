// WorldAcoustics v2 + Stereo/Acoustics Replay + bro.ear.spatial integration test:
// 1. Canopy / porch environment classification (`environment === 'canopy'`, `roofShelter > 0.2`, `reverbSend >= 0.18`)
//    vs open (`<= 0.08`) vs interior (`>= 0.45`).
// 2. Glass / translucent mesh transmission (`0.15 < occGlass < occSolid - 0.15`).
// 3. InstancedMeshNode and VoxelWorldNode occlusion.
// 4. Automatic AudioContext spatial playback occlusion bridge (`bro.audio.bindScene` + `ctx.spatialSources()`).
// 5. Stereo binaural & acoustics-aware `bro.audio.renderReplay` verified with `bro.ear.spatial`.

const ctx = new AudioContext();
ctx.masterGain = 0.85;

bro.audio.setAcoustics({ enabled: true, rayBudget: 160, reflectionGain: 1.0, reverbGain: 1.0 });
bro.audio.setListener([0, 2, 0], [0, 0, -1], [0, 1, 0]);

// --- 1. Canopy vs Open vs Interior environment classification ---
function measureDynamicsEnv(buildFn) {
    const w = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
    buildFn(w);
    bro.audio.bindWorld(w);
    for (let i = 0; i < 24; i++) runFrames(1);
    const st = bro.audio.acousticsStats();
    bro.audio.unbindWorld(w);
    w.destroy();
    return st;
}

const openSt = measureDynamicsEnv((w) => {
    w.addBox({ position: [0, -0.5, 0], half: [25, 0.5, 25], mass: 0, material: 'concrete' });
});

const canopySt = measureDynamicsEnv((w) => {
    w.addBox({ position: [0, -0.5, 0], half: [25, 0.5, 25], mass: 0, material: 'concrete' });
    // Overhead canopy roof at y = 5 (3m above listener at y=2), 1 back wall
    w.addBox({ position: [0, 5.2, 0], half: [8, 0.3, 8], mass: 0, material: 'wood' });
    w.addBox({ position: [0, 2.5, 6], half: [8, 3.0, 0.3], mass: 0, material: 'concrete' });
});

const interiorSt = measureDynamicsEnv((w) => {
    w.addBox({ position: [0, -0.5, 0], half: [8, 0.5, 8], mass: 0, material: 'concrete' });
    w.addBox({ position: [0, 5.5, 0], half: [8, 0.5, 8], mass: 0, material: 'concrete' });
    w.addBox({ position: [-5, 2.5, 0], half: [0.4, 3.5, 8], mass: 0, material: 'concrete' });
    w.addBox({ position: [ 5, 2.5, 0], half: [0.4, 3.5, 8], mass: 0, material: 'concrete' });
    w.addBox({ position: [ 0, 2.5, -5], half: [8, 3.5, 0.4], mass: 0, material: 'concrete' });
    w.addBox({ position: [ 0, 2.5,  5], half: [8, 3.5, 0.4], mass: 0, material: 'concrete' });
});

console.log('acoustics environments:', JSON.stringify({ openSt, canopySt, interiorSt }));
assert(openSt.environment === 'open' && openSt.reverbSend <= 0.09 && openSt.roofShelter < 0.05,
       'open env expected open/<=0.09, got ' + JSON.stringify(openSt));
assert(canopySt.environment === 'canopy' && canopySt.reverbSend >= 0.18 && canopySt.roofShelter > 0.2,
       'canopy env expected canopy/>=0.18/roofShelter>0.2, got ' + JSON.stringify(canopySt));
assert(interiorSt.environment === 'interior' && interiorSt.reverbSend >= 0.45 && interiorSt.roofShelter > 0.2,
       'interior env expected interior/>=0.45, got ' + JSON.stringify(interiorSt));

// --- 2, 3, 4. SceneGraph glass transmission, InstancedMesh, VoxelWorld, and AudioContext playback bridge ---
const canvas = document.createElement('canvas');
canvas.setAttribute('width', '160');
canvas.setAttribute('height', '120');
document.body.appendChild(canvas);
flush();
const scene = canvas.getContext('scene');

if (scene) {
    bro.audio.bindScene(scene);
    bro.audio.setListener([0, 2, 0], [0, 0, -1], [0, 1, 0]);
    ctx.setListenerPosition(0, 2, 0);
    ctx.setListenerOrientation(0, 0, -1, 0, 1, 0);

    const em = bro.audio.createEmitter({
        material: 'steel',
        size: 1.0,
        shape: 'box',
        position: [0, 2, -10],
    });

    // 2a. Glass pane between listener and emitter
    const glassWall = scene.createMesh({
        name: 'WindowGlass',
        mesh: Mesh.box(10, 8, 0.2),
        color: [0.7, 0.85, 0.95, 0.35],
    });
    glassWall.setPosition(0, 2, -5);
    for (let i = 0; i < 24; i++) { em.excite('impact', 0.4); runFrames(1); }
    const occGlass = em.occlusion();

    // 2b. Solid opaque wall
    glassWall.visible = false;
    const solidWall = scene.createMesh({
        name: 'ConcreteBarrier',
        mesh: Mesh.box(10, 8, 0.4),
        color: [0.5, 0.5, 0.5, 1.0],
    });
    solidWall.setPosition(0, 2, -5);
    for (let i = 0; i < 28; i++) { em.excite('impact', 0.4); runFrames(1); }
    const occSolid = em.occlusion();

    console.log('glass vs solid occlusion:', JSON.stringify({ occGlass, occSolid }));
    assert(occGlass > 0.15 && occGlass < occSolid - 0.15,
           `glass transmission must be partial (${occGlass.toFixed(3)} vs solid ${occSolid.toFixed(3)})`);

    // 3a. InstancedMeshNode occlusion
    solidWall.visible = false;
    const instWall = scene.createInstancedMesh({
        name: 'InstancedPillarWall',
        mesh: Mesh.box(10, 8, 0.5),
        color: [0.6, 0.5, 0.4, 1.0],
    });
    instWall.setInstances(new Float32Array([
        1, 0, 0, 0,
        0, 1, 0, 2,
        0, 0, 1, -5,
        1, 1, 1, 1,
    ]));
    for (let i = 0; i < 28; i++) { em.excite('impact', 0.4); runFrames(1); }
    const occInst = em.occlusion();
    console.log('InstancedMesh occlusion:', occInst);
    assert(occInst > 0.45, 'InstancedMeshNode should occlude emitter, got ' + occInst);

    // 3b. VoxelWorldNode occlusion
    instWall.visible = false;
    const vd = bro.voxeldag.createWorld(scene);
    const solidArch = vd.addArchetypeFromBox([0.5, 0.5, 0.5, 1.0], 0);
    const reg = vd.addRegion({
        center: [0, 2, -5],
        right: [1, 0, 0],
        up: [0, 1, 0],
        forward: [0, 0, 1],
        voxelSize: 1.0,
        maxDepth: 2, // 16m cube
        castShadow: false,
    });
    // Place solid voxels across the region at depth 2 (4x4x4 cells, 4m each)
    for (let iy = 0; iy < 4; iy++) {
        for (let ix = 0; ix < 4; ix++) {
            vd.place(reg, ix, iy, 1, solidArch, 2);
        }
    }
    for (let i = 0; i < 28; i++) { em.excite('impact', 0.4); runFrames(1); }
    const occVoxel = em.occlusion();
    console.log('VoxelWorld occlusion:', occVoxel);
    assert(occVoxel > 0.45, 'VoxelWorldNode should occlude emitter, got ' + occVoxel);
    vd.clearRegion(reg);
    em.destroy();

    // 4. Automatic AudioContext spatial playback occlusion bridge
    solidWall.visible = true;
    const sr = ctx.sampleRate;
    const buf = ctx.createBuffer(1, Math.floor(sr * 0.5), sr);
    const ch0 = buf.getChannelData(0);
    let seed = 0x13572468;
    for (let i = 0; i < ch0.length; i++) {
        seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
        ch0[i] = ((seed >>> 8) / 8388608.0 - 1.0) * 0.4;
    }
    const clipId = ctx.createClip(buf);
    const pb = ctx.playClip(clipId, 0.8, true);
    ctx.setPlaybackSpatialEnabled(pb, true);
    ctx.setPlaybackSpatialPosition(pb, 0, 2, -9); // behind solidWall at z=-5
    for (let i = 0; i < 24; i++) runFrames(1);

    const sourcesBehind = ctx.spatialSources();
    const entryBehind = sourcesBehind.find((s) => s.id === pb);
    console.log('bridged AudioContext source behind wall:', JSON.stringify(entryBehind));
    assert(entryBehind && entryBehind.occlusion > 0.45,
           'AudioContext spatial playback behind wall should be auto-occluded, got ' + JSON.stringify(entryBehind));

    // Move in front of wall -> occlusion drops back down
    ctx.setPlaybackSpatialPosition(pb, 0, 2, -2);
    for (let i = 0; i < 24; i++) runFrames(1);
    const entryClear = ctx.spatialSources().find((s) => s.id === pb);
    console.log('bridged AudioContext source in front of wall:', JSON.stringify(entryClear));
    assert(entryClear && entryClear.occlusion < 0.15,
           'AudioContext spatial playback in front of wall should clear occlusion, got ' + JSON.stringify(entryClear));
    ctx.stopClip(pb);

    // 5. Stereo binaural + acoustics-aware bro.audio.renderReplay + bro.ear.spatial
    solidWall.visible = false;
    runFrames(2);
    bro.audio.startCapture();
    const emLat = bro.audio.createEmitter({
        material: 'wood',
        size: 0.9,
        shape: 'box',
        position: [3.214, 2.0, -3.830], // +40 deg right, distance 5.0m
    });
    const emLow = bro.audio.createEmitter({
        material: 'concrete',
        size: 1.8,
        shape: 'slab',
        position: [3.214, 2.0, -3.830], // co-located low-mid body for broadband spectrum
    });
    emLat.excite('scrape', 1.5, { simTime: 0.02 });
    for (let k = 0; k < 3; k++) {
        emLat.excite('impact', 1.4, { simTime: 0.05 + k * 0.22, strikerMaterial: 'steel' });
        emLow.excite('impact', 1.4, { simTime: 0.05 + k * 0.22, strikerMaterial: 'steel' });
    }
    const cap = bro.audio.stopCapture();
    emLat.destroy();
    emLow.destroy();

    const replayClear = bro.audio.renderReplay(cap, {
        duration: 0.9,
        sampleRate: 48000,
        stereo: true,
        acoustics: true,
        listener: [0, 2, 0],
        listenerForward: [0, 0, -1],
        listenerUp: [0, 1, 0],
    });
    assert(replayClear && replayClear.channels === 2 && replayClear.samples.length === Math.round(0.9 * 48000) * 2,
           'stereo replay must return 2-channel interleaved Float32Array');

    const spClear = bro.ear.spatial(replayClear);
    console.log('stereo replay clear spatial:', JSON.stringify({
        azimuthDeg: spClear.azimuthDeg, iacc: spClear.iacc,
        ildDb: spClear.ildDb, itdSec: spClear.itdSec,
        rightRmsDb: spClear.rightRmsDb,
        alignedCentroidHz: spClear.alignedCentroidHz,
    }));
    assert(spClear.channels === 2, 'ear.spatial saw stereo');
    assert(spClear.iacc > 0.75, 'stereo replay iacc > 0.75, got ' + spClear.iacc);
    assert(Math.abs(spClear.azimuthDeg - 40.0) < 8.0,
           'stereo replay azimuth near +40 deg, got ' + spClear.azimuthDeg);

    // Place a solid wall directly between listener [0,2,0] and emitter [3.214,2,-3.830]
    solidWall.visible = true;
    solidWall.setPosition(1.6, 2.0, -1.9);
    runFrames(2);
    const replayOcc = bro.audio.renderReplay(cap, {
        duration: 0.9,
        sampleRate: 48000,
        stereo: true,
        acoustics: true,
        listener: [0, 2, 0],
        listenerForward: [0, 0, -1],
        listenerUp: [0, 1, 0],
    });
    const spOcc = bro.ear.spatial(replayOcc);
    console.log('stereo replay occluded spatial:', JSON.stringify({
        azimuthDeg: spOcc.azimuthDeg, rightRmsDb: spOcc.rightRmsDb,
        alignedCentroidHz: spOcc.alignedCentroidHz,
        highBandShareDb: spOcc.highBandShareDb,
    }));
    assert(spOcc.rightRmsDb < spClear.rightRmsDb - 6.0,
           `occluded replay rightRmsDb (${spOcc.rightRmsDb.toFixed(1)}) should drop >= 6 dB below clear (${spClear.rightRmsDb.toFixed(1)})`);
    assert(spOcc.alignedCentroidHz < spClear.alignedCentroidHz * 0.90,
           `occluded replay alignedCentroidHz (${spOcc.alignedCentroidHz.toFixed(1)}) should drop below clear (${spClear.alignedCentroidHz.toFixed(1)})`);

    bro.audio.unbindScene();
}

document.body.removeChild(canvas);
flush();
console.log('PASS: test_world_acoustics_v2');
