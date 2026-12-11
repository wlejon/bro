// scene.setSnow: what is level goes white, whatever drew it, and what is steep, unlit or hooked to hold none does not;
// a rise puts a snowline on it; none again, the frame is the one it was.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '250');
canvas.setAttribute('height', '50');
document.body.appendChild(canvas);
flush();
const scene = canvas.getContext('scene');
if (!scene) missingGpuContext('scene');
else run();

function run() {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setBounce(false);
    scene.setAmbient({ color: [1, 1, 1], intensity: 0.8 });
    scene.setCamera({ mode: 'orthographic', size: 2, aspect: 5, near: 0.1, far: 50, eye: [0, 10, 0], target: [0, 0, 0], up: [0, 0, -1] });
    const at = (x, opts) => scene.createMesh({ mesh: Mesh.box(), position: [x, 0, 0], scale: [1.6, 0.2, 1.6], color: [0.2, 0.1, 0.05, 1], roughness: 1, ...opts });
    const hooked = (node, line) => node.setShader({ module: `
        module hook;
        import mesh;
        import scene;
        pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
            var out = s;
            ${line}
            return out;
        }` });
    at(-4, {});
    hooked(at(-2, {}), 'out.emissive = vec3<f32>(0.0);');
    hooked(at(0, {}), 'out.snow = 0.0;');
    at(2, { unlit: true });
    hooked(at(4, {}), 'out.normal = vec3<f32>(1.0, 0.0, 0.0);');
    const read = () => {
        const img = scene.captureFrame();
        // (Each box's middle.)
        return [25, 75, 125, 175, 225].map((x) => { const i = (25 * img.width + x) * 4; return [...img.data.slice(i, i + 3)]; });
    };
    const bare = read();
    scene.setSnow(1);
    const white = read(), [mesh, hook, warm, unlit, steep] = white;
    for (const [name, p, was] of [['a mesh', mesh, bare[0]], ['a hooked one', hook, bare[1]]]) {
        assert(p[2] > 4 * was[2] && p[2] > 0.9 * p[0], `${name} goes white (${was} to ${p})`);
    }
    for (const [name, p, was] of [['one that holds none', warm, bare[2]], ['an unlit one', unlit, bare[3]], ['what is steep', steep, bare[4]]]) {
        assert(p.every((c, i) => Math.abs(c - was[i]) <= 1), `${name} is as it was (${was} to ${p})`);
    }
    // None at y 0.1, and all of it from y 10 up.
    scene.setSnow(-1, 0.2);
    assert(JSON.stringify(read()) === JSON.stringify(bare), 'under the snowline it is bare');
    scene.setSnow(0);
    assert(JSON.stringify(read()) === JSON.stringify(bare), 'and with none, as it was');
    console.log('test_snow: OK');
}
