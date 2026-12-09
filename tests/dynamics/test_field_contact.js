// Headless test: a kernel field's collision surface queries ({ surface: 'collision' }) answer
// with the triangles its bodies collide with, not the function: equal to the function at the
// grid's vertices, the triangle between them elsewhere, and the same before a patch is built
// (from the corner samples) as after (from the patch).
if (!bro.kernel.available) {
    skipTest('bro.kernel is compiled out of this build');
} else {
    const near = (a, b, tol, what) => assert(Math.abs(a - b) <= tol, `${what}: ${a} want ${b} (+-${tol})`);
    const C = { surface: 'collision' };

    // 1. Plane: h = 0.25 x^2 + 0.1 z, cell 2.
    const pmod = bro.kernel.compile(`
        @kernel @cpu fn k_bowl(x: f32, z: f32) -> f32 { return 0.25 * x * x + 0.1 * z; }
    `, { file: 'contact_plane.bk' });
    const fn = (x, z) => 0.25 * x * x + 0.1 * z;
    const cell = 2;
    // Box3D's split: the triangle (i,j) (i+1,j) (i,j+1) where fx + fz <= 1, else (i+1,j+1) (i,j+1) (i+1,j).
    const tri = (x, z) => {
        const i = Math.floor(x / cell), j = Math.floor(z / cell);
        const fx = x / cell - i, fz = z / cell - j;
        const h = (a, b) => Math.fround(fn((i + a) * cell, (j + b) * cell));
        if (fx + fz <= 1) return h(0, 0) + fx * (h(1, 0) - h(0, 0)) + fz * (h(0, 1) - h(0, 0));
        return h(1, 1) - (1 - fx) * (h(1, 1) - h(0, 1)) - (1 - fz) * (h(1, 1) - h(1, 0));
    };
    const w = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    const f = w.addKernelField({ kernel: pmod.kernel('k_bowl'), domain: 'plane', cell, patchCells: 8,
                                 minHeight: -10, maxHeight: 60 });
    const pts = [[2, 4], [3, 4.5], [3.5, 5.5], [-3, -1.25], [7.9, 0.1]];
    const before = [];
    for (const [x, z] of pts) {
        const got = w.sampleField(f, x, z, C);
        before.push(got);
        near(got, tri(x, z), 1e-4, `plane collision at ${x},${z} (no patch)`);
    }
    near(w.sampleField(f, 3, 4.5), fn(3, 4.5), 1e-4, 'the function itself is the default');
    assert(Math.abs(w.sampleField(f, 3, 4.5, C) - fn(3, 4.5)) > 0.2, 'the triangle and the function differ mid-cell');
    // The normal: the triangle's (fx + fz <= 1 at (3, 4.5): corners (2,4) (4,4) (2,6)).
    const sx = fn(4, 4) - fn(2, 4), sz = fn(2, 6) - fn(2, 4);
    const nl = Math.hypot(sx, cell, sz);
    const n = w.sampleFieldNormal(f, [3, 0, 4.5], C);
    near(n[0], -sx / nl, 1e-4, 'normal x'); near(n[1], cell / nl, 1e-4, 'normal y'); near(n[2], -sz / nl, 1e-4, 'normal z');

    // Bodies over the points build their patches; the answers stay (to the patch's 16-bit steps).
    for (const [x, z] of pts) w.addSphere({ position: [x, fn(x, z) + 0.6, z], radius: 0.25, mass: 1 });
    w.step(1 / 60, 4);
    const step = 70 / 65535;
    pts.forEach(([x, z], k) => near(w.sampleField(f, x, z, C), before[k], step, `plane collision at ${x},${z} (patch)`));

    const out = new Float64Array(pts.length), normals = new Float32Array(pts.length * 3);
    w.sampleFieldBatch(f, new Float64Array(pts.flat()), out, { surface: 'collision', normals });
    pts.forEach(([x, z], k) => near(out[k], before[k], step, `batch at ${x},${z}`));
    near(normals[3], n[0], 1e-3, 'batch normal x'); near(normals[4], n[1], 1e-3, 'batch normal y');
    w.destroy();

    // 2. Sphere: a constant 5 m over R = 400; the surface is the chords between vertices.
    const smod = bro.kernel.compile(`
        @kernel @cpu fn k_flat(x: f32, y: f32, z: f32) -> f32 { return 5.0; }
    `, { file: 'contact_sphere.bk' });
    const R = 400;
    const sw = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    const sf = sw.addKernelField({ kernel: smod.kernel('k_flat'), domain: 'sphere', radius: R, cell: 4, patchCells: 8,
                                   minHeight: 0, maxHeight: 10 });
    // A cube face's centre is a vertex (u = v = 0 is a cell corner).
    near(sw.sampleField(sf, [0, 1, 0], C), 5, 1e-6, 'sphere collision at a vertex');
    const dirs = [[0.003, 1, 0.0021], [0.3, 0.8, 0.1], [-0.2, -0.9, 0.4]];
    const sb = [];
    for (const d of dirs) {
        const e = sw.sampleField(sf, d, C);
        sb.push(e);
        assert(e < 5 && e > 4.9, `a chord lies under the 5 m sphere at ${d}: ${e}`);
        near(sw.sampleField(sf, d), 5, 1e-6, 'the function');
    }
    for (const d of dirs) {
        const l = Math.hypot(...d);
        sw.addSphere({ position: d.map((v) => v / l * (R + 5.6)), radius: 0.25, mass: 1 });
    }
    sw.step(1 / 60, 4);
    dirs.forEach((d, k) => near(sw.sampleField(sf, d, C), sb[k], 1e-5, `sphere collision at ${d} (patch)`));
    const sn = sw.sampleFieldNormal(sf, dirs[1], C);
    const l1 = Math.hypot(...dirs[1]);
    assert(sn[0] * dirs[1][0] / l1 + sn[1] * dirs[1][1] / l1 + sn[2] * dirs[1][2] / l1 > 0.999, `sphere normal: ${sn}`);
    sw.destroy();
    console.log('test_field_contact: PASS');
}
