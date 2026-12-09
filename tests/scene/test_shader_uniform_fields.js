// setShaderUniform writes a field of the hook's uniform block and nothing
// past it: a value with more components than its field keeps only the field's
// own, so the fields after it are untouched. A name the block does not hold
// is not an error (it is reported once in the log).

function centerChannel(img, ch, r) {
    const cx = Math.floor(img.width / 2), cy = Math.floor(img.height / 2);
    let sum = 0, n = 0;
    for (let y = cy - r; y < cy + r; y++) {
        for (let x = cx - r; x < cx + r; x++) { sum += img.data[(y * img.width + x) * 4 + ch]; n++; }
    }
    return n ? sum / n : 0;
}

const cv = document.createElement('canvas');
cv.setAttribute('width', '96');
cv.setAttribute('height', '96');
document.body.appendChild(cv);
flush();
const scene = cv.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 4], target: [0, 0, 0] });
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    const m = scene.createMesh({ mesh: 'box', color: '#ffffff' });
    m.setShader({
        module: `
            module hook;
            import mesh;
            struct Params { a: f32, r: f32, g: f32, b: f32, tint: vec3<f32> }
            @binding(4, 0) var params: uniform<Params>;
            pub fn fragment(v: mesh::Vertex, inout s: mesh::Surface) {
                s.base_color = vec3<f32>(0.0);
                s.metallic = 0.0;
                s.roughness = 1.0;
                s.emissive = vec3<f32>(params.r, params.g, params.b) + params.tint * params.a;
            }
        `,
    });

    // `a` is one f32: the three components past it must not land in r, g, b.
    m.setShaderUniform('a', [0, 1, 1, 1]);
    let img = scene.captureFrame();
    assert(centerChannel(img, 0, 6) < 10 && centerChannel(img, 1, 6) < 10 && centerChannel(img, 2, 6) < 10,
        `a vec4 written to an f32 field leaves the fields after it alone (rgb ${[0, 1, 2].map((c) => centerChannel(img, c, 6).toFixed(0))})`);

    // Each field still takes its own value.
    m.setShaderUniform('g', 1);
    img = scene.captureFrame();
    assert(centerChannel(img, 1, 6) > 200 && centerChannel(img, 0, 6) < 10,
        `an f32 field takes its value (g=${centerChannel(img, 1, 6).toFixed(0)})`);

    // A vec3 field given four components keeps three; given one, the rest are 0.
    m.setShaderUniform('g', 0);
    m.setShaderUniform('a', 1);
    m.setShaderUniform('tint', [0, 0, 1, 1]);
    img = scene.captureFrame();
    assert(centerChannel(img, 2, 6) > 200 && centerChannel(img, 0, 6) < 10 && centerChannel(img, 1, 6) < 10,
        `a vec3 field keeps its own three components (b=${centerChannel(img, 2, 6).toFixed(0)})`);

    // A name the block does not hold is not an error.
    let threw = null;
    try { m.setShaderUniform('no_such_field', 1); } catch (e) { threw = e; }
    assert(threw === null, `an unknown uniform name does not throw (${threw})`);
    img = scene.captureFrame();
    assert(centerChannel(img, 2, 6) > 200, 'an unknown uniform name changes nothing drawn');
}
