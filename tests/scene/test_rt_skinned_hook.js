// test_rt_skinned_hook.js: a skinned mesh whose `.bk` vertex hook moves its
// vertices is in the ray world where the hook has them, over its bones' pose,
// not where its bones alone would: rays (scene.raycastBatch, as its shadows
// and reflections are traced) hit it there and nowhere else. The hook is
// given its vertices' place in the mesh as made (`v.rest`).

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
    // The CPU ray world (no ray queries on MoltenVK, off under BRO_RAY_QUERY=0) knows no hook.
    skipTest('test_rt_skinned_hook: no hardware ray queries');
} else {
    scene.setCamera({ fov: 55, near: 0.1, far: 80, position: [0, 2, 12], target: [0, 2, 0], up: [0, 1, 0] });
    scene.createLight({ type: 'directional', direction: [-0.3, -0.8, -0.4], color: [1, 1, 1], intensity: 2.5 });

    // A box of half a metre about its origin, on one bone.
    const mesh = Mesh.box(0.5, 0.5, 0.5);
    mesh.computeNormals();
    const n = mesh.positions.length / 3, weights = new Float32Array(4 * n);
    for (let i = 0; i < n; i++) weights[4 * i] = 1;
    const bind = new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]);
    const skin = new bro.rigging.SkinData({ boneWeights: weights, boneIndices: new Uint32Array(4 * n), inverseBindMatrices: bind, boneCount: 1 });
    const node = scene.createSkinnedMesh({ mesh, skin, color: [0.8, 0.4, 0.2, 1] });
    // Its bone takes it 2 m up.
    node.setSkinningMatrices(new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 2, 0, 1]));

    // Straight back along -z from z = 8, at each [x, y]: how far to what is hit, or -1.
    const look = (places) => {
        const hits = scene.raycastBatch(new Float32Array(places.flatMap(([x, y]) => [x, y, 8])), new Float32Array(places.flatMap(() => [0, 0, -1])), 40);
        return places.map((_, i) => hits[i * (hits.length / places.length)]);
    };
    const hit = (d) => d > 7 && d < 8;
    const settle = (want) => waitUntil(() => { advanceTime(16); flush(); return want(); }, 20000);

    assert(settle(() => hit(look([[0, 2]])[0])), 'without a hook, it is where its bone has it');

    // The hook takes it 3 m to the right, its upper half (as made) a metre further.
    node.setShader({
        module: `
            module hook;
            import mesh;
            struct Params { aside: f32 }
            @binding(4, 0) var params: uniform<Params>;
            pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
                var out = v;
                out.pos.x += params.aside + select(v.rest.y > 0.0, 1.0, 0.0);
                return out;
            }`,
        uniforms: { aside: 3 },
    });
    assert(settle(() => hit(look([[3.5, 2]])[0])), 'with its hook, it is where the hook has it');
    const [bones, low, high, lean] = look([[0, 2], [2.7, 1.6], [4.3, 2.4], [2.7, 2.4]]);
    assert(!hit(bones), 'and no longer where its bone alone would have it');
    assert(hit(low) && hit(high), 'its lower and its upper half are each where the hook puts them');
    assert(!hit(lean), 'its upper half, by its place as made, has gone further');

    // It follows as the hook's uniforms change, and as its bone moves.
    node.setShaderUniform('aside', -4);
    node.setSkinningMatrices(new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 4, 0, 1]));
    assert(settle(() => hit(look([[-3.5, 4]])[0])), 'it follows its hook and its bone');
    assert(!hit(look([[3.5, 2]])[0]), 'and has left where it was');
}
