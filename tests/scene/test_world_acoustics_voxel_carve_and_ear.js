// Milestone 5: Unified Geometry-Driven World Acoustics end-to-end test under Vulkan validation:
//   1. Sealed stone VoxelWorld chamber:
//        - Listener inside -> environmentState() detects 'interior' with high enclosure & indoor RT60.
//        - Listener outside -> emitter inside has high occlusion (> 0.65) and ZERO leaked wall reflections
//          (activeReflectionTaps === 0 thanks to bounce-to-listener visibility validation!).
//   2. `bro.audio.bindVoxelWorld(vd, { material: 'stone' })` + carving a doorway (`vd.clear`):
//        - Automatically fires a physical stone fracture excitation at the carved cell (`voxBind.count() > 0`).
//        - `VoxelWorldNode::regionsGeneration()` immediately invalidates acoustic caches so occlusion drops < 0.20!
//   3. Moving listener off-axis around the doorway corner triggers intermediate Kurze-Anderson diffraction
//      (`0.15 < occlusion < 0.80`, `diffractedEmitters >= 1`).
//   4. Offline `bro.audio.renderReplay(capture, { acoustics: true })` evaluated with `bro.ear.measure` and
//      `bro.ear.loudness`:
//        - Open doorway replay is measurably louder & brighter than sealed-chamber replay.
//        - Indoor `acoustics: true` replay exhibits a stronger late reflection/RT60 reverb tail than dry replay.

