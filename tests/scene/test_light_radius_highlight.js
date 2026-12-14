// A spot or point light's radius widens its highlight as it softens its
// shadow (docs/scene-nodes-api.js, LightNodeOptions radius): a lamp mirrored
// in a metal floor shows a highlight spread over more of the floor the
// larger the lamp, carrying about the light it did. Both the lights the
// tiles carry (casting no shadow) and those the lighting block does
// (casting one) are measured: the frame lit by the lamp less the frame with
// the lamp dark is its light alone.

const PX = 256;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(PX));
cv.setAttribute('height', String(PX));
document.body.appendChild(cv);
flush();
const scene = cv.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setBounce(false);
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setAmbient({ intensity: 0 });
    scene.createMesh({ mesh: Mesh.plane(40, 40), color: [1, 1, 1], metallic: 1, roughness: 0.3, castsShadow: false });
    // The eye and the lamp mirror each other about z 0: the highlight is at
    // the view's middle.
    scene.setCamera({ fov: 40, near: 0.1, far: 100, position: [0, 1.5, 3], target: [0, 0, 0], up: [0, 1, 0] });

    const settle = () => {
        let img = null, frames = 0;
        assert(waitUntil(() => frames >= 4 && scene.pendingWork().length === 0,
                         { step: () => { img = scene.captureFrame(); frames++; } }),
               `the scene settles (${frames} frames: ${JSON.stringify(scene.pendingWork())})`);
        return img;
    };
    const lum = (img) => {
        const out = new Float64Array(PX * PX);
        for (let i = 0; i < PX * PX; i++) out[i] = img.data[i * 4] + img.data[i * 4 + 1] + img.data[i * 4 + 2];
        return out;
    };
    // The lamp's light: its sum, its peak, and how many pixels hold half its peak.
    const highlight = (castsShadow, radius) => {
        const lamp = scene.createLight({ type: 'point', position: [0, 1.5, -3], intensity: 0.5, range: 30,
                                        castsShadow, radius });
        const lit = lum(settle());
        lamp.intensity = 0;
        const dark = lum(settle());
        lamp.destroy();
        let sum = 0, peak = 0;
        const d = lit.map((v, i) => Math.max(v - dark[i], 0));
        for (const v of d) { sum += v; peak = Math.max(peak, v); }
        let area = 0;
        for (const v of d) if (v >= 0.5 * peak) area++;
        return { sum, peak, area };
    };

    for (const castsShadow of [false, true]) {
        const point = highlight(castsShadow, 0), wide = highlight(castsShadow, 0.4);
        const what = castsShadow ? 'casting a shadow' : 'casting none';
        console.log(`${what}: radius 0, peak ${(point.peak / 3).toFixed(0)}, ${point.area} pixels at half; ` +
                    `radius 0.4, peak ${(wide.peak / 3).toFixed(0)}, ${wide.area} pixels; light ${(wide.sum / point.sum).toFixed(2)} of the point's`);
        assert(point.peak < 3 * 250, `${what}: the point's highlight unclipped (${(point.peak / 3).toFixed(0)})`);
        assert(wide.area > 2 * point.area, `${what}: radius 0.4 spreads the highlight (${wide.area} pixels against ${point.area})`);
        assert(wide.peak < point.peak, `${what}: and lowers its peak`);
        const r = wide.sum / point.sum;
        assert(r > 0.6 && r < 1.5, `${what}: carrying about the point's light (${r.toFixed(2)} of it)`);
    }
}
