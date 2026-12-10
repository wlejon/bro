// A thing crossing before a volume far behind it (a bird before the clouds)
// hides it the render it comes, whole, and the volume is back the render it
// has gone: the volumes are marched a quarter of the pixels a render, and what
// the others held was marched past another surface.

const S = 128;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(S));
canvas.setAttribute('height', String(S));
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setCamera({ fov: 50, near: 0.1, far: 1000, position: [0, 0, 5], target: [0, 0, 0] });
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setDither(false);
    scene.setAmbient({ color: [0, 0, 0] });
    scene.createLight({ type: 'directional', intensity: 0 });
    const box = scene.createMesh({ mesh: Mesh.box(0.7, 0.7, 0.05), color: [0.02, 0.02, 0.02, 1], emissive: 1, castsShadow: false });
    scene.createVolume({
        module: `
            module hook;
            import volume;
            pub fn volume(ray: volume::Ray) -> volume::Light {
                // Solid and bright from 100 m on.
                if (ray.scene_dist < 100.0) { return volume::light(vec3<f32>(0.0), 1.0, 1e30); }
                return volume::light(vec3<f32>(0.8), 0.0, 100.0);
            }`,
    });
    for (let i = 0; i < 12; i++) scene.captureFrame();
    const at = (x) => S / 2 + x / (5 * Math.tan(25 * Math.PI / 180)) * S / 2;
    const mean = (img, cx, r) => {
        let s = 0, n = 0;
        for (let y = S / 2 - r; y <= S / 2 + r; y++) for (let x = Math.round(cx) - r; x <= Math.round(cx) + r; x++) { s += img.data[(y * S + x) * 4]; n++; }
        return s / n;
    };
    let hidden = 0, back = 255;
    for (let i = 0; i < 10; i++) {
        // Its own width and more each render.
        const x = -1.8 + 0.4 * i * 1;
        box.position = [x, 0, 0];
        const img = scene.captureFrame();
        hidden = Math.max(hidden, mean(img, at(x), 5));
        if (i >= 4) back = Math.min(back, mean(img, at(x - 0.9), 3));
    }
    console.log(`the box over the bright medium: ${hidden.toFixed(0)} at most; where it was: ${back.toFixed(0)} at least`);
    assert(hidden < 25, `the box hides what is behind it whole, as it comes (${hidden.toFixed(0)})`);
    assert(back > 185, `and what it hid is back when it has gone (${back.toFixed(0)})`);
    flush();
}

document.body.removeChild(canvas);
