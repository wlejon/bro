// perf.drawCounts(): what the camera was sent in the last scene render, draw
// by draw. Nothing is counted before the first call; after it a plain mesh
// counts one of itself, an instanced one its instances, and a culled
// instanced one only those left after the GPU's culling.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '128');
canvas.setAttribute('height', '128');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else if (!bro.kernel.available || !bro.kernel.gpu) {
    skipTest('no GPU device for bro.kernel');
} else {
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, 6], target: [0, 0, 0] });
    scene.createLight({ type: 'directional', intensity: 1 });
    const at = (xs) => {
        const rows = new Float32Array(16 * xs.length);
        xs.forEach((x, k) => rows.set([1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1], 16 * k));
        return rows;
    };
    scene.createMesh({ name: 'one', mesh: Mesh.box(1, 1, 1), y: 2 });
    scene.createInstancedMesh({ name: 'three', mesh: Mesh.box(0.2, 0.2, 0.2), instances: at([-1, 0, 1]) });
    // Two in sight, three far off to the side.
    const xs = [-1, 1, 200, 210, 220];
    const culled = scene.createInstancedMesh({ name: 'culled', mesh: Mesh.box(0.2, 0.2, 0.2), instances: at(xs) });
    culled.setCullBounds([-2, -1, -1], [221, 1, 1]);
    culled.setInstanceCullSpheres(bro.kernel.createBuffer(new Float32Array(xs.flatMap((x) => [x, 0, 0, 0.5]))));

    flush();
    const none = perf.drawCounts();
    assert(Array.isArray(none) && none.length === 0, 'the first call finds no counts');

    advanceTime(40);
    advanceTime(40);
    const counts = perf.drawCounts();
    const of = (name) => counts.filter((c) => c.name === name);
    for (const [name, n] of [['one', 1], ['three', 3], ['culled', 2]]) {
        assert(of(name).length === 1, `${name} is drawn once: ${JSON.stringify(counts)}`);
        const c = of(name)[0];
        assert(c.instances === n, `${name} draws ${n}, not ${c.instances}`);
        assert(c.each === 12 && c.triangles === 12 * n, `${name}: a box is 12 triangles (${c.each}, ${c.triangles})`);
        assert(c.level === 0 && c.translucent === false, `${name} is its only level, and opaque`);
    }
    for (let k = 1; k < counts.length; k++)
        assert(counts[k - 1].triangles >= counts[k].triangles, 'the most triangles come first');
}
