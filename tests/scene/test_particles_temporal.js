// 3D particles under temporal antialiasing (src/scene/vulkan/draw/pass_particles.h): drawn over the gathered frame,
// a small mote moving each frame is there at its full strength, as it is without the antialiasing, and leaves no
// trace where it was.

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
    // One mote, burst once and held (no motion of its own, no fading), moved by its node a step each frame.
    const motes = scene.createParticles3D({
        maxParticles: 1, loop: false, autoplay: false, blend: 'additive', space: 'local',
        lifetime: { min: 1000, max: 1000 }, size: { start: 0.3, end: 0.3 },
        color: { start: [0.9, 0.9, 0.9, 1], end: [0.9, 0.9, 0.9, 1] },
        velocity: { direction: [0, 1, 0], spread: 0, speed: 0, speedSpread: 0 }, gravity: [0, 0, 0],
    });
    motes.emit({ count: 1, position: [0, 0, 0] });
    /** The brightest the mote's pixel gets after a dozen frames each with it in another place, and what is left where it was. */
    const seen = () => {
        let img;
        for (let i = 0; i < 12; i++) { motes.position = [-1.8 + 0.3 * i, 0, 0]; img = scene.captureFrame(); }
        const at = (x, y) => img.data[4 * (y * img.width + x)];
        const px = (wx) => Math.round(60 + wx / (6 * Math.tan(Math.PI / 6)) * 60);
        const most = (x) => Math.max(...[-2, -1, 0, 1, 2].flatMap((dx) => [-2, -1, 0, 1, 2].map((dy) => at(x + dx, 60 + dy))));
        return { now: most(px(-1.8 + 0.3 * 11)), before: at(px(-1.8 + 0.3 * 9), 60) };
    };
    const plain = seen();
    scene.setTemporalAA({ scale: 1, sharpness: 0 });
    const gathered = seen();
    scene.setTemporalAA({ scale: 0.5, sharpness: 0 });
    const small = seen();
    scene.setTemporalAA(false);
    console.log(JSON.stringify({ plain, gathered, small }));
    assert(plain.now > 100, 'it is bright');
    assert(Math.abs(gathered.now - plain.now) <= 3, 'under temporal antialiasing, all of it is there');
    assert(Math.abs(small.now - plain.now) <= 3, 'over a smaller render too');
    assert(Math.abs(gathered.before - plain.before) <= 2, 'and nothing left where it was');
    console.log('test_particles_temporal: OK');
}