(async () => {
    const canvas = document.createElement('canvas');
    canvas.setAttribute('width', '64');
    canvas.setAttribute('height', '64');
    document.body.appendChild(canvas);
    flush();

    const scene = canvas.getContext('scene');
    if (!scene) {
        missingGpuContext('scene');
        return;
    }
    const audioCtx = new AudioContext();
    scene.setCamera({ fov: 50, near: 0.1, far: 100, position: [0, 1.8, 9.0], target: [0, 1.8, 0], up: [0, 1, 0] });

    // Build a 16m x 16m x 16m voxel region (voxelSize=0.5, maxDepth=3 -> extent = 0.5 * (4<<3) = 16m)
    // At targetDepth=3, there are 8x8x8 cells of 2.0m each spanning [-8..8] in x, y, z!
    // Center at [0, 4, 0] -> x:[-8..8], y:[-4..12], z:[-8..8]:
    //   iy=1 -> y:[-2..0] (floor)
    //   iy=2 -> y:[0..2]  (lower room interior)
    //   iy=3 -> y:[2..4]  (upper room interior)
    //   iy=4 -> y:[4..6]  (roof)
    // Chamber spans ix in [2..5] (x:[-4..4]), iz in [2..5] (z:[-4..4]):
    //   Hollow interior: ix in [3..4] (x:[-2..2]), iy in [2..3] (y:[0..4]), iz in [3..4] (z:[-2..2])!
    //   Solid 2m-thick stone shell on all 6 sides: ix=2, ix=5, iz=2, iz=5, iy=1 (floor), iy=4 (roof)!
    const vd = bro.voxeldag.createWorld(scene);
    const stoneArch = vd.addArchetypeFromBox([0.55, 0.55, 0.58, 1.0], 0);
    const reg = vd.addRegion({
        center: [0, 4, 0],
        right: [1, 0, 0],
        up: [0, 1, 0],
        forward: [0, 0, 1],
        voxelSize: 0.5,
        maxDepth: 3,
        castShadow: false,
    });

    for (let ix = 2; ix <= 5; ix++) {
        for (let iy = 1; iy <= 4; iy++) {
            for (let iz = 2; iz <= 5; iz++) {
                const isShell = (ix === 2 || ix === 5 || iy === 1 || iy === 4 || iz === 2 || iz === 5);
                if (isShell) {
                    vd.place(reg, ix, iy, iz, stoneArch, 3);
                }
            }
        }
    }
    flush();

    bro.audio.bindScene(scene);
    bro.audio.setAcoustics({ enabled: true, rayBudget: 256, reflectionGain: 1.0, reverbGain: 1.0, maxReflectionDistance: 30.0 });
    const voxBind = bro.audio.bindVoxelWorld(vd, { material: 'stone', gain: 1.0 });
    assert(voxBind && typeof voxBind.unbind === 'function' && voxBind.count() === 0, 'bindVoxelWorld failed');

    // Create a persistent bright steel emitter inside the sealed stone chamber at [0, 1.8, 0]
    const emitter = bro.audio.createEmitter({
        material: 'steel',
        shape: 'box',
        size: 0.4,
        mass: 3.0,
        position: [0.0, 1.8, 0.0],
    });
    assert(emitter && typeof emitter.excite === 'function', 'createEmitter failed');

    // Capture a deterministic stone impact event inside the chamber for offline renderReplay comparisons
    bro.audio.startCapture();
    emitter.excite('impact', 1.8, { contactHardness: 0.9 });
    advanceTime(16);
    flush();
    const replayCapture = bro.audio.stopCapture();
    assert(replayCapture && replayCapture.events.length >= 1, 'expected captured excitation event');

    // A knock on wood is over long before the room's tail is, which steel's own ring would hide.
    const knock = bro.audio.createEmitter({ material: 'wood', shape: 'box', size: 0.4, mass: 3.0, position: [0.0, 1.8, 0.0] });
    bro.audio.startCapture();
    knock.excite('impact', 1.8, { contactHardness: 0.9 });
    advanceTime(16);
    flush();
    const knockCapture = bro.audio.stopCapture();
    knock.destroy();

    // Helper: pump acoustics ticks with listener at `lpos` facing emitter
    const pumpAcoustics = (lpos, frames = 4) => {
        const dx = -lpos[0], dy = 1.8 - lpos[1], dz = -lpos[2];
        const len = Math.hypot(dx, dy, dz) || 1.0;
        bro.audio.setListener(lpos, [dx / len, dy / len, dz / len], [0, 1, 0]);
        emitter.excite('impact', 1.4, { contactHardness: 0.9 });
        for (let f = 0; f < frames; f++) {
            advanceTime(16);
            flush();
        }
    };

    // 1. Listener INSIDE the sealed stone chamber -> 'interior', high enclosure, substantial RT60
    pumpAcoustics([0.0, 1.8, 1.2], 5);
    const envIn = bro.audio.environmentState();
    assert(envIn.environment === 'interior', `expected interior inside sealed chamber, got ${envIn.environment}`);
    assert(envIn.enclosure > 0.75, `expected high indoor enclosure >0.75, got ${envIn.enclosure}`);
    assert(envIn.rt60Sec > 0.5, `expected indoor RT60 > 0.5s, got ${envIn.rt60Sec}`);

    // 2. Listener OUTSIDE sealed stone chamber at [0, 1.8, 8.5] -> high occlusion & ZERO leaked wall reflections!
    pumpAcoustics([0.0, 1.8, 8.5], 18);
    const envOut = bro.audio.environmentState();
    const stSealed = bro.audio.acousticsStats();
    const occSealed = stSealed.meanOcclusion;
    const tapsSealed = stSealed.activeReflectionTaps;
    assert(envOut.enclosure < envIn.enclosure, `expected outdoor enclosure (${envOut.enclosure}) < indoor (${envIn.enclosure})`);
    assert(occSealed > 0.65, `expected sealed stone chamber occlusion > 0.65, got ${occSealed}`);
    assert(tapsSealed === 0, `expected 0 leaked early reflections through sealed stone walls, got ${tapsSealed}`);

    // Render offline sealed replay from outside listener position
    const pcmSealed = bro.audio.renderReplay(replayCapture, {
        listener: [0.0, 1.8, 8.5],
        listenerForward: [0, 0, -1],
        duration: 0.6,
        sampleRate: 48000,
        stereo: true,
        acoustics: true,
    });
    const earSealed = bro.ear.measure(pcmSealed);
    const loudSealed = bro.ear.loudness(pcmSealed);

    // Render offline indoor replay (acoustics: true vs acoustics: false) to verify early reflections + FDN tail
    const pcmInWet = bro.audio.renderReplay(knockCapture, {
        listener: [0.0, 1.8, 1.2],
        listenerForward: [0, 0, -1],
        duration: 0.8,
        sampleRate: 48000,
        stereo: true,
        acoustics: true,
    });
    const pcmInDry = bro.audio.renderReplay(knockCapture, {
        listener: [0.0, 1.8, 1.2],
        listenerForward: [0, 0, -1],
        duration: 0.8,
        sampleRate: 48000,
        stereo: true,
        acoustics: false,
    });
    const tailRms = (pcm) => {
        const start = Math.floor(0.25 * 48000) * 2;
        let s = 0, c = 0;
        for (let i = start; i < pcm.length; i++) { s += pcm[i] * pcm[i]; c++; }
        return Math.sqrt(s / Math.max(1, c));
    };
    const tailWet = tailRms(pcmInWet.samples);
    const tailDry = tailRms(pcmInDry.samples);

    // 3. Carve a wide 4m x 4m doorway in the +Z wall (iz=5, ix=3..4, iy=2..3)
    const genBefore = stSealed.geometryGen;
    vd.clear(reg, 3, 2, 5, 3);
    vd.clear(reg, 4, 2, 5, 3);
    vd.clear(reg, 3, 3, 5, 3);
    vd.clear(reg, 4, 3, 5, 3);
    assert(voxBind.count() === 4, `expected 4 automatic voxel carve fracture events, got ${voxBind.count()}`);

    // Immediate cache invalidation via VoxelWorldNode::regionsGeneration() drops occlusion < 0.20!
    pumpAcoustics([0.0, 1.8, 8.5], 3);
    const stOpen = bro.audio.acousticsStats();
    assert(stOpen.geometryGen !== genBefore, 'expected geometryGen to change after carving voxel doorway');
    assert(stOpen.meanOcclusion < 0.20, `expected occlusion < 0.20 through carved doorway, got ${stOpen.meanOcclusion}`);

    // Offline replay through the carved doorway should be significantly louder & brighter!
    const pcmOpen = bro.audio.renderReplay(replayCapture, {
        listener: [0.0, 1.8, 8.5],
        listenerForward: [0, 0, -1],
        duration: 0.6,
        sampleRate: 48000,
        stereo: true,
        acoustics: true,
    });
    const earOpen = bro.ear.measure(pcmOpen);
    const loudOpen = bro.ear.loudness(pcmOpen);

    // 4. Move listener off-axis behind the +X doorway jamb (x=3.4, z=5.2): all 4 direct aperture rays
    //    hit the iz=5/ix=5 stone jamb while the bypass path bends around the open doorway -> Kurze-Anderson diffraction!
    pumpAcoustics([3.4, 1.8, 5.2], 14);
    const stCorner = bro.audio.acousticsStats();

    console.log('World Acoustics Voxel Carve & Ear:', JSON.stringify({
        envIn: { env: envIn.environment, enclosure: Number(envIn.enclosure.toFixed(2)), rt60: Number(envIn.rt60Sec.toFixed(2)) },
        envOut: { env: envOut.environment, enclosure: Number(envOut.enclosure.toFixed(2)), rt60: Number(envOut.rt60Sec.toFixed(2)) },
        occSealed: Number(occSealed.toFixed(3)),
        tapsSealed,
        occOpen: Number(stOpen.meanOcclusion.toFixed(3)),
        occCorner: Number(stCorner.meanOcclusion.toFixed(3)),
        cornerDiffracted: stCorner.diffractedEmitters,
        voxelCarveEvents: voxBind.count(),
        loudSealedDb: Number(earSealed.loudness.toFixed(2)),
        loudOpenDb: Number(earOpen.loudness.toFixed(2)),
        soneSealedNmax: Number(loudSealed.Nmax.toFixed(3)),
        soneOpenNmax: Number(loudOpen.Nmax.toFixed(3)),
        centroidSealedHz: Number(earSealed.centroidHz.toFixed(1)),
        centroidOpenHz: Number(earOpen.centroidHz.toFixed(1)),
        indoorTailWet: Number(tailWet.toFixed(5)),
        indoorTailDry: Number(tailDry.toFixed(5)),
    }));

    assert(stCorner.meanOcclusion > 0.15 && stCorner.meanOcclusion < 0.85,
        `expected intermediate corner diffraction occlusion in (0.15, 0.85), got ${stCorner.meanOcclusion}`);
    assert(stCorner.diffractedEmitters >= 1,
        `expected diffractedEmitters >= 1 at doorway corner, got ${stCorner.diffractedEmitters}`);
    assert(earOpen.loudness > earSealed.loudness + 3.0,
        `expected open doorway replay >3 dB louder than sealed (${earOpen.loudness} vs ${earSealed.loudness})`);
    assert(loudOpen.Nmax > loudSealed.Nmax * 1.25,
        `expected open doorway Zwicker Nmax loudness > sealed (${loudOpen.Nmax} vs ${loudSealed.Nmax})`);
    assert(earOpen.centroidHz > earSealed.centroidHz,
        `expected open doorway replay brighter than sealed (${earOpen.centroidHz} vs ${earSealed.centroidHz})`);
    assert(tailWet > 0.0005 && tailWet > tailDry * 4,
        `expected indoor acoustics:true reverb tail (${tailWet}) > dry (${tailDry})`);

    voxBind.unbind();
    emitter.destroy();
    bro.audio.unbindScene();
    audioCtx.close();
    console.log('PASS test_world_acoustics_voxel_carve_and_ear');
})();
