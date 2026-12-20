// Ray-traced reflections leave nothing behind what moves: a post goes by before
// a mirror floor, and then the eye goes round it. Each render as it was drawn in
// play is held against the same moment once all of it has stood still.
const canvas = document.createElement('canvas');
canvas.setAttribute('width', '320');
canvas.setAttribute('height', '200');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
(() => {
    if (!scene) { missingGpuContext('scene'); return; }
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setExposure({ mode: 'fixed', ev: 0 });
    scene.setTemporalAA(false);
    scene.setSSR({ enabled: true });
    scene.createLight({ type: 'directional', intensity: 0 });
    // (A bright wall behind a black mirror: the floor is as bright as the wall, the post dark.)
    scene.createMesh({ mesh: Mesh.box(60, 0.2, 60), y: -0.1, color: [1, 1, 1, 1], metallic: 1, roughness: 0.03 });
    scene.createMesh({ mesh: Mesh.box(60, 20, 0.2), y: 10, z: -12, color: [0.6, 0.6, 0.6, 1], emissive: 1 });
    const post = scene.createMesh({ mesh: Mesh.box(0.4, 2.4, 0.4), y: 1.4, color: [0.02, 0.02, 0.02, 1], roughness: 0.5 });
    const look = (turn) => scene.setCamera({
        fov: 45, near: 0.1, far: 100, up: [0, 1, 0], target: [0, 0.6, 0],
        position: [6 * Math.sin(turn), 2.2, 6 * Math.cos(turn)],
    });
    const step = (n) => { for (let i = 0; i < n; i++) { advanceTime(1000 / 60); flush(); } };
    const take = () => Uint8Array.from(scene.toImageData().data);
    const late = (name, go) => {
        go(0); step(40);
        for (let k = 1; k <= 12; k++) { go(k / 12); step(1); }
        const moving = take(); step(60);
        const still = take();
        let many = 0;
        for (let i = 0; i < still.length; i += 4) if (Math.abs(moving[i] - still[i]) > 24) many++;
        const share = 100 * many / (still.length / 4);
        console.log(`${name}: ${share.toFixed(2)}% of it came late`);
        assert(share < 0.6, `${name} leaves nothing behind it (${share.toFixed(2)}%)`);
    };
    look(0); step(1);
    if (!scene.rayQuery) { console.log('skipped: no hardware ray queries here'); return; }
    late('what goes by', (u) => { post.x = -1.2 + 2.4 * u; });
    post.x = 0;
    late('the eye going round', (u) => look(0.9 * u));
})();
