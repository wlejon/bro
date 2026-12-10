// A hook reads its InstancedMesh instance's colour record as v.instance_color,
// the same bits at every pixel of the instance (it comes in flat), so a hook
// may key a choice on it. A tint on a rounding edge (0.7 * 255 = 178.5) keyed
// through floor(x * 255 + 0.5) must make one choice over the whole instance;
// keyed on the interpolated base colour it flipped pixel to pixel (a car's
// paint speckling between metallic and solid).

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '128');
canvas.setAttribute('height', '128');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) missingGpuContext('scene');
else runWithScene();

function runWithScene() {
scene.setToneMap({ mode: 'linear', gamma: 1.0 });
scene.setCamera({ fov: 40, near: 0.1, far: 100, position: [3, 2.5, 4], target: [0, 0, 0], up: [0, 1, 0] });

const rec = new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.7, 0.55, 0.08, 1]);
const inst = scene.createInstancedMesh({ mesh: Mesh.box(), color: [1, 1, 1, 1], instances: rec });
const hook = (body) => `
    module hook;
    import mesh;
    pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
        var out = s;
        out.base_color = vec3<f32>(0.0);
        out.metallic = 0.0;
        out.roughness = 1.0;
        ${body}
        return out;
    }`;
const covered = (img) => {
    const px = [];
    for (let i = 0; i < img.data.length; i += 4) if (img.data[i + 3] > 0) px.push([img.data[i], img.data[i + 1], img.data[i + 2]]);
    return px;
};

// The record itself: the box shows the tint.
inst.setShader({ module: hook('out.emissive = v.instance_color.xyz;') });
let px = covered(scene.captureFrame());
assert(px.length > 1000, 'the box covers the frame (' + px.length + ' px)');
const mid = px[px.length >> 1];
// (within the few counts of specular a black dielectric still reflects)
assert(Math.abs(mid[0] - 178.5) < 5 && Math.abs(mid[1] - 140.25) < 5 && Math.abs(mid[2] - 20.4) < 5,
       'v.instance_color is the record, got ' + mid.join(','));

// A key on a rounding edge: one answer at every pixel.
inst.setShader({ module: hook(`
        let k = floor(v.instance_color.x * 255.0 + 0.5);
        out.emissive = select(fract(k * 0.5) > 0.25, vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 0.0, 0.0));`) });
px = covered(scene.captureFrame());
const green = px.filter((p) => p[1] > 128).length, red = px.filter((p) => p[0] > 128).length;
assert(green + red === px.length && (green === 0 || red === 0),
       `the key is the same at every pixel (green ${green}, red ${red} of ${px.length})`);

// What `vertex` leaves in v.color `fragment` is given, though the node's own
// colour is tinted by none; on a plain mesh the same.
const passes = `
    module hook;
    import mesh;
    pub fn vertex(v_in: mesh::Vertex) -> mesh::Vertex {
        var v = v_in;
        v.color = vec4<f32>(0.8, 0.2, 0.4, 0.5);
        return v;
    }
    pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
        var out = s;
        out.emissive = v.color.xyz;
        out.base_color = vec3<f32>(0.0);
        out.roughness = 1.0;
        return out;
    }`;
const given = (what) => {
    const all = covered(scene.captureFrame()), at = all[all.length >> 1];
    assert(Math.abs(at[0] - 204) < 5 && Math.abs(at[1] - 51) < 5 && Math.abs(at[2] - 102) < 5, `v.color reaches fragment on ${what}, got ${at.join(',')}`);
};
inst.setShader({ module: passes });
given('an InstancedMesh');
inst.visible = false;
const plain = scene.createMesh({ mesh: Mesh.box(), color: [1, 1, 1, 1] });
plain.setShader({ module: passes });
given('a mesh');
plain.visible = false;

// A `vertex` that places by the record casts its shadow from there: a board
// the record carries 2 m to the right shades the ground under it, and not
// under where its row puts it.
const ground = scene.createMesh({ mesh: Mesh.box(6, 0.1, 6), color: [0.8, 0.8, 0.8, 1], roughness: 1 });
ground.setPosition(0, -0.1, 0);
const sun = scene.createLight({ type: 'directional', direction: [0, -1, 0.02], intensity: 3 });
sun.castsShadow = true;
scene.setCamera({ mode: 'orthographic', size: 8, aspect: 1, near: 0.1, far: 20, eye: [0, 1, 0], target: [0, 0, 0], up: [0, 0, -1] });
const board = scene.createInstancedMesh({ mesh: Mesh.box(0.5, 0.02, 0.5), instances: new Float32Array([1, 0, 0, 0, 0, 1, 0, 3, 0, 0, 1, 0, 2, 0, 0, 1]) });
board.cullMargin = 3;
board.setShader({ module: `
    module hook;
    import mesh;
    pub fn vertex(v_in: mesh::Vertex) -> mesh::Vertex {
        var v = v_in;
        v.pos.x += v_in.instance_color.x;
        return v;
    }` });
board.hookStill = true;
for (let i = 0; i < 12; i++) scene.captureFrame();
// (The board is above the eye: the frame shows the ground alone, 8 m of it.)
const img = scene.captureFrame(), at = (x) => img.data[4 * (img.width * (img.height >> 1) + Math.round(img.width * (0.5 + x / 8)))];
assert(at(2) < 0.5 * at(-2) && at(0) > 0.8 * at(-2) && at(-2) > 40, `the shadow lies under the board: ${at(-2)} in the sun, ${at(0)} under its row, ${at(2)} under it`);

console.log('test_hook_instance_color: OK');
}
