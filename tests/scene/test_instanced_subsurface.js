// An instanced mesh's `subsurface` lights a double-sided surface from behind, as a mesh's does.

const canvas = document.createElement('canvas');
canvas.width = 64; canvas.height = 64;
canvas.style.cssText = 'width:64px;height:64px';
document.body.appendChild(canvas);
flush();
const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    // A card facing the eye, the sun behind it.
    scene.createCamera({ position: [0, 0, 3], target: [0, 0, 0], fov: 40, active: true });
    scene.createLight({ type: 'directional', direction: [0, 0, 1], intensity: 4 });
    scene.setAmbient([0, 0, 0]);
    const card = new Mesh({
        positions: new Float32Array([-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0]),
        normals: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]),
        indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
    });
    const row = new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1]);
    const look = { color: [0.2, 0.8, 0.2], roughness: 1, doubleSided: true, castsShadow: false };
    const middle = () => {
        for (let i = 0; i < 4; i++) { advanceTime(16); flush(); }
        const img = scene.captureFrame(64, 64);
        return img.data[4 * (32 * img.width + 32) + 1];
    };
    const shown = (node) => { const g = middle(); node.destroy(); return g; };
    const plain = shown(scene.createInstancedMesh({ mesh: card, instances: row, ...look }));
    const lit = shown(scene.createInstancedMesh({ mesh: card, instances: row, subsurface: 0.8, ...look }));
    const mesh = shown(scene.createMesh({ mesh: card, subsurface: 0.8, ...look }));
    assert(lit > plain + 40, `the sun comes through the card: ${plain} without, ${lit} with`);
    assert(Math.abs(lit - mesh) <= 2, `as it does a mesh's: ${lit} instanced, ${mesh} a mesh`);
    console.log('[OK] test_instanced_subsurface');
}
