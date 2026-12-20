// The bounce light (scene.setBounce): the light the surfaces send onto each
// other. A red wall faces a low sun; a white wall stands beside it, its face
// turned from the sun and under a roof slab. The red wall's light reaches the
// white wall and the floor in front of it, so with the bounce on those grey
// surfaces turn red; off, they keep their grey. The bounce gathers over
// frames, so each setting is given frames to settle before it is read.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '240');
canvas.setAttribute('height', '160');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setCamera({ fov: 55, near: 0.1, far: 300, position: [6, 3, 9], target: [0, 1.5, 0], up: [0, 1, 0] });
    const sun = scene.createLight({ type: 'directional', direction: [-0.8, -0.5, -0.3], intensity: 3, castShadow: true });
    scene.setAmbient({ color: [0.03, 0.03, 0.03] });
    scene.createMesh({ mesh: 'box', color: [0.8, 0.8, 0.8, 1], scale: [30, 0.1, 30], y: -0.05 });
    scene.createMesh({ mesh: 'box', color: [0.85, 0.1, 0.08, 1], scale: [0.2, 4, 6], x: -3, y: 2 });
    scene.createMesh({ mesh: 'box', color: [0.9, 0.9, 0.9, 1], scale: [6, 4, 0.2], y: 2, z: -3 });
    scene.createMesh({ mesh: 'box', color: [0.5, 0.5, 0.5, 1], scale: [7, 0.2, 3], x: 0.5, y: 4.1, z: -1.6 });

    // The pipelines and the sun's shadow pages first (perf.settle), then the
    // bounce's own frames: it gathers a share of its probes a frame, which
    // pendingWork does not report, so a fixed run of them.
    const settle = () => {
        const s = perf.settle();
        assert(s.settled, 'the scene settles: ' + JSON.stringify(s.pending));
        for (let i = 0; i < 40; i++) { advanceTime(16); flush(); }
    };

    scene.setBounce(false);
    settle();
    const off = scene.captureFrame();
    scene.setBounce({ intensity: 1 });
    settle();
    const on = scene.captureFrame();

    // Grey surfaces (red and green alike when off) that the bounce reddens.
    let grey = 0, reddened = 0, nonFinite = 0;
    for (let i = 0; i < off.data.length; i += 4) {
        const r0 = off.data[i], g0 = off.data[i + 1];
        const r1 = on.data[i], g1 = on.data[i + 1];
        if (r0 > 4 && Math.abs(r0 - g0) <= 3) {
            grey++;
            if ((r1 - g1) - (r0 - g0) >= 6) reddened++;
        }
        // (A NaN or infinity from the probes shows as black or white.)
        if ((r1 === 0 && r0 > 40) || (r1 === 255 && r0 < 200)) nonFinite++;
    }
    console.log(`grey ${grey}, reddened by the bounce ${reddened}, broken ${nonFinite}`);
    assert(grey > 2000, `the scene shows grey surfaces (${grey} px)`);
    assert(reddened > grey * 0.05, `the red wall's light reddens the grey surfaces near it (${reddened} of ${grey} px)`);
    assert(nonFinite === 0, `no pixel turns black or white with the bounce (${nonFinite} px)`);

    // Lit in lux and exposed for it, the same scene is the same picture: what a
    // surface sends is not held to what is bright in display units.
    const LUX = 20000;
    sun.intensity = 3 * LUX;
    scene.setAmbient({ color: [0.03 * LUX, 0.03 * LUX, 0.03 * LUX] });
    scene.setExposure({ mode: 'fixed', ev: Math.log2(LUX / 1.2) });
    settle();
    const lux = scene.captureFrame();
    let off_by = 0;
    for (let i = 0; i < on.data.length; i++) off_by += Math.abs(on.data[i] - lux.data[i]);
    off_by /= on.data.length * 0.75;
    console.log(`in lux, off by ${off_by.toFixed(2)} of 255 on average`);
    assert(off_by < 1.5, `the bounce is the same in lux as in display units (off by ${off_by.toFixed(2)})`);
    sun.intensity = 3;
    scene.setAmbient({ color: [0.03, 0.03, 0.03] });
    scene.setExposure({ mode: 'fixed', ev: Math.log2(1 / 1.2) });
    settle();

    // Settled, a still view holds still: the voxels keep running means and
    // the probes cast the same rays every update, so nothing shimmers.
    for (let i = 0; i < 120; i++) { advanceTime(16); flush(); }
    const a = scene.captureFrame();
    advanceTime(16); flush();
    const b = scene.captureFrame();
    let changed = 0;
    for (let i = 0; i < a.data.length; i += 4) {
        const d = Math.abs(a.data[i] - b.data[i]) + Math.abs(a.data[i + 1] - b.data[i + 1]) +
                  Math.abs(a.data[i + 2] - b.data[i + 2]);
        if (d > 6) changed++;
    }
    console.log(`changed between settled frames: ${changed} px`);
    assert(changed <= a.data.length / 4 / 500, `a settled still view holds still (${changed} px changed)`);

    // The sun goes out: its bounce goes with it at once, rather than staying
    // held in the voxels (the voxels are lit again every frame by the light
    // as it is, and the probes all traced again when it changes sharply).
    // Against the same dark scene with no bounce at all, nothing is left of
    // the red wall's light two frames on.
    sun.intensity = 0;
    scene.setBounce(false);
    settle();
    const darkOff = scene.captureFrame();
    scene.setBounce({ intensity: 1 });
    sun.intensity = 3;
    settle();
    sun.intensity = 0;
    advanceTime(16); flush();
    advanceTime(16); flush();
    const darkOn = scene.captureFrame();
    let red = 0;
    for (let i = 0; i < darkOn.data.length; i += 4) {
        const was = darkOff.data[i] - darkOff.data[i + 1];
        const is = darkOn.data[i] - darkOn.data[i + 1];
        if (is - was >= 6) red++;
    }
    console.log(`reddened two frames after the sun went out: ${red} px`);
    assert(red <= darkOn.data.length / 4 / 500, `the sun's bounce goes when the sun does (${red} px still red)`);
    sun.intensity = 3;

    // Turned off again, the frame is as it was before it was on.
    scene.setBounce(false);
    settle();
    const again = scene.captureFrame();
    let maxDelta = 0;
    for (let i = 0; i < off.data.length; i++) maxDelta = Math.max(maxDelta, Math.abs(off.data[i] - again.data[i]));
    assert(maxDelta <= 1, `off again renders as before (maxDelta=${maxDelta})`);
}
