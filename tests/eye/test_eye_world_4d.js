// 4D Perceptual Critic & GPU-Grounded bro.eye verification:
// 1. Full-res 16x16 tile flicker in bro.eye.motion catches an 8x8 blinking patch at 640x480.
// 2. GPU-depth-grounded bro.eye.probe sees .bk vertex-displaced geometry and VoxelWorldNode voxels.
// 3. Focus-ID-masked bro.eye.form isolates dark subject lighting from a bright emissive backdrop.
// 4. bro.eye.world 4D critic: clean scene passes (`ok === true`), while injected localized flicker,
//    azimuth inversion, and unoccluded wall behind opaque geometry trigger exact issue codes.

// --- 1. Full-res 16x16 tile flicker in bro.eye.motion ---
{
    const w = 640, h = 480;
    function makeBlinkFrame(bright) {
        const data = new Uint8ClampedArray(w * h * 4);
        for (let i = 0; i < w * h; i++) {
            data[i * 4 + 0] = 64;
            data[i * 4 + 1] = 68;
            data[i * 4 + 2] = 74;
            data[i * 4 + 3] = 255;
        }
        const v = bright ? 250 : 5;
        for (let y = 140; y < 148; y++) {
            for (let x = 200; x < 208; x++) {
                const o = (y * w + x) * 4;
                data[o + 0] = v;
                data[o + 1] = v;
                data[o + 2] = v;
            }
        }
        return new ImageData(data, w, h);
    }

    const frames = [true, false, true, false, true, false].map(makeBlinkFrame);
    const mot = bro.eye.motion(frames);
    console.log('motion tile flicker:', JSON.stringify({
        flickerScore: mot.flickerScore,
        tileFlickerMax: mot.tileFlickerMax,
        hotTileCount: mot.hotTileCount,
        worstTileRect: mot.worstTileRect,
    }));
    assert(mot.tileFlickerMax > 0.40, '8x8 blinking patch must yield tileFlickerMax > 0.40, got ' + mot.tileFlickerMax);
    assert(mot.hotTileCount >= 1, 'hotTileCount >= 1, got ' + mot.hotTileCount);
    const r = mot.worstTileRect;
    assert(r.x <= 207 && r.x + r.width >= 200 && r.y <= 147 && r.y + r.height >= 140,
           'worstTileRect should overlap (200..208, 140..148), got ' + JSON.stringify(r));
}

