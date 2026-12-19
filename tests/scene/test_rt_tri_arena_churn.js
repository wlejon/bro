// test_rt_tri_arena_churn.js — the ray world's triangle arena under meshes
// that come and go, as a match's swarms do: rounds of hook-displaced meshes
// (each a dynamic BLAS with its own range of the arena) made, drawn and
// destroyed, until several times the arena's 2M triangles have passed
// through it. A destroyed mesh's range is given back once the frames that
// read it retire, so the newest mesh still gets a range and rays still hit
// it, and nothing in flight is cleared under the frame.
// Exercises SceneRayWorld::allocTriRange / releaseTriRange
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
    // Hook-displaced meshes reach the ray world only through hardware ray
    // queries (none on MoltenVK, off under BRO_RAY_QUERY=0): the arena is unused.
    skipTest('test_rt_tri_arena_churn: no hardware ray queries');
} else {
    scene.setCamera({ fov: 55, near: 0.1, far: 80, position: [0, 1, 6], target: [0, 1, 0], up: [0, 1, 0] });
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
    const ball = Mesh.sphere(0.5, 128, 64);
    ball.computeNormals();
    const tris = ball.indexCount ? ball.indexCount / 3 : 128 * 64 * 2;

    const ROUNDS = 36, PER = 8;
    let passed = 0, last = [], high = 0;
    for (let r = 0; r < ROUNDS; r++) {
        last = [];
        for (let k = 0; k < PER; k++) {
            const n = scene.createMesh({ mesh: ball, module: hook, color: [0.8, 0.5, 0.3, 1] });
            n.setPosition(-3.5 + k, 0, 0);
            n.cullMargin = 3;
            last.push(n);
        }
        for (let f = 0; f < 3; f++) { advanceTime(16); flush(); }
        passed += PER * tris;
        high = Math.max(high, scene.cullStats().rtTriArena ?? 0);
        if (r < ROUNDS - 1) for (const n of last) n.destroy();
    }
    console.log(`churned ${(passed / 1e6).toFixed(2)}M triangles through the arena`);
    assert(passed > 2 * 2097152, `the churn must pass the arena's size twice over (${passed})`);
    // Reused, the arena holds a few rounds' meshes (those still in flight), not every one made.
    const stats = scene.cullStats();
    console.log(`arena high-water ${high}, live now ${stats.rtTriLive}`);
    assert(high > 0 && high < 1000000, `the arena's high-water mark stays near what is alive at once (${high})`);
    assert(stats.rtTriLive <= stats.rtTriArena, 'live triangles fit in the arena');

    // The last round's meshes are in the ray world, at their lifted pose.
    const origins = [-3.5, 2, 5, 0.5, 2, 5];
    const dirs = [0, 0, -1, 0, 0, -1];
    const hits = scene.raycastBatch(origins, dirs, 20.0);
    console.log('hits', hits[0].toFixed(2), hits[9].toFixed(2));
    assert(hits[0] > 4 && hits[0] < 5, `the newest mesh is hit at its lifted pose (got ${hits[0]})`);
    assert(hits[9] > 4 && hits[9] < 5, `and its neighbour (got ${hits[9]})`);
    console.log('PASS');
}
