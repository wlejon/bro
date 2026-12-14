// A fragment hook's s.glint: its emissive is light the surface sends on, not
// its own. A bright panel stands on a dark floor: as a lamp its light bounces
// onto the floor before it; as a glint the panel is as bright, and the floor
// as dark as with no bounce at all.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '160');
canvas.setAttribute('height', '120');
document.body.appendChild(canvas);
flush();

const PANEL = (glint) => `
module hook;
import mesh;
pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
    var out = s;
    out.emissive = vec3<f32>(0.9, 0.9, 0.9);
    out.glint = ${glint ? '1.0' : '0.0'};
    return out;
}`;

const mean = (img, x0, y0, x1, y1) => {
    let sum = 0, n = 0;
    for (let y = y0; y < y1; y++) for (let x = x0; x < x1; x++, n++) sum += img.data[4 * (y * img.width + x) + 1];
    return sum / n;
};

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setCamera({ fov: 50, near: 0.1, far: 100, position: [0, 2, 6], target: [0, 0.8, 0] });
    scene.setAmbient({ intensity: 0.02 });
    scene.setBounce({ intensity: 1 });
    scene.createMesh({ mesh: 'box', color: [0.8, 0.8, 0.8, 1], scale: [20, 0.1, 20], y: -0.05 });
    const panel = scene.createMesh({ mesh: 'box', color: [0.1, 0.1, 0.1, 1], scale: [3, 2, 0.2], y: 1 });
    const look = (glint) => {
        panel.setShader(PANEL(glint));
        const s = perf.settle();
        assert(s.settled, 'the panel settles: ' + JSON.stringify(s.pending));
        // (Then the bounce's frames: it gathers a share of its probes a
        // frame, which pendingWork does not report.)
        for (let i = 0; i < 160; i++) { advanceTime(16); flush(); }
        const img = scene.captureFrame();
        return { panel: mean(img, 70, 40, 90, 55), floor: mean(img, 60, 88, 100, 105) };
    };
    const lamp = look(false), glint = look(true);
    console.log(`panel ${lamp.panel.toFixed(1)} and ${glint.panel.toFixed(1)}, floor ${lamp.floor.toFixed(1)} by a lamp, ${glint.floor.toFixed(1)} by a glint`);
    assert(Math.abs(lamp.panel - glint.panel) < 6, 'the panel itself is as bright either way');
    assert(lamp.floor > glint.floor + 4, 'a lamp lights the floor before it, a glint does not');
}
