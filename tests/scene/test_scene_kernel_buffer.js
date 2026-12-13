// A scene drawing straight from kernel output: a custom shader module's
// `@binding(4, 14) var heights: read_buffer<f32>;` reads a KernelBuffer a GPU
// kernel filled, in place. The oracle is the same grid with the kernel's CPU
// heights baked into its positions: both must render the same pixels.
//   - an unbound buffer reads as len() 0 (the grid stays flat);
//   - a buffer filled by dispatch and bound displaces the grid exactly as
//     the baked heights do;
//   - a second dispatch into the same buffer is seen by the next frame;
//   - a value that is not a KernelBuffer, and a buffer at a binding set 4
//     does not hold, are refused.
// One 64x64 scene draws every grid in turn, from the same camera.

const S = 64, N = 48;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(S));
cv.setAttribute('height', String(S));
document.body.appendChild(cv);
flush();
const sc = cv.getContext('scene');

// An N x N grid over [-1, 1]^2 in xz, vertex i = z * N + x (the kernel's
// cell order), heights `h` (or flat).
function grid(N, h) {
    const positions = new Float32Array(N * N * 3), normals = new Float32Array(N * N * 3);
    for (let z = 0; z < N; z++)
        for (let x = 0; x < N; x++) {
            const i = z * N + x;
            positions.set([-1 + 2 * x / (N - 1), h ? h[i] : 0, -1 + 2 * z / (N - 1)], i * 3);
            normals.set([0, 1, 0], i * 3);
        }
    const indices = new Uint32Array((N - 1) * (N - 1) * 6);
    let k = 0;
    for (let z = 0; z < N - 1; z++)
        for (let x = 0; x < N - 1; x++) {
            const a = z * N + x, b = a + 1, c = a + N, d = c + 1;
            indices.set([a, c, b, b, c, d], k);
            k += 6;
        }
    return { positions, normals, indices };
}

// The height as a colour, so the displaced surface is what the pixels show.
const baked = `
    module hook;
    import mesh;
    pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
        var out = v;
        out.v0.x = v.pos.y;
        return out;
    }
    pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
        var out = s;
        out.base_color = vec3<f32>(0.0);
        out.emissive = vec3<f32>(0.5 + v.v0.x, 0.5 - v.v0.x, 0.25);
        return out;
    }`;

const fromBuffer = `
    module hook;
    import mesh;
    @binding(4, 14) var heights: read_buffer<f32>;
    pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
        var out = v;
        if (v.vertex_index < heights.len()) {
            out.pos.y += heights[v.vertex_index];
        }
        out.v0.x = out.pos.y;
        return out;
    }
    pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
        var out = s;
        out.base_color = vec3<f32>(0.0);
        out.emissive = vec3<f32>(0.5 + v.v0.x, 0.5 - v.v0.x, 0.25);
        return out;
    }`;

function frameDiff(a, b) {
    let worst = 0, count = 0;
    for (let i = 0; i < a.data.length; i += 4) {
        const d = Math.max(Math.abs(a.data[i] - b.data[i]), Math.abs(a.data[i + 1] - b.data[i + 1]),
                           Math.abs(a.data[i + 2] - b.data[i + 2]));
        worst = Math.max(worst, d);
        if (d > 2) count++;
    }
    return { worst, count };
}

if (!sc) {
    missingGpuContext('scene');
} else if (!bro.kernel.available || !bro.kernel.gpu) {
    skipTest('no GPU device for bro.kernel');
} else {
    sc.setCamera({ fov: 50, near: 0.1, far: 100, position: [0, 2.2, 3.2], target: [0, 0, 0] });
    sc.setToneMap({ mode: 'linear', gamma: 1.0 });
    sc.setAmbient({ color: [0, 0, 0] });
    sc.createLight({ type: 'directional', intensity: 0 });
    const heights = bro.kernel.compile(`
        @kernel @grid(2)
        fn k_heights(g: grid<2>, out: write_store<f32, 2>, k: f32) {
            let x = g.x() as f32;
            let z = g.y() as f32;
            out[g.x(), g.y()] = 0.35 * sin(x * k) * cos(z * k * 0.7);
        }
    `, { file: 'heights.bk' }).kernel('k_heights');

    // The oracle: the grid with heights baked in, drawn alone and removed.
    const bakedFrame = (h) => {
        const node = sc.createMesh(Object.assign({ color: [1, 1, 1] }, grid(N, h)));
        node.setShader({ module: baked });
        const img = sc.captureFrame();
        sc.destroyNode(node);
        return img;
    };
    const cpuHeights = (k) => {
        const h = new Float32Array(N * N);
        heights.run([N, N], h, k);
        return h;
    };
    // The grid reading its heights from the buffer, drawn alone.
    const got = sc.createMesh(Object.assign({ color: [1, 1, 1] }, grid(N, null)));
    got.setShader({ module: fromBuffer });
    got.visible = false;
    const gotFrame = () => {
        got.visible = true;
        const img = sc.captureFrame();
        got.visible = false;
        return img;
    };

    // Unbound: length 0, the grid stays flat.
    const flat = bakedFrame(null);
    let d = frameDiff(flat, gotFrame());
    assert(d.count === 0, `an unbound buffer reads as length 0 (worst ${d.worst}, ${d.count} px differ)`);

    // Filled on the GPU and bound: the same pixels as the baked heights.
    const buf = bro.kernel.createBuffer(N * N * 4);
    heights.dispatch([N, N], buf, 0.31);
    got.setShaderBuffer('heights', buf);
    const want = bakedFrame(cpuHeights(0.31));
    const vsFlat = frameDiff(want, flat);
    assert(vsFlat.count > 125, `the baked heights change the picture (${vsFlat.count} px)`);
    d = frameDiff(want, gotFrame());
    assert(d.count <= 4, `the kernel's buffer displaces the grid as the baked heights do (worst ${d.worst}, ${d.count} px differ)`);

    // A second dispatch into the bound buffer is seen by the next frame.
    heights.dispatch([N, N], buf, 0.17);
    const want2 = bakedFrame(cpuHeights(0.17));
    assert(frameDiff(want2, want).count > 125, 'the second heights are another picture');
    d = frameDiff(want2, gotFrame());
    assert(d.count <= 4, `a dispatch into the bound buffer reaches the next frame (worst ${d.worst}, ${d.count} px differ)`);

    // Unbinding goes back to length 0.
    got.setShaderBuffer('heights', null);
    d = frameDiff(flat, gotFrame());
    assert(d.count === 0, `unbinding reads as length 0 again (worst ${d.worst}, ${d.count} px differ)`);

    // The errors a script gets.
    let threw = null;
    try { got.setShaderBuffer('heights', new Float32Array(N * N)); } catch (e) { threw = e; }
    assert(threw instanceof TypeError && /KernelBuffer/.test(threw.message),
           'a typed array is not a KernelBuffer: ' + (threw && threw.message));
    threw = null;
    try {
        got.setShader({ module: `
            module hook;
            import mesh;
            @binding(4, 24) var flags: read_buffer<f32>;
            pub fn vertex(v: mesh::Vertex) -> mesh::Vertex { return v; }` });
    } catch (e) { threw = e; }
    assert(threw && /\(4, 24\)/.test(threw.message), 'a buffer outside 14..23 is refused: ' + (threw && threw.message));
}
