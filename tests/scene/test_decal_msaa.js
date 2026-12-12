// Projected decals under MSAA (PassDecal, src/scene/vulkan/draw/pass_decal.cpp):
// a surface flush with a face of the decal box keeps the decal under every
// MSAA level. MSAA depth resolves to the nearest sample, a hair in front of
// the surface at the pixel centre; without allowing for that the wall
// reconstructs just outside the box and the decal vanished at MSAA 4 while it
// showed at 1.
//
// On a device with ray queries this is also the scene that draws the MSAA
// ray-traced light (lighting/deferred_rt.bk's deferred_rt_ms_frag). Lavapipe
// builds that shader again in the driver for each new frame setup (about
// 170 s each), so this runs apart from test_decal.js, draws each sample count
// the GPU has once, and run_tests.sh gives it the model tests' longer limit.

function patchChannelAvg(img, cx, cy, r, ch) {
    let sum = 0, n = 0;
    cx = Math.round(cx); cy = Math.round(cy);
    for (let y = cy - r; y <= cy + r; y++) {
        for (let x = cx - r; x <= cx + r; x++) {
            if (x < 0 || y < 0 || x >= img.width || y >= img.height) continue;
            sum += img.data[(y * img.width + x) * 4 + ch];
            n++;
        }
    }
    return n ? sum / n : 0;
}

// Column-major mat4 * vec4 (bromath Mat4.data, as scene.viewMatrix gives it).
function mulMat4Vec4(m, v) {
    const out = [0, 0, 0, 0];
    for (let r = 0; r < 4; r++)
        out[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3];
    return out;
}

function projectToScreen(scn, size, p) {
    const e = mulMat4Vec4(scn.viewMatrix, [p[0], p[1], p[2], 1]);
    const c = mulMat4Vec4(scn.projectionMatrix, e);
    const ndcX = c[0] / c[3], ndcY = c[1] / c[3];
    return [(ndcX * 0.5 + 0.5) * size, (1 - (ndcY * 0.5 + 0.5)) * size];
}

const S = 128;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(S));
cv.setAttribute('height', String(S));
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');
if (!scn) {
    missingGpuContext('scene');
} else {
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });
    scn.setAmbient({ color: [0.5, 0.5, 0.5] });
    scn.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 2, 4], target: [0, 0.5, 0] });
    scn.createMesh({ mesh: 'plane', halfW: 5, halfD: 5, color: [0.5, 0.5, 0.5] });
    // A 1 m cube on the floor; the decal box shares its front and side faces.
    scn.createMesh({ mesh: Mesh.box(0.5, 0.5, 0.5), color: [0.6, 0.6, 0.6], y: 0.5 });
    const wall = projectToScreen(scn, S, [0, 0.5, 0.5]);
    const results = [];
    const drawn = new Set();
    for (const msaa of [1, 2, 4, 8]) {
        scn.setMSAA(msaa);
        // A level the GPU clamps to a count already drawn is the same frame
        // again (Lavapipe: 2 is 1 and 8 is 4; Apple: 8 is 4).
        if (drawn.has(scn.msaaSamples)) {
            results.push(`msaa ${msaa}: draws ${scn.msaaSamples}`);
            continue;
        }
        drawn.add(scn.msaaSamples);
        const plain = scn.captureFrame();
        const before = patchChannelAvg(plain, wall[0], wall[1], 2, 2);
        const red = patchChannelAvg(plain, wall[0], wall[1], 2, 0);
        const decal = scn.createDecal({ modulate: [0, 0, 1, 1], size: [1, 2, 1], y: 0 });
        const img = scn.captureFrame();
        const blue = patchChannelAvg(img, wall[0], wall[1], 2, 2);
        const redAfter = patchChannelAvg(img, wall[0], wall[1], 2, 0);
        decal.destroy();
        results.push(`msaa ${msaa}: b ${before.toFixed(0)}->${blue.toFixed(0)} r ${red.toFixed(0)}->${redAfter.toFixed(0)}`);
        assert(redAfter < red * 0.6 && blue >= before - 2,
            `a wall flush with the decal box keeps the decal at MSAA ${msaa} (${results[results.length - 1]})`);
    }
    console.log('decal flush with a wall: ' + results.join('; '));
}
