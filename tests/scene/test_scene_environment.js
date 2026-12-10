// The scene's environment and sky, by their pixels:
//   - an HDR panorama (setEnvironment) lights meshes through its irradiance
//     and draws as the sky; rotation turns both, intensity scales both,
//     background: false keeps the light and drops the sky, and clearing it
//     brings back the transparent background;
//   - the physical atmosphere (setAtmosphere) draws a blue day sky;
//   - the starfield (setStarfield) draws stars into the sky.
// The panorama is written here as a Radiance .hdr: four quadrants of
// longitude, red / green / blue / black, so any face of a white box picks up
// a colour from the quarter of the world it faces.

const fs = require('fs');
const os = require('os');
const path = require('path');
const tmpDir = path.join(os.tmpdir(), 'bro_test_env_' + Date.now());
fs.mkdirSync(tmpDir, { recursive: true });

// Flat (non-RLE) RGBE scanlines.
function writeHdr(file, w, h, colorAt) {
    const header = `#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y ${h} +X ${w}\n`;
    const bytes = new Uint8Array(header.length + w * h * 4);
    for (let i = 0; i < header.length; i++) bytes[i] = header.charCodeAt(i);
    let o = header.length;
    for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
            const c = colorAt(x, y);
            const m = Math.max(c[0], c[1], c[2]);
            if (m < 1e-32) { o += 4; continue; }
            const e = Math.floor(Math.log2(m)) + 1;   // m / 2^e in [0.5, 1)
            const scale = 256 / Math.pow(2, e);
            bytes[o++] = Math.min(255, Math.floor(c[0] * scale));
            bytes[o++] = Math.min(255, Math.floor(c[1] * scale));
            bytes[o++] = Math.min(255, Math.floor(c[2] * scale));
            bytes[o++] = e + 128;
        }
    }
    fs.writeFileSync(file, bytes);
}

const QUADRANTS = [[1, 0, 0], [0, 1, 0], [0, 0, 1], [0, 0, 0]];
const hdrPath = path.join(tmpDir, 'quadrants.hdr');
writeHdr(hdrPath, 32, 16, (x) => QUADRANTS[Math.floor(x / 8)]);

function freshScene(size) {
    const cv = document.createElement('canvas');
    cv.setAttribute('width', String(size));
    cv.setAttribute('height', String(size));
    document.body.appendChild(cv);
    flush();
    const sc = cv.getContext('scene');
    if (sc) sc.setToneMap({ mode: 'linear', gamma: 1.0 });
    return { canvas: cv, scene: sc };
}

function dropScene(s) {
    document.body.removeChild(s.canvas);
    flush();
}

// Mean RGBA over a box.
function boxRGBA(img, x0, y0, x1, y1) {
    const sum = [0, 0, 0, 0];
    let n = 0;
    for (let y = y0; y < y1; y++) {
        for (let x = x0; x < x1; x++) {
            const i = (y * img.width + x) * 4;
            for (let c = 0; c < 4; c++) sum[c] += img.data[i + c];
            n++;
        }
    }
    return sum.map((v) => v / n);
}

const fmt = (c) => '(' + c.map((v) => v.toFixed(0)).join(',') + ')';
const chroma = (c) => Math.max(c[0], c[1], c[2]) - Math.min(c[0], c[1], c[2]);
const rgbDiff = (a, b) => Math.abs(a[0] - b[0]) + Math.abs(a[1] - b[1]) + Math.abs(a[2] - b[2]);