// --- 2, 3, 4. Live Vulkan 3D Scene checks ---
const canvas = document.createElement('canvas');
canvas.setAttribute('width', '320');
canvas.setAttribute('height', '240');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    console.log('SKIP GPU 3D checks (--no-gpu)');
} else {
    scene.setAmbient(0.28, 0.28, 0.32);
    scene.setCamera({
        fov: 55, near: 0.1, far: 100,
        position: [0, 0, 6],
        target: [0, 0, 0],
        up: [0, 1, 0],
    });
    const sun = scene.createLight({
        type: 'directional',
        direction: [-0.4, -0.7, -0.6],
        color: [1.0, 0.96, 0.9],
        intensity: 2.6,
    });

    // 2a. GPU-depth-grounded bro.eye.probe on .bk vertex-displaced mesh (+1.5 in +Z)
    const dispBox = scene.createMesh({
        name: 'DisplacedBox',
        mesh: Mesh.box(1.4, 1.4, 1.4),
        color: [0.8, 0.35, 0.25, 1.0],
        roughness: 0.5,
    });
    dispBox.setPosition(0, 0, 0);
    dispBox.setShader({
        module: `
            module hook;
            import mesh;
            pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
                var out = v;
                out.pos.z += 1.5;
                return out;
            }`,
    });
    const pDisp = bro.eye.probe(scene, {
        render: true,
        points: [{ x: 0.5, y: 0.5, label: 'center' }],
    });
    const cDisp = pDisp.samples[0];
    console.log('GPU-displaced probe:', JSON.stringify(cDisp));
    // Mesh.box(1.4,1.4,1.4) uses half-extents 1.4 -> undisplaced front face z=+1.4;
    // GPU +1.5 Z vertex displacement moves front face to z=+2.9.
    assert(cDisp.hit === true, 'displaced box must hit');
    assert(Math.abs(cDisp.point[2] - 2.9) < 0.18,
           'GPU-grounded probe z should match displaced front face (~2.9), got ' + cDisp.point[2]);
    assert(cDisp.nodeName === 'DisplacedBox', 'ID buffer resolved DisplacedBox, got ' + cDisp.nodeName);
    dispBox.visible = false;

    // 2b. GPU-depth-grounded bro.eye.probe on VoxelWorldNode
    const vd = bro.voxeldag.createWorld(scene);
    const vArch = vd.addArchetypeFromBox([0.3, 0.75, 0.4, 1.0], 0);
    const vReg = vd.addRegion({
        center: [0, 0, 0],
        right: [1, 0, 0],
        up: [0, 1, 0],
        forward: [0, 0, 1],
        voxelSize: 0.25,
        maxDepth: 1, // 2m cube spanning [-1, +1]
        castShadow: false,
    });
    for (let z = 0; z < 2; z++) {
        for (let y = 0; y < 2; y++) {
            for (let x = 0; x < 2; x++) {
                vd.place(vReg, x, y, z, vArch, 1);
            }
        }
    }
    const pVox = bro.eye.probe(scene, {
        render: true,
        points: [{ x: 0.5, y: 0.5, label: 'voxel' }],
    });
    const cVox = pVox.samples[0];
    console.log('VoxelWorld probe:', JSON.stringify(cVox));
    assert(cVox.hit === true && Math.abs(cVox.point[2] - 1.0) < 0.25 && cVox.distance > 4.5 && cVox.distance < 5.5,
           'VoxelWorld probe should hit front voxel face at z~1.0, got ' + JSON.stringify(cVox));
    vd.clearRegion(vReg);

    // 3. Focus-ID-masked bro.eye.form isolates dark sphere from bright emissive wall
    const brightWall = scene.createMesh({
        name: 'BrightBackdrop',
        mesh: Mesh.box(14, 10, 0.2),
        color: [0.98, 0.98, 0.98, 1.0],
        emissive: 1.8,
        roughness: 0.9,
    });
    brightWall.setPosition(0, 0, -2.5);

    const darkSphere = scene.createMesh({
        name: 'DarkSphere',
        mesh: Mesh.sphere(0.9, 24, 16),
        color: [0.05, 0.05, 0.06, 1.0],
        roughness: 0.85,
    });
    darkSphere.setPosition(0, 0, 0.8);

    const formRes = bro.eye.form(scene, { focus: 'DarkSphere', render: true });
    console.log('focus-masked form lighting:', JSON.stringify(formRes.lighting));
    assert(formRes.lighting && formRes.lighting.analyzed === true, 'form lighting analyzed');
    assert(formRes.lighting.highlightShare < 0.25,
           'DarkSphere lighting must not be polluted by BrightBackdrop, got highlightShare=' + formRes.lighting.highlightShare);

    // 4a. Clean bro.eye.world baseline
    brightWall.visible = false;
    darkSphere.color = [0.65, 0.55, 0.45, 1.0];
    const ground = scene.createMesh({
        name: 'Ground',
        mesh: Mesh.box(14, 0.4, 14),
        color: [0.45, 0.48, 0.42, 1.0],
        roughness: 0.75,
    });
    ground.setPosition(0, -1.2, 0);

    const cleanWorld = bro.eye.world(scene, { frames: 6, audio: false });
    console.log('bro.eye.world clean:', JSON.stringify({
        ok: cleanWorld.ok, score: cleanWorld.score,
        issues: cleanWorld.issues.map((i) => i.kind),
        temporal: cleanWorld.temporal,
    }));
    assert(cleanWorld.ok === true && cleanWorld.score >= 90 && cleanWorld.issues.length === 0,
           'clean static scene should pass bro.eye.world, got ' + JSON.stringify(cleanWorld.issues));

    // 4b. Injected localized flicker via step() callback
    const blinkCube = scene.createMesh({
        name: 'BlinkingIndicator',
        mesh: Mesh.box(0.55, 0.55, 0.55),
        color: [0.95, 0.95, 0.95, 1.0],
        emissive: 1.5,
    });
    blinkCube.setPosition(-1.6, 0.8, 1.0);
    const flickerWorld = bro.eye.world(scene, {
        frames: 6,
        audio: false,
        step(i) {
            blinkCube.emissive = (i % 2 === 0) ? 2.0 : 0.0;
            blinkCube.color = i % 2 === 0 ? [1.0, 1.0, 1.0, 1.0] : [0.02, 0.02, 0.02, 1.0];
        },
    });
    const flickerKinds = flickerWorld.issues.map((x) => x.kind);
    console.log('bro.eye.world injected flicker:', JSON.stringify({
        tileFlickerMax: flickerWorld.temporal.tileFlickerMax,
        lumaMoved: flickerWorld.temporal.staticSurfaceLumaMovedShare,
        kinds: flickerKinds,
    }));
    assert(flickerKinds.includes('localized-flicker') || flickerKinds.includes('surface-shimmer'),
           'injected blinking mesh must trigger localized-flicker or surface-shimmer, got ' + JSON.stringify(flickerKinds));
    blinkCube.visible = false;

    // 4c. Cross-modal azimuth inversion: audio panned LEFT (-40 deg) while visual source is on RIGHT (+4, 0, -2)
    const ctx = new AudioContext();
    const sr = ctx.sampleRate;
    const nFrames = 12288;
    const buf = ctx.createBuffer(1, nFrames, sr);
    const ch = buf.getChannelData(0);
    let seed = 0x24681357;
    for (let i = 0; i < nFrames; i++) {
        seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
        ch[i] = ((seed >>> 8) / 8388608.0 - 1.0) * 0.5;
    }
    const clipId = ctx.createClip(buf);
    ctx.setSpatialPanningModel('hrtf');
    ctx.setListenerPosition(0, 0, 6);
    ctx.setListenerOrientation(0, 0, -1, 0, 1, 0);
    ctx.startRecording({ channels: 2, seconds: 0.4 });
    const pbLeft = ctx.playClip(clipId, 0.9, false);
    ctx.setPlaybackSpatialEnabled(pbLeft, true);
    ctx.setPlaybackSpatialPosition(pbLeft, -4.0, 0.0, 1.0); // LEFT of camera at [0,0,6]
    for (let b = 0; b < Math.ceil(nFrames / 128); b++) ctx.renderBlock(128);
    ctx.stopClip(pbLeft);
    const leftStereo = ctx.stopRecording();

    const invWorld = bro.eye.world(scene, {
        frames: 1,
        audio: true,
        expectedAudioPosition: [4.0, 0.0, 1.0], // RIGHT of camera at [0,0,6]
        audioClip: { samples: leftStereo, sampleRate: sr, channels: 2 },
    });
    const invKinds = invWorld.issues.map((x) => x.kind);
    console.log('bro.eye.world azimuth inversion:', JSON.stringify({
        expected: invWorld.audiovisual.expectedAzimuthDeg,
        measured: invWorld.audiovisual.measuredAzimuthDeg,
        kinds: invKinds,
    }));
    assert(invWorld.ok === false && invWorld.audiovisual.azimuthMatch === false &&
           invKinds.includes('av-azimuth-inversion'),
           'left-panned audio for right visual source must flag av-azimuth-inversion, got ' + JSON.stringify(invKinds));

    // 4d. Unoccluded wall defect: active spatial playback behind opaque wall with acoustics off (occlusion=0)
    bro.audio.bindScene(scene);
    bro.audio.setAcoustics({ enabled: false });
    const blocker = scene.createMesh({
        name: 'OpaqueDivider',
        mesh: Mesh.box(10, 8, 0.4),
        color: [0.4, 0.4, 0.4, 1.0],
    });
    blocker.setPosition(0, 0, 2.0); // between camera z=6 and source z=-2
    const pbWall = ctx.playClip(clipId, 0.8, true);
    ctx.setPlaybackSpatialEnabled(pbWall, true);
    ctx.setPlaybackSpatialPosition(pbWall, 0.0, 0.0, -2.0);
    ctx.setPlaybackSpatialOcclusion(pbWall, 0.0);

    const wallWorld = bro.eye.world(scene, { frames: 1, audio: true });
    const wallKinds = wallWorld.issues.map((x) => x.kind);
    console.log('bro.eye.world unoccluded wall:', JSON.stringify({
        occlusionMatch: wallWorld.audiovisual.occlusionMatch,
        kinds: wallKinds,
    }));
    assert(wallWorld.ok === false && wallWorld.audiovisual.occlusionMatch === false &&
           wallKinds.includes('av-unoccluded-wall'),
           'active spatial playback behind wall with 0 occlusion must flag av-unoccluded-wall, got ' + JSON.stringify(wallKinds));

    ctx.stopClip(pbWall);
    bro.audio.setAcoustics({ enabled: true });
    bro.audio.unbindScene();
}

document.body.removeChild(canvas);
flush();
console.log('PASS: test_eye_world_4d');
