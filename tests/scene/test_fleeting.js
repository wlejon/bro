// A `fleeting` mesh (docs/scene-nodes-api.js): blended and in a new place each frame, it is there at its full strength
// under temporal antialiasing, which without it averages it away; it hides behind what is before it, leaves no trace,
// and a smaller render's is in the same place.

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
    scene.createMesh({ mesh: Mesh.box(20, 20, 0.05), color: [0.05, 0.05, 0.05, 1], emissive: 1, position: [0, 0, -2] });
    // (It stands before the right half.)
    scene.createMesh({ mesh: Mesh.box(3, 10, 0.05), color: [0.1, 0.1, 0.1, 1], emissive: 1, position: [3.2, 0, 1] });
    const streak = scene.createMesh({ mesh: Mesh.box(6, 0.04, 0.005), color: [0.9, 0.9, 0.9, 0.5], emissive: 1 });
    /** The brightest the streak's row gets, left and right, after a dozen frames each with it in another place. */
    const seen = () => {
        let img;
        for (let i = 0; i < 12; i++) { streak.position = [0, -1.8 + 0.3 * i, 0]; img = scene.captureFrame(); }
        const y = Math.round(60 - 1.5 / (6 * Math.tan(Math.PI / 6)) * 60), at = (x, y) => img.data[4 * (y * img.width + x)];
        const most = (x) => Math.max(...[-2, -1, 0, 1, 2].map((d) => at(x, y + d)));
        // (And what is left where it was two frames before.)
        return { left: most(30), right: most(95), before: at(30, y + 10) };
    };
    scene.setTemporalAA({ scale: 1, sharpness: 0 });
    const gathered = seen();
    streak.fleeting = true;
    const whole = seen();
    scene.setTemporalAA({ scale: 0.5, sharpness: 0 });
    const small = seen();
    scene.setTemporalAA(false);
    const plain = seen();
    console.log(JSON.stringify({ gathered, whole, small, plain }));
    assert(streak.fleeting === true, 'it reads back');
    assert(plain.left > 100, 'it is bright');
    assert(gathered.left < 0.5 * plain.left, 'gathered, most of it is lost');
    assert(Math.abs(whole.left - plain.left) <= 3, 'fleeting, all of it is there');
    assert(Math.abs(small.left - plain.left) <= 3, 'over a smaller render too');
    assert(Math.abs(whole.right - plain.right) <= 3 && whole.right < 40, 'hidden behind what stands before it');
    assert(Math.abs(whole.before - plain.before) <= 2, 'and nothing left where it was');
    console.log('test_fleeting: OK');
}
