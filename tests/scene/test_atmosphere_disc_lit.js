// setAtmosphere's discLitFrom: the sun's disc drawn as a sphere lit from a
// direction, a moon in the sun's place. Lit from the right, its right half is
// bright and its left dark but for the earthshine; lit from behind the eye
// (full), it is as bright as the disc that shines itself; omitted, the disc
// shines itself as before.

const S = 128;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(S));
cv.setAttribute('height', String(S));
document.body.appendChild(cv);
flush();
const scene = cv.getContext('scene');

const lum = (img, x, y) => {
    const i = (y * img.width + x) * 4;
    return (img.data[i] + img.data[i + 1] + img.data[i + 2]) / 3;
};

if (!scene) {
    missingGpuContext('scene');
} else {
    const el = 30 * Math.PI / 180;
    const toSun = [0, Math.sin(el), -Math.cos(el)];
    scene.createLight({ type: 'directional', direction: toSun.map((v) => -v), intensity: 300 });
    scene.createMesh({
        positions: new Float32Array([-1e4, 0, -1e4, 1e4, 0, -1e4, -1e4, 0, 1e4, 1e4, 0, 1e4]),
        normals: new Float32Array([0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0]),
        indices: new Uint32Array([0, 2, 1, 1, 2, 3]), color: [0.5, 0.5, 0.5],
    });
    scene.setExposure({ mode: 'fixed', ev: 16 });
    // The camera on the disc: 0.05 rad of a 20 degree view is about 18 px.
    scene.setCamera({ fov: 20, near: 1, far: 20000, position: [0, 100, 0], target: [0, 100 + toSun[1] * 100, toSun[2] * 100] });
    const r = Math.round((0.05 / (10 * Math.PI / 180)) * (S / 2));
    const disc = (litFrom) => {
        scene.setAtmosphere({ enabled: true, sunAngularRadius: 0.05, ...(litFrom ? { discLitFrom: litFrom } : {}) });
        const s = perf.settle();
        assert(s.settled, 'the sky settles: ' + JSON.stringify(s.pending));
        const img = scene.captureFrame();
        const c = S >> 1, d = r >> 1;
        return { left: lum(img, c - d, c), centre: lum(img, c, c), right: lum(img, c + d, c) };
    };

    const own = disc(null);
    const side = disc([1, 0, 0]);
    const full = disc([0, -toSun[1], -toSun[2]]);
    console.log(`own ${JSON.stringify(own)} side ${JSON.stringify(side)} full ${JSON.stringify(full)}`);
    assert(own.centre > 100, `the self-lit disc reads ${own.centre}`);
    assert(side.right > 100 && side.left < 25, `lit from the right: left ${side.left}, right ${side.right}`);
    assert(Math.abs(full.centre - own.centre) < 30, `full ${full.centre} against the self-lit ${own.centre}`);
    console.log('ATMOSPHERE DISC LIT OK');
}
