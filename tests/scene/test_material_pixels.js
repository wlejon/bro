// Mesh materials on the GPU path, read back as pixels: each texture map and
// per-mesh switch changes what is drawn the way its doc says
// (scene-nodes-api.js MeshNodeOptions): normal, metal-roughness, emissive and
// occlusion maps; two-sided, near clip, depth bias, line drawing, vertex
// colour modes, subsurface and wind sway.
// One 48x48 scene serves every case; each removes the meshes and lights it made.

function patchColor(img, cx, cy, r) {
    const s = [0, 0, 0];
    let n = 0;
    for (let y = cy - r; y <= cy + r; y++) {
        for (let x = cx - r; x <= cx + r; x++) {
            if (x < 0 || y < 0 || x >= img.width || y >= img.height) continue;
            const i = (y * img.width + x) * 4;
            s[0] += img.data[i]; s[1] += img.data[i + 1]; s[2] += img.data[i + 2];
            n++;
        }
    }
    return n ? s.map((v) => v / n) : s;
}

function brightness(img, cx, cy, r) {
    const c = patchColor(img, cx, cy, r);
    return (c[0] + c[1] + c[2]) / 3;
}

// Pixels that differ by more than tol in columns [x0, x1).
function diffCount(a, b, tol, x0, x1) {
    let n = 0;
    for (let y = 0; y < a.height; y++) {
        for (let x = x0; x < x1; x++) {
            const i = (y * a.width + x) * 4;
            if (Math.abs(a.data[i] - b.data[i]) > tol || Math.abs(a.data[i + 1] - b.data[i + 1]) > tol ||
                Math.abs(a.data[i + 2] - b.data[i + 2]) > tol) n++;
        }
    }
    return n;
}

// A 1x1 (or w x h) RGBA8 texture of one colour.
function solid(r, g, b, a) {
    return { width: 1, height: 1, data: new Uint8Array([r, g, b, a === undefined ? 255 : a]) };
}

// An up-facing 2x2 m quad at the origin with +x tangents (so normal maps
// apply), uvs and optional per-vertex colours.
function quad(colors) {
    const g = {
        positions: new Float32Array([-1, 0, -1, -1, 0, 1, 1, 0, 1, 1, 0, -1]),
        normals: new Float32Array([0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0]),
        uvs: new Float32Array([0, 0, 0, 1, 1, 1, 1, 0]),
        tangents: new Float32Array([1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1]),
        indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
    };
    if (colors) g.colors = new Float32Array(colors);
    return g;
}

const SIZE = 48, C = SIZE / 2;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');

// Looking straight down at the origin (or up from under it), no ambient, one
// directional light; returns the light.
function rig(fromBelow, lightDir) {
    scn.setCamera({ fov: 40, near: 0.1, far: 20, position: [0, fromBelow ? -4 : 4, 0.001], target: [0, 0, 0] });
    scn.setAmbient([0, 0, 0]);
    return scn.createLight({ type: 'directional', direction: lightDir, intensity: 3 });
}

// Draws a quad made with opts, reads the centre patch, removes the quad.
function shotColor(opts, colors) {
    const n = scn.createMesh(Object.assign(quad(colors), opts));
    const c = patchColor(scn.captureFrame(), C, C, 2);
    n.destroy();
    return c;
}
const shot = (opts) => { const c = shotColor(opts); return (c[0] + c[1] + c[2]) / 3; };

