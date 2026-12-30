// setDrawn: on a ball under one light the light ends at an edge a few pixels wide, not in a long fade; a line runs
// about the ball; and without it the picture is as it was before.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '200');
canvas.setAttribute('height', '200');
document.body.appendChild(canvas);
flush();
const scene = canvas.getContext('scene');
if (!scene) missingGpuContext('scene');
else run();

function run() {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setExposure({ mode: 'fixed', compensation: 0, ev: 0 });
    scene.setBounce(false);
    scene.setAmbient({ color: [1, 1, 1], intensity: 0.1 });
    scene.createLight({ type: 'directional', direction: [-1, -0.2, -0.6], intensity: 1, castsShadow: false });
    scene.createMesh({ mesh: Mesh.sphere(1, 64, 48), color: [0.5, 0.5, 0.5, 1], roughness: 0.6 });
    scene.createMesh({ mesh: Mesh.box(), scale: [20, 20, 0.2], position: [0, 0, -6], color: [0.5, 0.5, 0.5, 1], roughness: 1 });
    scene.setCamera({ eye: [0, 0, 5], target: [0, 0, 0], fov: 40, near: 0.1, far: 100 });
    // The ball's middle row, in greens.
    const row = (look) => {
        scene.setDrawn(look);
        const s = perf.settle();
        assert(s.settled, 'the scene settles: ' + JSON.stringify(s.pending));
        const img = scene.captureFrame(), y = img.height >> 1;
        return Array.from({ length: img.width }, (_, x) => img.data[4 * (img.width * y + x) + 1]);
    };
    const plain = row(null), flat = row({ lines: 0 }), lined = row({}), after = row(null);
    // Well within the ball, which is about 110 of the 200 pixels wide.
    const inside = (r) => r.slice(52, 148), range = (r) => Math.max(...inside(r)) - Math.min(...inside(r));
    // The most the light grows within four pixels, as a part of all it grows over the ball.
    const edge = (r) => Math.max(...inside(r).slice(4).map((v, x) => v - inside(r)[x])) / range(r);
    console.log(JSON.stringify({ plain: inside(plain), flat: inside(flat), lined: lined.slice(30, 60) }));
    assert(Math.max(...inside(plain)) > 20, 'there is a lit ball to see');
    assert(edge(plain) < 0.2, `light fades over a plain ball: ${edge(plain).toFixed(2)} of it within four pixels`);
    assert(edge(flat) > 0.35, `and ends at an edge on a drawn one: ${edge(flat).toFixed(2)}`);
    const darker = lined.filter((v, x) => v < flat[x] * 0.6).length;
    assert(darker >= 2 && darker < 24, `a line at each side of the ball, and only there: ${darker} pixels`);
    assert(after.every((v, x) => Math.abs(v - plain[x]) <= 1), 'and off again, as it was');
    // A brush lays fine grain in strokes, but not that of a surface it is told to leave.
    const grain = (brushed) => {
        const n = scene.createMesh({ mesh: Mesh.box(), scale: [3, 3, 0.2], position: [0, 0, 1.5], color: [1, 1, 1, 1], roughness: 1, brushed });
        n.setShader({ module: `
            module hook;
            import mesh;
            pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
                var out = s;
                let k = ((v.pixel.x as i32) + (v.pixel.y as i32)) & 1;
                out.base_color = vec3<f32>(0.3 + 0.3 * (k as f32));
                return out;
            }` });
        const r = inside(row({ lines: 0, brush: 2 })); n.destroy(); return r.slice(1).reduce((q, v, x) => q + Math.abs(v - r[x]), 0) / r.length;
    };
    const laid = grain(true), left = grain(false); console.log(JSON.stringify({ laid, left })); assert(left > laid * 4 && left > 4, `a brush leaves a surface that is not brushed: ${left.toFixed(1)} against ${laid.toFixed(1)}`);
    console.log('test_drawn: OK');
}
