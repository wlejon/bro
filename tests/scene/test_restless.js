// A `restless` mesh (docs/scene-nodes-api.js): blended, a pattern running over it keeps its contrast under temporal
// antialiasing, which otherwise averages it flat; another beside it is gathered as ever.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '120');
canvas.setAttribute('height', '120');
document.body.appendChild(canvas);
flush();
const scene = canvas.getContext('scene');
if (!scene) missingGpuContext('scene');
else run();

function run() {
    scene.setBounce(false);
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setDither(false);
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 6], target: [0, 0, 0], up: [0, 1, 0] });
    scene.createLight({ type: 'directional', intensity: 0 });
    scene.createMesh({ mesh: Mesh.box(20, 20, 0.05), color: [0.05, 0.05, 0.05, 1], emissive: 1, position: [0, 0, -0.5] });
    // Bars two pixels high, one each five.
    const pixel = 2 * 6 * Math.tan(Math.PI / 6) / 120, positions = [], normals = [], indices = [];
    for (let i = -14; i <= 14; i++) {
        const y = 5 * i * pixel, k = positions.length / 3;
        for (const [u, v] of [[-1, -1], [1, -1], [-1, 1], [1, 1]]) { positions.push(1.2 * u, y + v * pixel, 0); normals.push(0, 0, 1); }
        indices.push(k, k + 1, k + 2, k + 2, k + 1, k + 3);
    }
    const bars = (x) => scene.createMesh({ mesh: new Mesh({ positions: new Float32Array(positions), normals: new Float32Array(normals), indices: new Uint32Array(indices) }), color: [0.9, 0.9, 0.9, 0.5], emissive: 1, position: [x, 0, 0] });
    const one = bars(-1.6), other = bars(1.6);
    /** From the darkest to the brightest of each, its bars having run on a pixel a frame. */
    const contrast = () => {
        let img;
        for (let i = 0; i < 43; i++) { for (const b of [one, other]) b.position = [b.position[0], (i % 5) * pixel, 0]; img = scene.captureFrame(); }
        return [30, 90].map((x) => { const row = Array.from({ length: 20 }, (_, y) => img.data[4 * ((50 + y) * img.width + x)]); return Math.max(...row) - Math.min(...row); });
    };
    scene.setTemporalAA(false);
    const bare = contrast();
    scene.setTemporalAA({ scale: 1, sharpness: 0 });
    const gathered = contrast();
    one.restless = true;
    scene.setTemporalAA(false);
    scene.captureFrame();
    scene.setTemporalAA({ scale: 1, sharpness: 0 });
    const now = contrast();
    console.log(JSON.stringify({ bare, gathered, now }));
    assert(one.restless === true && other.restless === false, 'it reads back');
    assert(gathered[0] < 0.35 * bare[0], 'gathered, the pattern is averaged away');
    assert(now[0] > 2 * gathered[0], 'restless, it is seen to run');
    assert(Math.abs(now[1] - gathered[1]) < 4, 'the one beside it is as it was');
    console.log('test_restless: OK');
}
