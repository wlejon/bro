// Headless test: f32 atomic_max / atomic_min from a mesh hook's vertex and
// fragment stages, into a buffer bound with setShaderBuffer. The values are
// negative (y - 10), where a float's order is not its bits' order as an
// integer, so the compare-and-swap loop's comparison is what is tested.
const W = 128, H = 96;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(W));
canvas.setAttribute('height', String(H));
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else if (!bro.kernel.gpu) {
    skipTest('no GPU device for bro.kernel');
} else {
    scene.setAmbient({ color: [0.5, 0.5, 0.5] });
    // [0] max and [1] min of the fragments' world y - 10; [2] max and [3]
    // min of the vertices' y - 10.
    // [4] counts the fragments (f32 atomic_add). A fragment's world_pos is
    // about the eye (y 2.5), its vertex's pos the box's own.
    // [5] counts those left after half are discarded.
    const acc = bro.kernel.createBuffer(new Float32Array([-1e30, 1e30, -1e30, 1e30, 0, 0]));
    const box = scene.createMesh({ mesh: 'box', halfW: 0.5, halfH: 0.5, halfD: 0.5, position: [0, 0, 0], color: [1, 1, 1] });
    box.setShader({
        file: 'float_atomics.bk',
        module: `
            module hook;
            import mesh;
            @binding(4, 14) var acc: buffer<f32>;
            pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
                acc.atomic_max(2, v.pos.y - 10.0);
                acc.atomic_min(3, v.pos.y - 10.0);
                return v;
            }
            pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
                acc.atomic_max(0, v.world_pos.y - 10.0);
                acc.atomic_min(1, v.world_pos.y - 10.0);
                acc.atomic_add(4, 1.0);
                // Discarded, a fragment goes on as a helper: its atomics
                // touch nothing, and must not wait for them to.
                if (v.world_pos.x > 0.0) { discard_fragment(); }
                acc.atomic_add(5, 1.0);
                return s;
            }
        `,
    });
    box.setShaderBuffer('acc', acc);
    // From above and in front: the top face (y = 0.5) and the front face
    // down to near its bottom edge are drawn.
    scene.setCamera({ eye: [0, 2.5, 3], target: [0, 0, 0], up: [0, 1, 0], fov: 50, near: 0.1, far: 50 });
    const s = perf.settle();
    assert(s.settled, 'the box\'s hook settles: ' + JSON.stringify(s.pending));
    scene.captureFrame();

    // (Reaching here at all is the first check: a compare-and-swap loop in a
    // fragment's helper invocation, whose swap never lands, once hung the GPU.)
    const out = new Float32Array(6);
    acc.read(out);
    const near = (a, b, e) => Math.abs(a - b) <= e;
    assert(near(out[2], -9.5, 1e-5) && near(out[3], -10.5, 1e-5),
        `the vertex stage's max and min are the box's top and bottom (${out[2]}, ${out[3]})`);
    assert(near(out[0], 0.5 - 2.5 - 10, 1e-3), `the fragment stage's max is the top face (${out[0]})`);
    assert(out[1] > -0.5 - 2.5 - 10 && out[1] < -0.3 - 2.5 - 10,
        `the fragment stage's min is near the front face's bottom edge (${out[1]})`);
    assert(out[4] > 100 && Number.isInteger(out[4]), `the fragment stage's f32 atomic_add counts its fragments (${out[4]})`);
    assert(out[5] > 0 && out[5] < out[4] && Number.isInteger(out[5]),
        `a discarded fragment's atomics are none (${out[5]} of ${out[4]} counted after the discard)`);
}
