// setShaderTexture given bytes: slots given the same bytes, on however many
// nodes, share one GPU image (scene/nodes/shared_texels.h), and each still
// reads what it was last given. Told by __host.sceneUploadStats() and by the
// pixels.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '128');
canvas.setAttribute('height', '64');
document.body.appendChild(canvas);
flush();
const scene = canvas.getContext('scene');
if (!scene) missingGpuContext('scene');
else run();

function run() {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setCamera({ mode: 'orthographic', size: 2, aspect: 2, near: 0.1, far: 10, eye: [0, 0, 3], target: [0, 0, 0], up: [0, 1, 0] });
    const module = `
        module hook;
        import mesh;
        import custom;
        @binding(4, 1) var picture: texture2d<vec4<f32>>;
        pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
            var out = s;
            out.base_color = vec3<f32>(0.0);
            out.roughness = 1.0;
            out.emissive = picture.sample(custom::nearest, vec2<f32>(0.5, 0.5)).xyz;
            return out;
        }`;
    const full = (r, g, b) => { const d = new Uint8Array(16 * 16 * 4); for (let i = 0; i < d.length; i += 4) d.set([r, g, b, 255], i); return d; };
    const place = (x, node) => { node.setPosition(x, 0, 0); node.setShader({ module }); return node; };
    const row = new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1]);
    const left = place(-1, scene.createMesh({ mesh: Mesh.box(0.4, 0.4, 0.1) })), right = place(1, scene.createInstancedMesh({ mesh: Mesh.box(0.4, 0.4, 0.1), instances: row }));
    const uploads = () => __host.sceneUploadStats().textureUploads;
    const give = (node, data, more = {}) => node.setShaderTexture('picture', { width: 16, height: 16, channels: 4, format: 'unorm8', data, ...more });
    const seen = () => {
        const img = scene.captureFrame(), at = (fx) => { const i = 4 * (img.width * (img.height >> 1) + Math.floor(img.width * fx)); return [...img.data.slice(i, i + 3)]; };
        return { left: at(0.25), right: at(0.75) };
    };
    const near = (a, b) => a.every((x, i) => Math.abs(x - b[i]) < 5);

    let was = uploads();
    give(left, full(200, 40, 80));
    give(right, full(200, 40, 80));     // the same picture in another array
    let s = seen();
    assert(near(s.left, [200, 40, 80]) && near(s.right, [200, 40, 80]), `both read it: ${JSON.stringify(s)}`);
    assert(uploads() - was === 1, `uploaded once: ${uploads() - was}`);

    // One given another has that, and the other keeps what it had.
    give(right, full(30, 180, 60));
    s = seen();
    assert(near(s.left, [200, 40, 80]) && near(s.right, [30, 180, 60]), `each its own: ${JSON.stringify(s)}`);

    // A part written is written to that slot alone.
    give(right, full(200, 40, 80));
    seen();
    right.setShaderTexture('picture', { x: 0, y: 0, width: 16, height: 16, data: new Float32Array(16 * 16 * 4).fill(0.5) });
    s = seen();
    assert(near(s.left, [200, 40, 80]) && near(s.right, [127, 127, 127]), `a part written is not shared: ${JSON.stringify(s)}`);

    // Floats take the slot over, and bytes take it back.
    left.setShaderTexture('picture', { width: 1, height: 1, channels: 4, data: new Float32Array([0, 1, 0, 1]) });
    assert(near(seen().left, [0, 255, 0]), 'floats in their place');
    give(left, full(200, 40, 80));
    assert(near(seen().left, [200, 40, 80]), 'and bytes again');

    let threw = false;
    try { give(left, new Uint8Array(12)); } catch (e) { threw = e instanceof RangeError; }
    assert(threw, 'too few bytes is a RangeError');
    console.log('test_shader_texture_shared: OK');
}