const probe = freshScene(32);
if (!probe.scene) {
    missingGpuContext('scene');
} else {
    dropScene(probe);
    const SIZE = 128;

    // =====================================================================
    // Panorama IBL + skybox.
    // =====================================================================
    {
        const s = freshScene(SIZE);
        const sc = s.scene;
        sc.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 5], target: [0, 0, 0] });
        sc.createLight({ type: 'directional', intensity: 0 });   // no sun: only the environment lights
        sc.setAmbient({ color: [0, 0, 0] });
        sc.createMesh({ mesh: Mesh.box(1.5, 1.5, 0.2), color: [1, 1, 1, 1], roughness: 1, metallic: 0 });

        const face = (img) => boxRGBA(img, 56, 56, 72, 72);
        const sky = (img) => boxRGBA(img, 2, 2, 18, 18);

        const before = sc.captureFrame();
        assert(sky(before)[3] < 5, `no environment: the background is clear ${fmt(sky(before))}`);

        assert(sc.setEnvironment({ panorama: hdrPath }) === true, 'the panorama loads');
        const lit = sc.captureFrame();
        const f0 = face(lit), s0 = sky(lit);
        assert(chroma(f0) > 25, `the panorama tints the box's face ${fmt(f0)} (was ${fmt(face(before))})`);
        assert(s0[3] > 250 && chroma(s0) > 60, `the panorama draws as the sky ${fmt(s0)}`);

        sc.setEnvironment({ rotation: Math.PI / 2 });
        const turned = sc.captureFrame();
        const f1 = face(turned), s1 = sky(turned);
        assert(rgbDiff(f0, f1) > 40, `rotation turns the lighting: ${fmt(f0)} -> ${fmt(f1)}`);
        assert(rgbDiff(s0, s1) > 60, `rotation turns the sky: ${fmt(s0)} -> ${fmt(s1)}`);

        sc.setEnvironment({ intensity: 2 });
        const bright = sc.captureFrame();
        const f2 = face(bright);
        const sum = (c) => c[0] + c[1] + c[2];
        assert(sum(f2) > sum(f1) * 1.5, `intensity scales the lighting: ${fmt(f1)} -> ${fmt(f2)}`);

        // background: false keeps the lighting and drops the sky: the frame
        // is clear where nothing draws (the canvas's own background shows).
        sc.setEnvironment({ background: false });
        const studio = sc.captureFrame();
        assert(sky(studio)[3] < 5, `background: false draws no sky ${fmt(sky(studio))}`);
        assert(rgbDiff(face(studio), f2) < 6, `background: false keeps the lighting: ${fmt(f2)} -> ${fmt(face(studio))}`);
        sc.setEnvironment({ background: true });
        assert(sky(sc.captureFrame())[3] > 250, 'background: true draws the sky again');

        // A panorama wider than any device's image limit is refused up
        // front (the bake would fail on the next frame), keeping the
        // current environment.
        const widePath = path.join(tmpDir, 'too_wide.hdr');
        writeHdr(widePath, 65537, 2, () => [1, 1, 1]);
        assert(sc.setEnvironment({ panorama: widePath }) === false, 'an over-limit panorama is refused');
        assert(sc.setEnvironment({ panorama: path.join(tmpDir, 'missing.hdr') }) === false,
               'a panorama that does not load reports false');
        const kept = face(sc.captureFrame());
        assert(rgbDiff(kept, f2) < 6, `the refused panorama keeps the environment: ${fmt(f2)} -> ${fmt(kept)}`);

        sc.setEnvironment(null);
        const cleared = sc.captureFrame();
        assert(sky(cleared)[3] < 5, `clearing the environment clears the sky ${fmt(sky(cleared))}`);
        dropScene(s);
    }

    // =====================================================================
    // A sun past the half-float range (65504) still lights: the panorama is
    // black but for an equator band at 1e5, which must clamp to the brightest
    // half, not overflow to an infinity the bake drops as black.
    // =====================================================================
    {
        const sunPath = path.join(tmpDir, 'sun.hdr');
        writeHdr(sunPath, 32, 16, (x, y) => (y === 7 || y === 8 ? [1e5, 1e5, 1e5] : [0, 0, 0]));
        const s = freshScene(SIZE);
        const sc = s.scene;
        sc.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 5], target: [0, 0, 0] });
        sc.createLight({ type: 'directional', intensity: 0 });
        sc.setAmbient({ color: [0, 0, 0] });
        sc.createMesh({ mesh: Mesh.box(1.5, 1.5, 0.2), color: [1, 1, 1, 1], roughness: 1, metallic: 0 });
        assert(sc.setEnvironment({ panorama: sunPath, intensity: 1e-4 }) === true, 'the sun panorama loads');
        const f = boxRGBA(sc.captureFrame(), 56, 56, 72, 72);
        assert(f[0] > 40 && f[1] > 40 && f[2] > 40, `an over-range sun lights the box ${fmt(f)}`);
        dropScene(s);
    }

    // =====================================================================
    // Atmosphere: a day sky above the horizon is blue.
    // =====================================================================
    {
        const s = freshScene(SIZE);
        const sc = s.scene;
        sc.setCamera({ fov: 60, near: 0.1, far: 1000, position: [0, 2, 0], target: [0, 4, -5] });
        sc.setToneMap({ mode: 'aces' });
        sc.setAtmosphere({ sunPosition: [0, 0.6, 0.8] });
        const img = sc.captureFrame();
        const c = boxRGBA(img, 40, 20, 88, 60);
        assert(c[3] > 250, `the atmosphere fills the background ${fmt(c)}`);
        assert(c[2] > c[0] + 20 && c[2] > 60, `the day sky is blue ${fmt(c)}`);

        // The same sky about a planet the scene places (planetCenter): the
        // world turned a quarter about z, so the planet's up is +x, and the
        // camera, its up and the sun turned with it, see what the y-up
        // planet under the eye gave.
        const turn = (v) => [v[1], -v[0], v[2]];
        sc.setCamera({ fov: 60, near: 0.1, far: 1000, position: [0, 0, 0], target: turn([0, 2, -5]), up: turn([0, 1, 0]) });
        sc.setAtmosphere({ sunPosition: turn([0, 0.6, 0.8]), planetCenter: [-(6360000 + 2), 0, 0] });
        const turned = sc.captureFrame();
        let diff = 0;
        for (let i = 0; i < img.data.length; i += 4)
            for (let k = 0; k < 3; k++) diff = Math.max(diff, Math.abs(img.data[i + k] - turned.data[i + k]));
        assert(diff <= 3, `a placed planet's sky is the sky about it (largest difference ${diff})`);
        dropScene(s);
    }

    // =====================================================================
    // Starfield: points of light across an otherwise black sky.
    // =====================================================================
    {
        // (The stars are narrower than a small frame's pixels, which meet few
        // of them: counted in a larger one.)
        const WIDE = SIZE * 4, s = freshScene(WIDE);
        const sc = s.scene;
        sc.setCamera({ fov: 60, near: 0.1, far: 1000, position: [0, 0, 0], target: [0, 5, -1] });
        const dark = sc.captureFrame();
        sc.setStarfield({ starCount: 2000, starSize: 4 });
        const img = sc.captureFrame();
        const stars = (im) => {
            let n = 0;
            for (let i = 0; i < im.data.length; i += 4) {
                if (Math.max(im.data[i], im.data[i + 1], im.data[i + 2]) > 60) n++;
            }
            return n;
        };
        assert(stars(dark) === 0, 'no starfield: no stars');
        let open = 0;
        for (let i = 3; i < img.data.length; i += 4) if (img.data[i] < 250) open++;
        assert(open === 0, `the starfield alone covers the frame: ${open} pixels not opaque`);
        const n = stars(img);
        assert(n > 40 && n < WIDE * WIDE / 4,`the starfield draws scattered stars: ${n} bright pixels`);
        dropScene(s);
    }

    console.log('test_scene_environment: OK');
}
