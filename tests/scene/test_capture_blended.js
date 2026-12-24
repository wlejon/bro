// A captureFrame and a screenshot hold all of the blended surfaces that come
// into view at once, though the pool their layers are kept in (scene_layers.h) is sized by
// what earlier renders took: one that overflows it has holes.

const S = 512;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(S));
canvas.setAttribute('height', String(S));
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setCamera({ fov: 45, near: 0.05, far: 100, position: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0] });
    const sheet = (size, z, color) =>
        scene.createMesh({ mesh: Mesh.box(size, size, 0.02), color, unlit: true, position: [0, 0, z] });
    sheet(0.2, 0, [0, 1, 0, 1]);
    assert(perf.settle() !== false, 'the scene settles');
    scene.captureFrame();

    for (let i = 0; i < 3; i++) sheet(12, i * 0.5, [1, 0, 0, 1]);
    const data = scene.captureFrame().data;
    let holes = 0;
    for (let i = 0; i < data.length; i += 4) if (data[i] < 250 || data[i + 3] < 250) holes++;
    assert(holes === 0, 'the sheets are whole in their first capture, got ' + holes + ' holes');

    // The page's own frame, read by a screenshot: more of them than ever.
    for (let i = 0; i < 12; i++) sheet(12, i * 0.1, [1, 0, 0, 1]);
    const page = frameImage();
    let missing = 0;
    for (let y = 20; y < S - 20; y++)
        for (let x = 20; x < S - 20; x++) if (page.data[(y * page.width + x) * 4] < 250 || page.data[(y * page.width + x) * 4 + 1] > 5) missing++;
    assert(missing === 0, 'the sheets are whole in the first screenshot, got ' + missing + ' holes');
    console.log('PASS: a capture holds all its blended surfaces');
}
