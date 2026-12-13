// Test custom shader modules on static mesh materials — mesh.setShader /
// setShaderModule installs user brokernel modules (vertex / fragment / light
// hooks composed with mesh_main.bk), setShaderUniform drives numeric uniform
// struct fields live, clearShader restores the default pipeline. Exercises the
// program cache in src/scene/vulkan/draw/scene_mesh_drawer.cpp
// (SceneMeshDrawer::program — identical sources share one program), the custom
// sub-pass routing in scene_renderer.cpp (incl. the "custom shader wins over
// unlit" rule), the eager-compile error path (invalid module throws, node keeps
// rendering its previous pipeline), and the setShader/setShaderUniform/
// clearShader bindings in src/bronze_host/native_scene_shaders.cpp.
// One 64 px scene throughout; each case destroys its meshes when done.

function regionChannel(img, ch, x0, y0, x1, y1) {
    let sum = 0, n = 0;
    for (let y = y0; y < y1; y++) {
        for (let x = x0; x < x1; x++) {
            sum += img.data[(y * img.width + x) * 4 + ch];
            n++;
        }
    }
    return n ? sum / n : 0;
}

function centerChannel(img, ch, r) {
    const cx = Math.floor(img.width / 2), cy = Math.floor(img.height / 2);
    return regionChannel(img, ch, cx - r, cy - r, cx + r, cy + r);
}

// Fragment hook that zeroes the PBR inputs and emits a pure emissive color,
// so the output pixel is exactly the emissive value (linear tonemap, base
// color 0 kills diffuse/ambient; residual spec off a black dielectric is
// a couple of counts at most).
const emitFrag = (r, g, b) => `
    module hook;
    import mesh;
    pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
        var out = s;
        out.base_color = vec3<f32>(0.0);
        out.metallic  = 0.0;
        out.roughness = 1.0;
        out.emissive  = vec3<f32>(${r.toFixed(1)}, ${g.toFixed(1)}, ${b.toFixed(1)});
        return out;
    }`;

// fov 60 at z = 4: the unit box at the centre spans about 16 px.
const SIZE = 64;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const scene = cv.getContext('scene');

