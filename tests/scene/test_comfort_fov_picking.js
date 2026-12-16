// The viewer's field of view (graphics.comfort.fov) widens what is drawn,
// and picking follows what is drawn: projectLocal lands on the object where
// it shows, unprojectLocal + raycast through that pixel hits it, while
// scene.camera's fov still reads back the app's own value.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '200');
canvas.setAttribute('height', '200');
canvas.style.display = 'block';
document.body.style.margin = '0';
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    bro.settings.reset('graphics');
    scene.setBounce(false);
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setCamera({ fov: 50, near: 0.1, far: 100, position: [0, 0, 8], target: [0, 0, 0], up: [0, 1, 0] });
    scene.createLight({ type: 'directional', intensity: 0 });
    // A red marker off centre, on a black field.
    const marker = scene.createMesh({ mesh: Mesh.box(0.4, 0.4, 0.4), color: [1, 0, 0, 1], emissive: 1, x: 2, y: 1.2 });
    const set = (k, v) => { bro.settings.set(k, v); advanceTime(16); };

    // Where the marker is drawn: the centroid of its red pixels.
    function drawnAt() {
        const img = getPixels(0, 0, 200, 200);
        let sx = 0, sy = 0, n = 0;
        for (let y = 0; y < 200; y++)
            for (let x = 0; x < 200; x++) {
                const i = (y * 200 + x) * 4;
                if (img.data[i] > 150 && img.data[i + 1] < 60) { sx += x; sy += y; n++; }
            }
        return n ? { x: sx / n, y: sy / n, n } : null;
    }
    function check(label) {
        const seen = drawnAt();
        assert(seen, label + ': the marker is drawn');
        if (!seen) return null;
        const p = scene.projectLocal(2, 1.2, 0);
        assert(p && Math.hypot(p.x - seen.x, p.y - seen.y) < 2,
               `${label}: projectLocal lands on it (${p && p.x.toFixed(1)},${p && p.y.toFixed(1)} vs ${seen.x.toFixed(1)},${seen.y.toFixed(1)})`);
        const ray = scene.unprojectLocal(seen.x, seen.y);
        const hit = ray && scene.raycast(ray.origin, ray.dir, 100);
        assert(hit && hit.node === marker, label + ': a pick through where it shows hits it');
        return seen;
    }

    const narrow = check('the app\'s view');
    set('graphics.comfort.fov', 1.6);
    const wide = check('a wider view');
    assert(narrow && wide && wide.n < narrow.n * 0.7, `drawn smaller in the wider view (${narrow && narrow.n} -> ${wide && wide.n} px)`);
    set('graphics.comfort.fov', 0.7);
    check('a narrower view');

    // A camera node: drawn wider, its fov the app's own.
    const cam = scene.createCamera({ fov: 50, near: 0.1, far: 100, position: [0, 0, 8], target: [0, 0, 0] });
    scene.setActiveCamera(cam);
    set('graphics.comfort.fov', 1.6);
    check('a camera node, wider');
    assert(Math.abs(cam.fov - 50) < 1e-3, 'the node reads the app\'s fov: ' + cam.fov);
    bro.settings.reset('graphics');
    advanceTime(16);
}

document.body.removeChild(canvas);
console.log('PASS comfort fov picking');
