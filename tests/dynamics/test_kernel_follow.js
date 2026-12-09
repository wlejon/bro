// Headless test: recorded KernelGraphs and bro.dynamics kernel fields follow what changes
// under them: a graph takes its kernels' current runtime @knobs at each run and runs a
// reloaded module's new code (throwing when the kernel's parameters changed); a kernel
// field follows bro.kernel.reload(); a field bound to a 'host' KernelBuffer reads it live,
// and keeps its last bytes after the buffer is destroyed.
if (!bro.kernel.available) {
    skipTest('bro.kernel is compiled out of this build');
} else {
    // 1. Fields: reload and live host buffers (CPU only).
    const FIELD = (k) => `
        @kernel @cpu fn k_h(x: f32, z: f32, tab: read_store<f32, 1>) -> f32 {
            return ${k} + tab[0];
        }
    `;
    const fmod = bro.kernel.compile(FIELD('1.0'), { file: 'follow_field.bk' });
    const tab = bro.kernel.createBuffer(new Float32Array([0.5]), { residency: 'host' });
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    const field = world.addKernelField({
        kernel: fmod.kernel('k_h').bind(undefined, undefined, tab), domain: 'plane', cell: 2.0,
    });
    assert(Math.abs(world.sampleField(field, 3, 4) - 1.5) < 1e-6, `field before: ${world.sampleField(field, 3, 4)}`);

    tab.write(new Float32Array([2.0]));
    assert(Math.abs(world.sampleField(field, 3, 4) - 3.0) < 1e-6, `a host buffer is read live: ${world.sampleField(field, 3, 4)}`);

    bro.kernel.reload({ 'follow_field.bk': FIELD('10.0') });
    assert(Math.abs(world.sampleField(field, 3, 4) - 12.0) < 1e-6, `the field follows the reload: ${world.sampleField(field, 3, 4)}`);

    tab.destroy();
    assert(Math.abs(world.sampleField(field, 3, 4) - 12.0) < 1e-6, `a destroyed host buffer's last bytes stay: ${world.sampleField(field, 3, 4)}`);
    const batch = new Float64Array(9);
    world.sampleFieldBatch(field, new Float64Array(18).fill(1), batch);
    assert(batch.every((v) => Math.abs(v - 12.0) < 1e-6), `batch after destroy: ${batch}`);
    world.destroy();

    // 1b. A sphere field's region update reaches patches whatever their height: the region is
    // given at the radius, the ground stands 500 m over it.
    const smod = bro.kernel.compile(`
        @kernel @cpu fn k_r(x: f32, y: f32, z: f32, lift: read_store<f32, 1>) -> f32 { return 500.0 + lift[0]; }
    `, { file: 'follow_sphere.bk' });
    const R = 2000;
    const lift = bro.kernel.createBuffer(new Float32Array([0]), { residency: 'host' });
    const sw = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    const sf = sw.addKernelField({ kernel: smod.kernel('k_r').bind(undefined, undefined, undefined, lift),
                                   domain: 'sphere', radius: R, cell: 1.0, patchCells: 8, minHeight: 400, maxHeight: 600 });
    const ball = sw.addSphere({ position: [0, R + 500 + 0.5, 0], radius: 0.5, mass: 1 });
    for (let i = 0; i < 60; i++) sw.step(1 / 60, 4);
    const y0 = sw.pose(ball)[1];
    assert(Math.abs(y0 - (R + 500.5)) < 0.1, `the ball rests on the ground: ${y0}`);
    // (Raised less than the ball's radius: the ground's mesh is one-sided.)
    lift.write(new Float32Array([0.3]));
    sw.updateKernelField(sf, { center: [0, R, 0], radius: 20 });
    for (let i = 0; i < 60; i++) sw.step(1 / 60, 4);
    const y1 = sw.pose(ball)[1];
    assert(Math.abs(y1 - (R + 500.8)) < 0.1, `the raised ground's patches were made again under the ball: ${y1}`);
    sw.destroy();
    lift.destroy();

    // 2. Graphs: runtime knobs and reload (GPU).
    if (!bro.kernel.gpu) {
        console.log('test_kernel_follow: PASS (no GPU: graphs skipped)');
    } else {
        const GRAPH = (body, extra = '') => `
            @knob const GAIN: f32 = 1.0;
            @kernel @grid(1) fn k_put(g: grid<1>, dst: write_store<f32, 1>, n: i32${extra}) {
                let i = g.x();
                if (i >= n) { return; }
                dst[i] = ${body};
            }
        `;
        const N = 32;
        const gmod = bro.kernel.compile(GRAPH('f32(i) * GAIN'), { file: 'follow_graph.bk', runtimeKnobs: true });
        const kPut = gmod.kernel('k_put');
        const dst = bro.kernel.createBuffer(N * 4);
        const graph = bro.kernel.record(() => { kPut.dispatch([N], dst, N); });
        const out = new Float32Array(N);
        const expect = (f, what) => {
            dst.read(out);
            for (let i = 0; i < N; i++) assert(Math.abs(out[i] - f(i)) < 1e-4, `${what} at ${i}: ${out[i]} want ${f(i)}`);
        };

        graph.run();
        expect((i) => i, 'recorded');
        kPut.setKnobs({ GAIN: 3.0 });
        graph.run();
        expect((i) => 3 * i, 'a runtime knob set after recording');

        // (A reload compiles the knobs' defaults: GAIN is 1 again until set.)
        bro.kernel.reload({ 'follow_graph.bk': GRAPH('f32(i) * GAIN + 100.0') });
        graph.run();
        expect((i) => i + 100, 'the reloaded code');
        kPut.setKnobs({ GAIN: 2.0 });
        graph.run();
        expect((i) => 2 * i + 100, "the reloaded kernel's runtime knob");

        bro.kernel.reload({ 'follow_graph.bk': GRAPH('f32(i) + bias', ', bias: f32') });
        let threw = '';
        try { graph.run(); } catch (e) { threw = String(e); }
        assert(threw.includes('record the KernelGraph again'), `a reload with new parameters throws: ${threw}`);

        graph.destroy();
        dst.destroy();
        console.log('test_kernel_follow: PASS');
    }
}
