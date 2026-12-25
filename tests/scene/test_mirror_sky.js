// A smooth surface under the atmosphere mirrors the sky itself
// (shaders/common/lighting.bk's ambient: the sky-view table along R
// low in the air, not the sky light's smooth SH).
// Verifies, from 10 m over a level mirror (white, metallic, roughness 0.04)
// looking at the horizon, the sun behind the eye: the mirror k rows under
// the horizon is the sky k rows over it, at several k (its colour and its
// fall toward the zenith alike). And from under a mirror facing down, that it
// shows the planet's ground as the sky pass draws it, not a black one, and
// that where the ground is water (groundWater) the horizon it shows has no step.

function rowRGB(img, y) {
    const s = [0, 0, 0];
    for (let x = img.width / 4; x < (3 * img.width) / 4; x++) {
        const i = (y * img.width + x) * 4;
        s[0] += img.data[i]; s[1] += img.data[i + 1]; s[2] += img.data[i + 2];
    }
    return s.map((v) => v / (img.width / 2));
}
const fmt = (c) => '[' + c.map((v) => v.toFixed(1)).join(', ') + ']';

const S = 256;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(S));
canvas.setAttribute('height', String(S));
document.body.appendChild(canvas);
flush();

const scn = canvas.getContext('scene');
if (!scn) {
    missingGpuContext('scene');
} else {
    const frames = (n = 3) => { flush(); for (let i = 0; i < n; i++) advanceTime(16); };
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });
    scn.setAtmosphere({});
    const sun = scn.createLight({ type: 'directional', direction: [0, -0.7, -0.7], color: [1, 1, 1], intensity: 3 });
    scn.setCamera({ fov: 50, near: 0.5, far: 20000, position: [0, 10, 0], target: [0, 10, -100], up: [0, 1, 0] });
    const floor = scn.createMesh({ mesh: 'plane', halfW: 10000, halfD: 10000, color: [1, 1, 1], metallic: 1, roughness: 0.04 });
    frames(20);
    const img = scn.captureFrame();

    // The horizon's row (the level less its dip from 10 m, a few hundredths
    // of a degree: under a row).
    const h = S / 2;
    let worst = 0;
    const rows = [];
    for (const k of [12, 30, 60, 100]) {
        const sky = rowRGB(img, h - k), mirror = rowRGB(img, h + k);
        const off = Math.max(...[0, 1, 2].map((c) => Math.abs(mirror[c] - sky[c]) / Math.max(sky[c], 8)));
        worst = Math.max(worst, off);
        rows.push(`${k}: sky ${fmt(sky)} mirror ${fmt(mirror)}`);
    }
    assert(worst < 0.15, `the mirror is the sky (worst ${(100 * worst).toFixed(1)}% off; ${rows.join('; ')})`);
    console.log(`test_mirror_sky: OK (worst ${(100 * worst).toFixed(1)}% off; ${rows.join('; ')})`);

    // Under a ceiling that mirrors: k rows over the horizon is the ground k rows under it.
    scn.destroyNode(floor);
    const ceiling = scn.createMesh({ mesh: 'plane', halfW: 10000, halfD: 10000, color: [1, 1, 1], metallic: 1, roughness: 0.04, y: 30 });
    ceiling.setRotation(1, 0, 0, 0);
    const under = (water) => {
        scn.setAtmosphere({ groundAlbedo: [0.3, 0.2, 0.1], groundWater: water });
        scn.setCamera({ fov: 50, near: 0.5, far: 20000, position: [0, 20, 0], target: [0, 20, -100], up: [0, 1, 0] });
        frames(20);
        return scn.captureFrame();
    };
    const land = under(false);
    for (const k of [30, 60, 100]) {
        const ground = rowRGB(land, h + k), mirror = rowRGB(land, h - k);
        const off = Math.max(...[0, 1, 2].map((c) => Math.abs(mirror[c] - ground[c]) / Math.max(ground[c], 8)));
        assert(ground[0] > 8 && off < 0.15, `the mirror shows the ground (row ${k}: ground ${fmt(ground)} mirror ${fmt(mirror)})`);
    }
    scn.destroyNode(ceiling);
    const step = (img) => { const a = rowRGB(img, h - 4), b = rowRGB(img, h + 4); return Math.abs(a[2] - b[2]) / a[2]; };
    const dry = step(under(false)), wet = step(under(true));
    assert(wet < 0.35 && wet < 0.6 * dry, `water goes over into the sky at the horizon (${wet.toFixed(2)} of it, land ${dry.toFixed(2)})`);
    console.log(`  ground mirrored; step at the horizon: land ${dry.toFixed(2)}, water ${wet.toFixed(2)}`);

    // From 80 km, where the sky about the eye is black, water still mirrors the sky over it.
    sun.intensity = 15;
    const high = (atmosphere) => {
        scn.setAtmosphere({ groundAlbedo: [0, 0, 0], ...atmosphere });
        scn.setCamera({ fov: 50, near: 10, far: 2000000, position: [0, 80000, 0], target: [0, 0, -100000], up: [0, 1, 0] });
        frames(20);
        return scn.captureFrame();
    };
    const black = rowRGB(high({ groundWater: false }), h), sea = rowRGB(high({ groundWater: true }), h);
    sun.intensity = 3;
    assert(sea[1] > black[1] + 0.8, `the sea from high up mirrors a sky (${fmt(sea)}, under the air alone ${fmt(black)})`);

    // And stars are over the planet's edge, not in front of it.
    const lit = (stars) => {
        scn.setStarfield(stars ? { starCount: 4000, starSize: 200 } : null);
        frames(6);
        return scn.captureFrame();
    };
    const without = lit(false), withStars = lit(true);
    let onGround = 0;
    for (let i = h * S * 4; i < S * S * 4; i += 4) if (Math.abs(withStars.data[i] - without.data[i]) > 24) onGround++;
    scn.setCamera({ fov: 50, near: 10, far: 2000000, position: [0, 80000, 0], target: [0, 180000, -100000], up: [0, 1, 0] });
    const up = lit(true), dark = lit(false);
    let inSky = 0;
    for (let i = 0; i < S * S * 4; i += 4) if (Math.abs(up.data[i] - dark.data[i]) > 24) inSky++;
    assert(inSky > 0 && onGround === 0, `stars in the sky (${inSky} pixels) and none on the ground (${onGround})`);
    console.log(`  from 80 km: sea ${fmt(sea)}, air alone ${fmt(black)}; stars: ${inSky} pixels of sky, ${onGround} of ground`);
}
