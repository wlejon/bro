// Two lines a picture must not have. A ribbed wall in the sun, its ribs about
// a pixel wide, seen from the sun's side, is lit all over: a contact ray that
// starts inside a rib darkens that pixel. And over a groundWater planet the sky runs into the sea: a row
// of the sky's table read half over the horizon drew a dark line there.
const cv = document.createElement('canvas');
cv.width = 960; cv.height = 540;
document.body.appendChild(cv);
flush();
const scene = cv.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    const sun = scene.createLight({ type: 'directional', direction: [-0.55, -0.62, -0.5], color: [1, 0.94, 0.84], intensity: 110000 });
    sun.castsShadow = true;
    scene.setExposure({ mode: 'auto' });
    scene.setAtmosphere({ turbidity: 2.2, groundWater: true, groundAlbedo: [0.02, 0.06, 0.07] });
    const wall = [scene.createMesh({ mesh: Mesh.box(6, 1.3, 0.05), color: [0.75, 0.2, 0.1] })];
    for (let i = 0; i < 44; i++)
        wall.push(scene.createMesh({ mesh: Mesh.box(0.06, 1.2, 0.0225), color: [0.75, 0.2, 0.1], position: [-5.8 + i * 0.27, 0, 0.0725] }));
    const settle = () => { const r = perf.settle(); assert(r.settled, 'settles: ' + JSON.stringify(r.pending)); };

    // Ribs: in the wall's middle no pixel is far under the brightest.
    let img, d;
    for (const eye of [[28, 24, 60], [0, 30, 60]]) {
        scene.setCamera({ position: eye, target: [0, 0, 0], fov: 40, near: 0.2, far: 4000 });
        settle();
        img = scene.captureFrame(); d = img.data;
        let low = 255, high = 0;
        for (let y = 266; y < 274; y++) for (let x = 460; x < 500; x++) {
            const v = d[4 * (y * 960 + x)];
            low = Math.min(low, v); high = Math.max(high, v);
        }
        assert(high > 100, `the wall is lit (${high})`);
        assert(low > 0.8 * high, `no dark pixels on a ribbed wall in the sun (${low} beside ${high}, from ${eye})`);
    }

    // Horizon: no row stands off from both the rows about it.
    for (const w of wall) w.visible = false;
    for (const eye of [3, 29]) {
        scene.setCamera({ position: [0, eye, 0], target: [-36, eye - 6, -35], fov: 60, near: 0.2, far: 4000 });
        settle();
        img = scene.captureFrame(); d = img.data;
        let odd = 0;
        for (let y = 100; y < 400; y++) for (let x = 0; x < 960; x++) {
            const i = 4 * (y * 960 + x), u = i - 8 * 960, v = i + 8 * 960;
            if (Math.abs(d[i] - (d[u] + d[v]) / 2) + Math.abs(d[i + 1] - (d[u + 1] + d[v + 1]) / 2) > 30) odd++;
        }
        assert(odd === 0, `no line along the horizon from ${eye} m (${odd} pixels)`);
    }
}
