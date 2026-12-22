// test_rt_tri_arena_large.js — more than 2M triangles alive in the ray world
// at once: six hook-lifted balls of half a million each. Every one of them is
// hit by a ray at its lifted pose, the last made as well as the first. (With
// an arena of 2M the last ones silently got no range: no ray met them, and
// they threw no shadow.)
// Exercises SceneRayWorld::ensureTriBuffer / allocTriRange
// (src/scene/vulkan/rt/scene_rt_blas.cpp).

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '160');
canvas.setAttribute('height', '120');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');

// `rayQuery` says a ray world is built, which the first frame with a mesh in it does.
function hasRays() {
    const seed = scene.createMesh({ mesh: Mesh.sphere(0.5, 8, 6) });
    const ok = waitUntil(() => { advanceTime(16); flush(); return scene.rayQuery; });
    seed.destroy();
    return ok;
}

if (!scene) {
    missingGpuContext('scene');
} else if (!hasRays()) {
    skipTest('test_rt_tri_arena_large: no hardware ray queries');
} else {
    scene.setCamera({ fov: 55, near: 0.1, far: 80, position: [0, 1, 8], target: [0, 1, 0], up: [0, 1, 0] });
    scene.createLight({ type: 'directional', direction: [-0.3, -0.8, -0.4], color: [1, 1, 1], intensity: 2.5 });

    // Lifted 2 m by its hook: a ray at the rest pose misses, at the lifted one hits.
    const hook = `
        module hook;
        import mesh;
        pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
            var out = v;
            out.pos = vec3<f32>(v.pos.x, v.pos.y + 2.0, v.pos.z);
            return out;
        }
    `;
    const ball = Mesh.sphere(0.5, 512, 512);
    ball.computeNormals();
    const MANY = 6, at = (k) => -3.75 + 1.5 * k;
    for (let k = 0; k < MANY; k++) {
        const n = scene.createMesh({ mesh: ball, module: hook, color: [0.8, 0.5, 0.3, 1] });
        n.setPosition(at(k), 0, 0);
        n.cullMargin = 3;
    }
    const origins = [], dirs = [];
    for (let k = 0; k < MANY; k++) { origins.push(at(k), 2, 5); dirs.push(0, 0, -1); }
    const near = () => { const hits = scene.raycastBatch(origins, dirs, 20.0), stride = hits.length / MANY; return Array.from({ length: MANY }, (_, k) => hits[k * stride]); };
    waitUntil(() => { advanceTime(16); flush(); return near().every((d) => d > 4 && d < 5); });
    const stats = scene.cullStats(), hits = near();
    console.log(`arena live ${stats.rtTriLive}, hits ${hits.map((d) => d.toFixed(2)).join(' ')}`);
    assert(stats.rtTriLive > 2097152, `more than 2M triangles are held at once (${stats.rtTriLive})`);
    hits.forEach((d, k) => assert(d > 4 && d < 5, `ball ${k} is hit at its lifted pose (got ${d})`));
    console.log('PASS');
}
