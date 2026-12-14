// thinPixels: instances narrower on the screen than it are thinned, the ones
// left grown so that they cover as much of it as all of them did; the same
// ones a step nearer, with more beside them; nothing wider is touched.

const SIZE = 256, N = 4000;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(SIZE));
canvas.setAttribute('height', String(SIZE));
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else if (!bro.kernel.available || !bro.kernel.gpu) {
    skipTest('no GPU device for bro.kernel');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setAmbient({ color: [0, 0, 0] });
    // Squares over a wall 20 m wide, each in a cell of its own.
    const side = Math.ceil(Math.sqrt(N)), rows = new Float32Array(16 * N), spheres = new Float32Array(4 * N), r = 0.05;
    for (let k = 0; k < N; k++) {
        const x = ((k % side + 0.5) / side - 0.5) * 20, y = ((Math.floor(k / side) + 0.5) / side - 0.5) * 20;
        rows.set([1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, 0, 1, 1, 1, 1], 16 * k);
        spheres.set([x, y, 0, r], 4 * k);
    }
    const w = r * Math.SQRT2;
    const node = scene.createInstancedMesh({ name: 'squares', mesh: Mesh.box(w, w, 0.001), instances: rows, emissive: 1, emissiveColor: [1, 1, 1], color: [0, 0, 0, 1] });
    node.setCullBounds([-11, -11, -1], [11, 11, 1]);
    node.setInstanceCullSpheres(bro.kernel.createBuffer(spheres));
    assert(node.thinPixels === 0, 'nothing is thinned unasked');
    perf.drawCounts();

    // At z the spheres are 2r / z * (SIZE / 2) / tan(fov / 2) pixels wide.
    const fov = 40, wide = (z) => 2 * r / z * (SIZE / 2) / Math.tan(fov * Math.PI / 360);
    const look = (z) => {
        scene.setCamera({ fov, near: 0.1, far: 200, position: [0, 0, z], target: [0, 0, 0] });
        const s = perf.settle();
        assert(s.settled, `the view from ${z} m settles: ${JSON.stringify(s.pending)}`);
        const img = scene.captureFrame();
        let sum = 0;
        for (let i = 0; i < img.data.length; i += 4) sum += img.data[i];
        return { drawn: perf.drawCounts().find((d) => d.name === 'squares').instances, light: sum / 255 };
    };
    const z = 40, whole = look(z);
    assert(whole.drawn === N, `every one of ${N} is drawn: ${whole.drawn}`);
    node.thinPixels = 4;
    const thin = look(z), share = wide(z) ** 2 / (0.75 * 16);
    assert(Math.abs(thin.drawn / N - share) < 0.06, `${wide(z).toFixed(2)} px wide, ${(share * 100).toFixed(0)}% are drawn: ${thin.drawn} of ${N}`);
    assert(Math.abs(thin.light / whole.light - 1) < 0.15, `they cover what all of them did: ${thin.light.toFixed(0)} of ${whole.light.toFixed(0)}`);
    node.thinPixels = wide(z) * 0.9;   // (the corners are farther off)
    const none = look(z);
    assert(none.drawn === N && Math.abs(none.light - whole.light) < 1, `what is as wide as asked stays as it is: ${none.drawn}, ${none.light}`);
}
