// A scene without a background lies on the page: a pixel its shape half covers
// is half the shape's colour and half the page's, never brighter than both.
// And light that covers nothing still shows there.

const SIZE = 96;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');

if (!scn) {
    missingGpuContext('scene');
} else {
    scn.setMSAA(4);
    scn.setCamera({ fov: 40, near: 0.1, far: 20, position: [0, 4, 0.001], target: [0, 0, 0] });
    scn.setAmbient([0.4, 0.4, 0.4]);
    scn.createLight({ type: 'directional', direction: [0, -1, 0], intensity: 2 });
    const quad = scn.createMesh({
        positions: new Float32Array([-1, 0, -1, -1, 0, 1, 1, 0, 1, 1, 0, -1]),
        normals: new Float32Array([0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0]),
        indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
        color: [0.6, 0.6, 0.6],
    });
    quad.setRotation(0, Math.sin(0.15), 0, Math.cos(0.15));

    for (const mode of ['agx', 'aces', 'reinhard']) {
        scn.setToneMap({ mode });
        for (let i = 0; i < 4; i++) scn.captureFrame();
        const { data, width } = scn.captureFrame(), mid = ((SIZE / 2) * width + SIZE / 2) * 4, whole = data[mid + 1];
        assert(data[mid + 3] === 255 && whole > 60, `${mode}: the quad is drawn (${whole})`);
        let edges = 0, worst = 0;
        for (let i = 0; i < data.length; i += 4) {
            const a = data[i + 3] / 255;
            if (a <= 0.1 || a >= 0.9) continue;
            edges++;
            worst = Math.max(worst, Math.abs(data[i + 1] - whole * a));
        }
        assert(edges > 40, `${mode}: its edges are smoothed (${edges} pixels)`);
        assert(worst < 14, `${mode}: an edge is the quad's colour times its cover (off by ${worst.toFixed(1)} of ${whole})`);
    }
    quad.destroy();
}
