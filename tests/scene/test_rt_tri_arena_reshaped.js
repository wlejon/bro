// test_rt_tri_arena_reshaped.js: a mesh given new vertices every frame (updateMesh, as a bending part is drawn) leaves
// nothing behind in the ray world: the triangle arena stays near what is alive.
// Exercises SceneRayWorld::dropFreedBlas (src/scene/vulkan/rt/scene_rt_blas.cpp).

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '160');
canvas.setAttribute('height', '120');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
const ball = Mesh.sphere(0.5, 128, 64), { positions, normals, indices } = ball, tris = indices.length / 3;
const node = scene && scene.createMesh({ positions, normals, indices, color: [0.8, 0.5, 0.3, 1] });

if (!scene) {
    missingGpuContext('scene');
} else if (!waitUntil(() => { advanceTime(16); flush(); return scene.rayQuery; })) {
    skipTest('test_rt_tri_arena_reshaped: no hardware ray queries');
} else {
    scene.setCamera({ fov: 55, near: 0.1, far: 80, position: [0, 0, 6], target: [0, 0, 0], up: [0, 1, 0] });
    let high = 0;
    for (let f = 0; f < 120; f++) {
        const moved = positions.slice();
        for (let i = 1; i < moved.length; i += 3) moved[i] += f / 60;
        node.updateMesh({ positions: moved, normals, indices });
        advanceTime(16); flush();
        high = Math.max(high, scene.cullStats().rtTriArena ?? 0);
    }
    console.log(`arena high-water ${high}, of ${tris} a mesh`);
    assert(high > 0 && high < 16 * tris, `the arena holds the frames in flight, not every shape there was (${high / tris} of them)`);
    const hits = scene.raycastBatch([0, 119 / 60, 5], [0, 0, -1], 20);
    assert(hits[0] > 4 && hits[0] < 5, `the newest shape is hit where it is now (got ${hits[0]})`);
    console.log('PASS');
}
