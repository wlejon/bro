// A lit mesh that is not blended covers its pixels: its vertex colours' alpha, or
// what a fragment hook leaves in `alpha`, does not let the page behind the
// canvas through. (`alphaCutoff` still cuts by it.)

const SIZE = 48, C = SIZE / 2;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');

// What the middle pixel is, a quad there with vertex colours of this alpha.
function look(alpha, more = {}) {
    const n = scn.createMesh({
        positions: new Float32Array([-1, 0, -1, -1, 0, 1, 1, 0, 1, 1, 0, -1]),
        normals: new Float32Array([0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0]),
        indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
        colors: new Float32Array([0, 1, 2, 3].flatMap(() => [0.2, 0.6, 0.3, alpha])),
        color: [1, 1, 1],
        ...more,
    });
    const img = scn.captureFrame(), i = (C * img.width + C) * 4;
    const c = [...img.data.slice(i, i + 4)];
    n.destroy();
    return c;
}

if (!scn) {
    missingGpuContext('scene');
} else {
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });
    scn.setCamera({ fov: 40, near: 0.1, far: 20, position: [0, 4, 0.001], target: [0, 0, 0] });
    scn.setAmbient([0, 0, 0]);
    scn.createLight({ type: 'directional', direction: [0, -1, 0], intensity: 3 });

    const whole = look(1);
    assert(whole[3] === 255 && whole[1] > 60, `a quad is drawn (rgba ${whole})`);
    // (An unlit one is drawn over the picture and always blended: not asked.)
    for (const [what, more, msaa] of [['lit', {}, 1], ['cut at 0.3', { alphaCutoff: 0.3 }, 1], ['lit, four samples', {}, 4]]) {
        scn.setMSAA(msaa);
        const same = look(1, more), half = look(0.5, more);
        assert(half[3] === 255, `${what}, its vertex alpha 0.5: it covers its pixel (rgba ${half})`);
        assert([0, 1, 2].every((k) => Math.abs(half[k] - same[k]) < 3), `${what}: and is of the same colour (rgba ${half}, ${same})`);
    }
    // (Nought too, as a coat's hair length is where it has none.)
    scn.setMSAA(1);
    const none = look(0), same = look(1);
    assert(none[3] === 255, `lit, its vertex alpha 0: it covers its pixel (rgba ${none})`);
    assert([0, 1, 2].every((k) => Math.abs(none[k] - same[k]) < 3), `and is of the same colour (rgba ${none}, ${same})`);
    const gone = look(0.2, { alphaCutoff: 0.3 });
    assert(gone[1] < 10, `below its alphaCutoff it is cut away (rgba ${gone})`);
}
