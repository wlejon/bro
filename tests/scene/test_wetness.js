// scene.setWetness: rough matter darkens and takes a film, whatever drew it; a metal and an unlit mesh keep their
// colour; dry again, the frame is the one it was.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '150');
canvas.setAttribute('height', '50');
document.body.appendChild(canvas);
flush();
const scene = canvas.getContext('scene');
if (!scene) missingGpuContext('scene');
else run();

function run() {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setBounce(false);
    scene.setAmbient({ color: [1, 1, 1], intensity: 1 });
    scene.setCamera({ mode: 'orthographic', size: 2, aspect: 3, near: 0.1, far: 50, eye: [0, 10, 0], target: [0, 0, 0], up: [0, 0, -1] });
    const at = (x, opts) => scene.createMesh({ mesh: Mesh.box(), position: [x, 0, 0], scale: [1.6, 0.2, 1.6], color: [0.5, 0.4, 0.3, 1], ...opts });
    at(-2, { roughness: 1 });
    const hooked = at(0, { roughness: 1 });
    hooked.setShader({ module: `
        module hook;
        import mesh;
        import scene;
        pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
            var out = s;
            out.emissive = vec3<f32>(0.0, 0.0, scene::wetness() * 0.2);
            return out;
        }` });
    at(2, { unlit: true });
    const read = () => {
        const img = scene.captureFrame();
        // (Each box's middle.)
        return [25, 75, 125].map((x) => { const i = (25 * img.width + x) * 4; return [...img.data.slice(i, i + 3)]; });
    };
    const dry = read();
    assert(dry.every((p) => p[0] > 8), 'the boxes are lit ' + JSON.stringify(dry));
    scene.setWetness(1);
    const wet = read();
    assert(wet[0][0] < 0.75 * dry[0][0], `a rough mesh darkens as it is wetted (${dry[0]} to ${wet[0]})`);
    assert(wet[1][0] < 0.75 * dry[1][0], `a hooked one too (${dry[1]} to ${wet[1]})`);
    assert(wet[1][2] > wet[0][2] + 30, `and its hook reads how wet it is (${wet[1]} by ${wet[0]})`);
    assert(wet[2].every((c, i) => c === dry[2][i]), 'an unlit one is as it was');
    scene.setWetness(0);
    assert(JSON.stringify(read()) === JSON.stringify(dry), 'dry again, so is the rest');
    console.log('test_wetness: OK');
}
