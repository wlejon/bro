// A coat of hair read back as pixels: with `clump` its long hair stands in
// locks, light and dark over the width of a lock where a coat without is even;
// and it lies along the vertex's tangent, which a vertex hook may turn.

const SIZE = 240;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(SIZE));
canvas.setAttribute('height', String(SIZE));
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setAmbient([0.05, 0.05, 0.05]);
    scene.setCamera({ fov: 40, near: 0.1, far: 20, position: [0, 0, 2], target: [0, 0, 0], up: [0, 1, 0] });
    scene.createLight({ type: 'directional', direction: [-0.5, -0.6, -0.6], color: [1, 1, 1], intensity: 3 });

    // A 0.8 m card facing the camera, its uv in metres, on one bone.
    const h = 0.4, weights = new Float32Array(16);
    for (let i = 0; i < 4; i++) weights[4 * i] = 1;
    const mesh = () => new Mesh({
        positions: new Float32Array([-h, -h, 0, h, -h, 0, h, h, 0, -h, h, 0]), normals: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]),
        uvs: new Float32Array([-h, -h, h, -h, h, h, -h, h]), indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
    });
    const bind = new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]);
    const furred = (coat) => scene.createSkinnedMesh({ mesh: mesh(), skin: new bro.rigging.SkinData({ boneWeights: weights, boneIndices: new Uint32Array(16), inverseBindMatrices: bind, boneCount: 1 }), color: [0.8, 0.8, 0.8, 1], coat: { length: 0.12, shells: 32, density: 400, ...coat } });
    const picture = () => { for (let i = 0; i < 4; i++) { advanceTime(16); flush(); } return scene.captureFrame(); };
    const light = (img, x, y) => { const o = 4 * (y * SIZE + x); return (img.data[o] + img.data[o + 1] + img.data[o + 2]) / 3; };
    /** How uneven its middle is at the scale of a lock: the spread of 4-pixel squares' light, over their mean. */
    const uneven = (img) => {
        const all = [];
        for (let y = 80; y < 160; y += 4) for (let x = 80; x < 160; x += 4) { let v = 0; for (let j = 0; j < 4; j++) for (let i = 0; i < 4; i++) v += light(img, x + i, y + j) / 16; all.push(v); }
        const mean = all.reduce((a, b) => a + b) / all.length;
        return Math.sqrt(all.reduce((a, b) => a + (b - mean) ** 2, 0) / all.length) / mean;
    };
    /** How much light there is beside the card, on its left and on its right. */
    const sides = (img) => { const of = (a, b) => { let v = 0; for (let y = 90; y < 150; y++) for (let x = a; x < b; x++) v += light(img, x, y); return v; }; const edge = Math.round(SIZE / 2 * h / (2 * Math.tan(20 * Math.PI / 180))); return [of(SIZE / 2 - edge - 12, SIZE / 2 - edge - 4), of(SIZE / 2 + edge + 4, SIZE / 2 + edge + 12)]; };

    const plain = furred({}), even = uneven(picture()), [left, right] = sides(picture());
    plain.destroy();
    const locked = furred({ clump: 0.06 }), locks = uneven(picture());
    locked.destroy();
    console.log(`unevenness ${even.toFixed(3)} without locks, ${locks.toFixed(3)} with; beside it ${left.toFixed(0)} left, ${right.toFixed(0)} right`);
    assert(locks > 2 * even, 'a coat with `clump` stands in locks');
    assert(left > 1.5 * right, 'hair lies back along the tangent (its uv goes right: it lies left)');

    const turned = furred({});
    turned.setShader({ module: `
        module hook;
        import mesh;
        pub fn vertex(v: mesh::Vertex) -> mesh::Vertex { var out = v; out.tangent = vec4<f32>(-v.tangent.xyz, v.tangent.w); return out; }` });
    const [l, r] = sides(picture());
    console.log(`turned: ${l.toFixed(0)} left, ${r.toFixed(0)} right`);
    assert(r > 1.5 * l, 'a vertex hook that turns the tangent turns the hair');
}
