// The steady view (graphics.comfort.vignette / centerDot, the presenter's
// picture pass fed the 3D camera's motion by scene/camera_comfort.h):
//   - a centre dot is white at the window's centre, ringed dark, and a cross
//     reaches further; neither shows without 3D
//   - an "always" vignette darkens the corners at rest
//   - a "while moving" one leaves a still view alone and darkens the corners
//     while the camera turns, then lets go once it stops

document.body.style.margin = '0';
const W = 400, H = 300;
resize(W, H);
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(W));
canvas.setAttribute('height', String(H));
canvas.style.display = 'block';
document.body.appendChild(canvas);
flush();
const scn = canvas.getContext('scene');
if (!scn) missingGpuContext('scene');
else {
    bro.settings.reset('graphics.comfort', { scope: 'both' });
    scn.setDither(false);
    scn.setExposure({ mode: 'fixed', ev: 0 });   // the ground a mid grey
    const ground = scn.createMesh({ name: 'ground', data: Mesh.box(400, 1, 400), color: [0.8, 0.8, 0.8, 1] });
    ground.position = [0, -0.5, 0];
    scn.createLight({ type: 'directional' }).direction = [0.2, -1, 0.1];
    // Looking steeply down, turned `yaw` radians: all ground, any way it turns.
    const look = (yaw) => scn.setCamera({ mode: 'perspective', fov: 50, aspect: W / H, near: 0.1, far: 500,
        position: [0, 6, 0], target: [Math.sin(yaw) * 0.8, 0, Math.cos(yaw) * 0.8], up: [0, 1, 0] });
    look(0);
    assert(perf.settle().settled, 'the scene settles');
    // A frame presented, as a window would every 16 ms (headless draws only
    // when pixels are read).
    const frame = () => { advanceTime(16); getPixel(0, 0); };
    const lum = (p) => (p.r + p.g + p.b) / 3;
    const cx = W / 2, cy = H / 2;
    frame();
    const plainCentre = lum(getPixel(cx, cy)), plainCorner = lum(getPixel(6, 6));

    // The centre mark.
    bro.settings.set('graphics.comfort.centerDot', 'dot');
    bro.settings.set('graphics.comfort.centerDotSize', '6');
    frame();
    assert(lum(getPixel(cx, cy)) > 250, 'the dot is white at the centre (' + lum(getPixel(cx, cy)) + ')');
    assert(plainCentre > 80 && plainCentre < 220, 'the ground is a mid grey (' + plainCentre + ')');
    assert(lum(getPixel(cx + 3, cy)) < plainCentre - 60, 'ringed dark just outside it');
    assert(Math.abs(lum(getPixel(cx + 12, cy)) - plainCentre) < 6, 'and the picture past that untouched');
    bro.settings.set('graphics.comfort.centerDot', 'cross');
    frame();
    assert(lum(getPixel(cx + 7, cy)) > 250, 'a cross reaches further along its arm');
    assert(Math.abs(lum(getPixel(cx + 7, cy + 7)) - plainCentre) < 6, 'and not between the arms');
    shot('steady_cross.png');
    bro.settings.set('graphics.comfort.centerDot', 'off');

    // Always.
    bro.settings.set('graphics.comfort.vignette', 'always');
    bro.settings.set('graphics.comfort.vignetteStrength', '0.8');
    frame();
    const vc = lum(getPixel(6, 6));
    assert(vc < plainCorner * 0.5, 'always: the corners darkened at rest (' + vc + ' of ' + plainCorner + ')');
    assert(Math.abs(lum(getPixel(cx, cy)) - plainCentre) < 3, 'and the centre untouched');

    // While moving: the same turn with it off, then on.
    function turn(n) {
        let yaw = 0, min = 255;
        for (let i = 0; i < n; i++) { yaw += 0.06; look(yaw); frame(); min = Math.min(min, lum(getPixel(6, 6))); }
        return min;
    }
    bro.settings.set('graphics.comfort.vignette', 'off');
    look(0); frame();
    const turnedOff = turn(12);
    bro.settings.set('graphics.comfort.vignette', 'moving');
    look(0);   // (a jump back: it eases out over a second or so)
    for (let i = 0; i < 150; i++) frame();
    assert(Math.abs(lum(getPixel(6, 6)) - plainCorner) < 3,
           'while moving: a still view is untouched (' + lum(getPixel(6, 6)) + ' against ' + plainCorner + ')');
    const turnedOn = turn(12);
    assert(turnedOn < turnedOff - 40, 'while moving: the corners close in as it turns (' + turnedOn + ' against ' + turnedOff + ')');
    assert(waitUntil(() => { frame(); return Math.abs(lum(getPixel(6, 6)) - plainCorner) < 3; }), 'and open again once it stops');

    // No 3D, no mark.
    bro.settings.set('graphics.comfort.centerDot', 'dot');
    canvas.remove();
    document.body.style.background = 'rgb(40, 40, 40)';
    for (let i = 0; i < 30; i++) frame();
    assert(lum(getPixel(cx, cy)) < 60, 'no centre mark without 3D');
    bro.settings.reset('graphics.comfort', { scope: 'both' });
    console.log('PASS');
}

function shot(name) {
    if (typeof scriptArgs !== 'undefined' && scriptArgs.length) screenshot(scriptArgs[0] + '/' + name);
}
