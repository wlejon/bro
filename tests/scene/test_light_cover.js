// A directional light's cover map (setLightCover): the share of its light
// that reaches the ground through what lies over the scene. A map passing a
// tenth over its left half darkens the ground under that half, moved along
// the light's lean; moving its origin moves the shadow; null takes it off.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '200');
canvas.setAttribute('height', '120');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setAmbient({ intensity: 0 });
    // Straight down onto level ground, x across the frame.
    scene.setCamera({ fov: 60, near: 0.1, far: 500, position: [0, 60, 0.01], target: [0, 0, 0], up: [0, 0, -1] });
    const sun = scene.createLight({ type: 'directional', direction: [0, -1, 0], intensity: 1.5 });
    scene.createMesh({ mesh: 'box', color: [0.6, 0.6, 0.6, 1], scale: [400, 0.1, 400], y: -0.05 });

    const N = 64, cell = 4, map = new Float32Array(N * N);
    for (let j = 0; j < N; j++) for (let i = 0; i < N; i++) map[j * N + i] = i < N / 2 ? 0.1 : 1;
    const buffer = bro.kernel.createBuffer(map);
    const cover = { buffer, width: N, height: N, cell, origin: [-128, -128], altitude: 100 };
    const row = () => {
        advanceTime(16); flush();
        const f = scene.captureFrame(), at = (x) => f.data[4 * (60 * f.width + x)];
        return { left: at(20), right: at(180), middle: at(86) };
    };

    const open = row();
    assert(open.left > 60 && Math.abs(open.left - open.right) <= 4, `the ground is lit evenly with no cover (${open.left}, ${open.right})`);

    sun.setLightCover(cover);
    const under = row();
    assert(under.left < 0.2 * open.left, `a tenth of the light reaches the covered half (${under.left} of ${open.left})`);
    assert(Math.abs(under.right - open.right) <= 2, `the open half keeps its light (${under.right} of ${open.right})`);

    // The light leaning over x, from the left: what is at x = 0 has its light
    // through the map 50 m to its left, under cover, and x = 45 as well.
    sun.direction = [1, -1, 0];
    const leaning = row();
    assert(leaning.right < 0.2 * open.right, `the shadow leans as the light does (${leaning.right} of ${open.right})`);
    sun.direction = [0, -1, 0];

    sun.setLightCover({ ...cover, origin: [-228, -128] });
    const moved = row();
    assert(Math.abs(moved.left - open.left) <= 2, `the map moved on, the ground is open again (${moved.left} of ${open.left})`);

    sun.setLightCover({ ...cover, altitude: -10 });
    assert(Math.abs(row().left - open.left) <= 2, 'what stands over the map has the whole light');

    sun.setLightCover(null);
    assert(Math.abs(row().left - open.left) <= 2, 'null takes the cover off');

    let threw = false;
    try { sun.setLightCover({ ...cover, width: 128 }); } catch (e) { threw = e instanceof RangeError; }
    assert(threw, 'a buffer smaller than the map is a RangeError');
}