if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 4], target: [0, 0, 0] });
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    const cx = SIZE / 2, cy = SIZE / 2;

    // =====================================================================
    // A fragment hook forces a known color; clearShader restores the
    // default red box; an invalid module throws with a compiler message,
    // installs nothing, and never clobbers a working shader.
    // =====================================================================
    {
        const m = scene.createMesh({ mesh: 'box', color: '#ff0000' });
        assert(m.hasShader === false, 'hasShader is false before setShader');
        m.setShader({ module: emitFrag(0, 1, 0) });
        assert(m.hasShader === true, 'hasShader is true after setShader');
        const img = scene.captureFrame();
        const r = centerChannel(img, 0, 4), g = centerChannel(img, 1, 4), b = centerChannel(img, 2, 4);
        assert(g > 200, `fragment hook forces green (${g})`);
        assert(r < 40 && b < 40, `fragment hook killed the red base color (r=${r} b=${b})`);

        m.clearShader();
        assert(m.hasShader === false, 'hasShader false after clearShader');
        let msg = null;
        try {
            m.setShader({ module: 'module hook; pub fn fragment(this is not brokernel' });
        } catch (e) {
            msg = String(e.message || e);
        }
        assert(msg !== null, 'invalid module throws');
        assert(msg.length > 10, `error carries the compiler log (${msg})`);
        assert(m.hasShader === false, 'failed setShader leaves no shader installed');
        const plain = scene.captureFrame();
        assert(centerChannel(plain, 0, 4) > 60 && centerChannel(plain, 1, 4) < 40,
            'clearShader restores the default red box, and a failed compile leaves it');

        m.setShader({ module: emitFrag(0, 1, 0) });
        try { m.setShader({ module: 'module hook; garbage(' }); } catch (e) {}
        assert(m.hasShader === true, 'failed setShader keeps the previous shader');
        assert(centerChannel(scene.captureFrame(), 1, 4) > 200,
            'previous shader still renders after a failed re-set');
        m.destroy();
    }

    // =====================================================================
    // Vertex hook displaces geometry: a +1.5 X offset moves the box from
    // the center to the right side of the frame.
    // =====================================================================
    {
        const m = scene.createMesh({ mesh: 'box', color: '#ff0000' });
        m.setShader({ module: `
            module hook;
            import mesh;
            pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
                var out = v;
                out.pos.x += 1.5;
                return out;
            }` });
        const after = scene.captureFrame();
        assert(centerChannel(after, 0, 4) < 10,
            `vertex hook moved the box off center (${centerChannel(after, 0, 4)})`);
        // x=+1.5 -> NDC ~0.65 -> box center ~px 52, half ~7 px.
        const right = regionChannel(after, 0, 49, cy - 2, 56, cy + 2);
        assert(right > 60, `displaced box renders on the right (${right})`);
        m.destroy();
    }

    // =====================================================================
    // User uniforms: initial values via setShader({uniforms}), live updates
    // via setShaderUniform between captures.
    // =====================================================================
    {
        const m = scene.createMesh({ mesh: 'box', color: '#ffffff' });
        m.setShader({
            module: `
                module hook;
                import mesh;
                struct Params {
                    tint: vec3<f32>,
                    gain: f32,
                }
                @binding(4, 0) var params: uniform<Params>;
                pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
                    var out = s;
                    out.base_color = vec3<f32>(0.0);
                    out.roughness = 1.0;
                    out.emissive  = params.tint * params.gain;
                    return out;
                }`,
            uniforms: { tint: [1, 0, 0], gain: 1.0 },
        });
        const a = scene.captureFrame();
        assert(centerChannel(a, 0, 4) > 200 && centerChannel(a, 2, 4) < 40, 'initial uniforms render red');

        m.setShaderUniform('tint', [0, 0, 1]);
        const b = scene.captureFrame();
        assert(centerChannel(b, 2, 4) > 200 && centerChannel(b, 0, 4) < 40, 'setShaderUniform retints to blue live');

        m.setShaderUniform('gain', 0.0);
        const c = scene.captureFrame();
        assert(centerChannel(c, 2, 4) < 10, `scalar uniform update applies (${centerChannel(c, 2, 4)})`);

        // Name/value validation.
        let threw = false;
        try { m.setShaderUniform('', 1.0); } catch (e) { threw = true; }
        assert(threw, 'setShaderUniform rejects an empty name');
        threw = false;
        try { m.setShaderUniform('tint', 'red'); } catch (e) { threw = true; }
        assert(threw, 'setShaderUniform rejects non-numeric values');
        m.destroy();
    }

    // =====================================================================
    // Shared program: two meshes with identical sources both render (one
    // cached program) and keep independent uniform values; a shaderless
    // mesh in the same scene is unaffected (no state bleed).
    // =====================================================================
    {
        const tintMod = `
            module hook;
            import mesh;
            struct Params { tint: vec3<f32> }
            @binding(4, 0) var params: uniform<Params>;
            pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
                var out = s;
                out.base_color = vec3<f32>(0.0);
                out.roughness = 1.0;
                out.emissive  = params.tint;
                return out;
            }`;
        const a = scene.createMesh({ mesh: 'box', x: -1.4, color: '#ffffff' });
        const b = scene.createMesh({ mesh: 'box', x:  1.4, color: '#ffffff' });
        const p = scene.createMesh({ mesh: 'box', y: -1.4, color: '#ff0000' });  // plain
        a.setShader({ module: tintMod, uniforms: { tint: [0, 1, 0] } });
        b.setShader({ module: tintMod, uniforms: { tint: [0, 0, 1] } });

        const img = scene.captureFrame();
        // x=±1.4 -> NDC ~±0.61 -> box centers ~px 12 / 52.
        const leftG  = regionChannel(img, 1, 9, cy - 2, 16, cy + 2);
        const leftB  = regionChannel(img, 2, 9, cy - 2, 16, cy + 2);
        const rightB = regionChannel(img, 2, 48, cy - 2, 55, cy + 2);
        const rightG = regionChannel(img, 1, 48, cy - 2, 55, cy + 2);
        assert(leftG > 200 && leftB < 40, `shared program, mesh A keeps its own uniform (g=${leftG} b=${leftB})`);
        assert(rightB > 200 && rightG < 40, `shared program, mesh B keeps its own uniform (b=${rightB} g=${rightG})`);
        // Plain mesh below stays red — no shader/uniform state bleeds over.
        // y=-1.4 -> py ~52 (y flips).
        const plainR = regionChannel(img, 0, cx - 3, 48, cx + 3, 55);
        const plainG = regionChannel(img, 1, cx - 3, 48, cx + 3, 55);
        assert(plainR > 60 && plainG < 30, `shaderless mesh unaffected next to shaded ones (r=${plainR} g=${plainG})`);
        a.destroy(); b.destroy(); p.destroy();
    }

    // =====================================================================
    // Unlit interaction rule: a custom shader forces the lit pass — the
    // fragment hook runs even on an unlit-flagged mesh (unlit would
    // otherwise early-return before the hook). clearShader restores the
    // unlit overlay behavior.
    // =====================================================================
    {
        const m = scene.createMesh({ mesh: 'box', color: '#ff0000', unlit: true });
        m.setShader({ module: emitFrag(0, 1, 0) });
        const withShader = scene.captureFrame();
        assert(centerChannel(withShader, 1, 4) > 200, 'custom shader overrides unlit (hook runs, mesh renders lit)');
        m.clearShader();
        const cleared = scene.captureFrame();
        assert(centerChannel(cleared, 0, 4) > 200 && centerChannel(cleared, 1, 4) < 40,
            'clearShader restores unlit overlay rendering at authored color');
        m.destroy();
    }

    // =====================================================================
    // API validation: setShader argument shapes.
    // =====================================================================
    {
        const m = scene.createMesh({ mesh: 'box' });
        for (const badCall of [
            () => m.setShader(),
            () => m.setShader({}),
            () => m.setShader({ module: 42 }),
            () => m.setShader({ module: emitFrag(1, 0, 0), uniforms: { tint: 'bad' } }),
        ]) {
            let threw = false;
            try { badCall(); } catch (e) { threw = true; }
            assert(threw, `setShader rejects bad arguments (${badCall})`);
        }
        assert(m.hasShader === false, 'rejected calls install nothing');
    }

    console.log('custom shader tests passed');
}
