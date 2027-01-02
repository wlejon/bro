// test_set_transform_same.js — a node whose place, turn and size are written
// every frame, as they are, stands still: it is no moving caster, its shadow
// stays in the cached pages. One that is moved is.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '160');
canvas.setAttribute('height', '120');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setCamera({ fov: 55, near: 0.1, far: 80, position: [0, 4, 9], target: [0, 0, 0], up: [0, 1, 0] });
    const sun = scene.createLight({ type: 'directional', direction: [-0.3, -0.8, -0.4], color: [1, 1, 1], intensity: 2.5 });
    sun.castsShadow = true;
    scene.createMesh({ mesh: Mesh.box(12, 0.2, 12), color: [0.8, 0.8, 0.8, 1], position: [0, -0.1, 0] });
    const root = scene.createNode({ position: [1, 0, 0] });
    const box = scene.createMesh({ name: 'written', mesh: Mesh.box(1, 1, 1), color: [0.8, 0.4, 0.2, 1], position: [0, 0.5, 0] });
    root.add(box);
    const sign = scene.createMesh({ name: 'turned', mesh: Mesh.box(1, 1, 1), color: [0.3, 0.4, 0.8, 1], position: [-2, 0.5, 0] });

    const turn = [0, Math.sin(0.2), 0, Math.cos(0.2)];
    let x = 1, lean = 0.3;
    const frame = () => {
        root.setPosition(x, 0, 0);
        root.setRotation(...turn);
        root.setScale(1.5, 1.5, 1.5);
        sign.rotationX = lean;
        advanceTime(16);
        flush();
        return scene.cullStats().shadowMoving;
    };
    const moves = () => frame().includes('written'), turns = () => frame().includes('turned');
    assert(waitUntil(() => !moves()), 'written as it is, it comes to rest');
    for (let i = 0; i < 5; i++) assert(!moves(), 'and stays at rest, written every frame');
    x = 2;
    assert(waitUntil(moves), 'moved, it is a caster that moves');
    assert(waitUntil(() => !moves()), 'and at rest again');
    assert(waitUntil(() => !turns()), 'an angle written as it is turns nothing');
    for (let i = 0; i < 5; i++) assert(!turns(), 'and it stays at rest, its angle written every frame');
    lean = 0.6;
    assert(waitUntil(turns), 'turned, it is a caster that moves');
    assert(Math.abs(sign.rotationX - 0.6) < 1e-4, 'it leans as it was told: ' + sign.rotationX);
    assert(scene.exposureScale === scene.cullStats().exposureScale && scene.exposureEv === scene.cullStats().exposureEv, 'the exposure by itself is the one in the counters');
    const [px] = root.position;
    assert(px === 2, 'it is where it was put: ' + px);
    console.log('test_set_transform_same: OK');
}
