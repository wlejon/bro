// test_rt_hook_reshaped.js: a mesh whose `.bk` hook leaves its vertices where
// they are is in the ray world as updateMesh() last made it, also when the new
// mesh has as many vertices and indices as the old: rays (scene.raycastBatch,
// as its shadows and reflections are traced) hit it there and nowhere else.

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
    skipTest('test_rt_hook_reshaped: no hardware ray queries');
} else {
    scene.setCamera({ fov: 55, near: 0.1, far: 80, position: [0, 2, 12], target: [0, 2, 0], up: [0, 1, 0] });
    scene.createLight({ type: 'directional', direction: [-0.3, -0.8, -0.4], color: [1, 1, 1], intensity: 2.5 });

    // A square of 2 m facing +z, its middle at height y.
    const indices = new Uint32Array([0, 1, 2, 0, 2, 3]);
    const square = (y) => ({ positions: new Float32Array([-1, y - 1, 0, 1, y - 1, 0, 1, y + 1, 0, -1, y + 1, 0]), indices });
    const node = scene.createMesh({ ...square(0), color: [0.8, 0.4, 0.2, 1] });
    node.setShader({
        module: `
            module hook;
            import mesh;
            pub fn vertex(v: mesh::Vertex) -> mesh::Vertex { var o = v; o.v0 = vec4<f32>(v.pos, 1.0); return o; }
            pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
                var o = s;
                o.base_color = fract(v.v0.xyz);
                return o;
            }`,
        file: 'reshaped.bk',
    });

    // Straight back along -z from z = 8, at each height: is it hit?
    const hits = (...heights) => {
        const got = scene.raycastBatch(new Float32Array(heights.flatMap((y) => [0.2, y, 8])), new Float32Array(heights.flatMap(() => [0, 0, -1])), 40);
        return heights.map((_, i) => { const d = got[i * (got.length / heights.length)]; return d > 7 && d < 9; });
    };
    const settle = (want) => waitUntil(() => { advanceTime(16); flush(); return want(); }, 20000);
    const at = (low, high) => settle(() => { const [a, b] = hits(0.3, 4.3); return a === low && b === high; });

    assert(at(true, false), 'it is where it was made');
    for (let i = 0; i < 30; i++) { advanceTime(16); flush(); }   // its hook's bake is in by now
    node.updateMesh(square(4));
    assert(at(false, true), 'reshaped, it is where it is now');
    node.updateMesh(square(0));
    assert(at(true, false), 'and back');
    // The same places, other triangles: its upper right half gone.
    node.updateMesh({ positions: square(0).positions, indices: new Uint32Array([0, 1, 3, 0, 1, 3]) });
    assert(settle(() => { const [low, high] = hits(-0.7, 0.9); return low && !high; }), 'its triangles are the new ones');
}