if (!scn) {
    missingGpuContext('scene');
} else {
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });

    // ---- Normal map: tilting the shading normal toward / away from the sun.
    {
        const light = rig(false, [1, -1, 0]);
        const base = { color: [0.8, 0.8, 0.8], roughness: 1 };
        const plain = shot(base);
        // Tangent-space (-0.7, 0, 0.7): toward -x, i.e. into the light.
        const lit = shot(Object.assign({ normalTexture: solid(38, 128, 217) }, base));
        const dark = shot(Object.assign({ normalTexture: solid(217, 128, 217) }, base));
        const same = shot(Object.assign({ normalTexture: solid(128, 128, 255) }, base));
        assert(lit > plain * 1.2, `a normal map tilted into the light brightens (${lit.toFixed(1)} vs ${plain.toFixed(1)})`);
        assert(dark < plain * 0.3, `tilted away it darkens (${dark.toFixed(1)} vs ${plain.toFixed(1)})`);
        assert(Math.abs(same - plain) < 3, `a flat normal map changes nothing (${same.toFixed(1)} vs ${plain.toFixed(1)})`);
        light.destroy();
    }

    // ---- Metal-roughness, emissive and occlusion maps ----------------------
    {
        const light = rig(false, [0, -1, 0]);
        // glTF packing: G = roughness, B = metallic (multiplying the factors).
        const metal = shot({ color: [0.8, 0.8, 0.8], metallic: 1, roughness: 1 });
        const mrDielectric = shot({ color: [0.8, 0.8, 0.8], metallic: 1, roughness: 1,
                                    metallicRoughnessTexture: solid(0, 255, 0) });
        assert(mrDielectric > metal * 2,
            `an MR map with B = 0 makes the metal diffuse (${mrDielectric.toFixed(1)} vs ${metal.toFixed(1)})`);

        const glow = shot({ color: [0, 0, 0], emissive: 1, emissiveColor: [0, 1, 0] });
        const glowMasked = shot({ color: [0, 0, 0], emissive: 1, emissiveColor: [0, 1, 0],
                                  emissiveTexture: solid(0, 0, 0) });
        assert(glow > 60 && glowMasked < glow * 0.2,
            `a black emissive map masks the glow (${glowMasked.toFixed(1)} vs ${glow.toFixed(1)})`);

        // Unlit is the base colour as authored: an emissive term adds nothing.
        const unlit = shotColor({ color: [0.5, 0.2, 0.2], unlit: true });
        const unlitGlow = shotColor({ color: [0.5, 0.2, 0.2], unlit: true, emissive: 2, emissiveColor: [0, 1, 0] });
        // The colour is linear; the display frame holds it sRGB-encoded.
        const srgb8 = (c) => 255 * (c <= 0.0031308 ? 12.92 * c : 1.055 * Math.pow(c, 1 / 2.4) - 0.055);
        assert(Math.abs(unlit[0] - srgb8(0.5)) < 4 && Math.abs(unlit[1] - srgb8(0.2)) < 4 &&
               Math.abs(unlit[2] - srgb8(0.2)) < 4,
            `an unlit mesh draws its base colour, sRGB-encoded (rgb ${unlit.map((v) => v.toFixed(0))}, ` +
            `want ${srgb8(0.5).toFixed(0)},${srgb8(0.2).toFixed(0)},${srgb8(0.2).toFixed(0)})`);
        assert(Math.abs(unlitGlow[0] - unlit[0]) < 3 && Math.abs(unlitGlow[1] - unlit[1]) < 3,
            `emissive does not add to an unlit mesh (rgb ${unlitGlow.map((v) => v.toFixed(0))} vs ` +
            `${unlit.map((v) => v.toFixed(0))})`);

        // Occlusion darkens only the ambient (the AO map's R channel).
        scn.setAmbient([0.6, 0.6, 0.6]);
        const ambient = shot({ color: [0.3, 0.3, 0.3], roughness: 1 });
        const occluded = shot({ color: [0.3, 0.3, 0.3], roughness: 1, occlusionTexture: solid(64, 0, 0) });
        assert(occluded < ambient * 0.8,
            `an occlusion map darkens the ambient (${occluded.toFixed(1)} vs ${ambient.toFixed(1)})`);
        light.destroy();
    }

    // ---- Two-sided, subsurface, near clip: under the quad, at its back -----
    {
        const base = { color: [0.8, 0.8, 0.8], roughness: 1 };
        let light = rig(true, [0, 1, 0]);   // from below
        const culled = shot(base);
        const twoSided = shot(Object.assign({ twoSided: true }, base));
        assert(culled < 5, `a one-sided back face is culled (${culled.toFixed(1)})`);
        assert(twoSided > 60, `a two-sided back face draws, lit from its side (${twoSided.toFixed(1)})`);
        light.destroy();

        // Light the front only: the back is dark unless subsurface wraps it.
        light = rig(true, [0, -1, 0]);      // from above
        const back = shot(Object.assign({ twoSided: true }, base));
        const wrapped = shot(Object.assign({ twoSided: true, subsurface: 0.8 }, base));
        assert(back < 5 && wrapped > back + 20,
            `subsurface lets the light through a thin leaf (${wrapped.toFixed(1)} vs ${back.toFixed(1)})`);
        // Near clip: fragments closer to the eye than nearClipDist are cut.
        const kept = shot(Object.assign({ twoSided: true, subsurface: 0.8, nearClipDist: 1 }, base));
        const clipped = shot(Object.assign({ twoSided: true, subsurface: 0.8, nearClipDist: 5 }, base));
        assert(Math.abs(kept - wrapped) < 3 && clipped < 5,
            `nearClipDist discards the near surface (${clipped.toFixed(1)}, kept ${kept.toFixed(1)})`);
        light.destroy();
    }

    // ---- Depth bias: a coplanar decal-style quad wins with a negative bias --
    {
        const light = rig(false, [0, -1, 0]);
        const under = scn.createMesh(Object.assign(quad(), { color: [1, 0, 0], roughness: 1 }));
        let c = shotColor({ color: [0, 0, 1], roughness: 1, depthBias: [-1, -4] });
        assert(c[2] > c[0] * 3, `a negative depth bias draws on top (rgb ${c.map((v) => v.toFixed(0))})`);
        c = shotColor({ color: [0, 0, 1], roughness: 1, depthBias: [1, 4] });
        assert(c[0] > c[2] * 3, `a positive depth bias draws behind (rgb ${c.map((v) => v.toFixed(0))})`);
        under.destroy();

        // ---- Lines: the edges, not the faces -------------------------------
        const geo = quad();
        // Line list along the quad's four edges.
        geo.indices = new Uint32Array([0, 1, 1, 2, 2, 3, 3, 0]);
        const lines = scn.createMesh(Object.assign(geo, { color: [1, 1, 1], unlit: true, drawMode: 'lines' }));
        const img = scn.captureFrame();
        const centre = brightness(img, C, C, 2);
        const edge = scn.projectLocal(1, 0, 0);
        let best = 0;
        for (let dx = -2; dx <= 2; dx++) {
            best = Math.max(best, brightness(img, Math.round(edge.x) + dx, Math.round(edge.y), 0));
        }
        assert(centre < 5, `the quad's interior is empty in line mode (${centre.toFixed(1)})`);
        assert(best > 150, `its edge is drawn (${best.toFixed(1)})`);
        lines.destroy();

        // ---- Vertex colours: replace by default, tint, or ignored ----------
        const green = [0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1];
        const replaced = shotColor({ color: [1, 0, 0], roughness: 1 }, green);
        assert(replaced[1] > 60 && replaced[0] < 5, `vertex colours replace the albedo (rgb ${replaced})`);
        const tinted = shotColor({ color: [1, 1, 0], roughness: 1, vertexColorTint: true }, green);
        assert(tinted[1] > 60 && tinted[0] < 5, `tint multiplies (yellow x green = green, rgb ${tinted})`);
        const tintedRed = shotColor({ color: [1, 0, 0], roughness: 1, vertexColorTint: true }, green);
        assert(tintedRed[0] < 5 && tintedRed[1] < 5, `tint multiplies (red x green = black, rgb ${tintedRed})`);
        const ignored = shotColor({ color: [1, 0, 0], roughness: 1, vertexColorTint: false }, green);
        assert(ignored[0] > 60 && ignored[1] < 5, `vertexColorTint false ignores them (rgb ${ignored})`);
        light.destroy();
    }

    // ---- A glow spelt as elsewhere is refused, and not passed over ---------
    for (const [make, more] of [['createMesh', { mesh: 'sphere' }], ['createInstancedMesh', { capacity: 1 }]]) {
        for (const glow of [{ emissive: [1, 0, 0] }, { emissive: 1, emissiveIntensity: 3 }]) {
            let said = '';
            try { scn[make]({ ...more, ...glow }); } catch (e) { said = String(e); }
            assert(said.includes('emissiveColor'), `${make} with ${JSON.stringify(glow)} says how it is spelt (${said})`);
        }
    }

    // ---- Wind: swaying meshes move over time; others stay put --------------
    {
        scn.setCamera({ fov: 40, near: 0.1, far: 30, position: [0, 1, 6], target: [0, 1, 0] });
        const light = scn.createLight({ type: 'directional', direction: [0, -0.5, -1], intensity: 3 });
        // Two tall thin blades whose tops bend (vertex colour R is the bend):
        // the left one without `wind`, the right one with it.
        const blade = (x) => ({
            positions: new Float32Array([x - 0.1, 0, 0, x + 0.1, 0, 0, x + 0.1, 2, 0, x - 0.1, 2, 0]),
            normals: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]),
            colors: new Float32Array([0, 0, 0, 1, 0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1]),
            indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
        });
        scn.setWind({ direction: [1, 0, 0], strength: 0.6, frequency: 3 });
        scn.createMesh(Object.assign(blade(-1), { color: [1, 1, 1], vertexColorTint: false }));
        scn.createMesh(Object.assign(blade(1), { color: [1, 1, 1], vertexColorTint: false, wind: 1 }));
        const a = scn.captureFrame();
        advanceTime(400);
        const b = scn.captureFrame();
        assert(diffCount(a, b, 4, 0, C) === 0, 'a mesh without `wind` does not sway');
        assert(diffCount(a, b, 4, C, SIZE) > 3, `a wind mesh sways between frames (${diffCount(a, b, 4, C, SIZE)} px)`);
        light.destroy();
    }
}
