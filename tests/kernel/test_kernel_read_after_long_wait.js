// A read after a long GPU wait returns its own bytes, not those of the read before it. The page
// thread waits in steps, so a dispatch longer than a step leaves timed-out waits behind it, and
// under MoltenVK those made the waits after them return before their work was done.
if (!bro.kernel.gpu) {
    console.log('SKIP test_kernel_read_after_long_wait: no GPU');
} else {
    const spin = bro.kernel.compile(`
        @kernel @grid(1)
        pub fn spin(g: grid<1>, out: write_store<f32, 1>, n: i32) {
            var v: f32 = g.x() as f32;
            for (var i: i32 = 0; i < n; i = i + 1) { v = sin(v) + 1.0; }
            out[g.x()] = v;
        }
    `, { file: 'spin.bk' }).kernel('spin');
    const N = 1 << 14, n = 427;
    const big = bro.kernel.createBuffer(N * 4), small = bro.kernel.createBuffer(n * 4);
    const bytes = new Float32Array(n), got = new Float32Array(n), one = new Float32Array(1);
    let iters = 2000, tag = 0, longWaits = 0, wrong = 0;
    // (Real time: performance.now() is the virtual clock here. A device too fast to be made to
    // wait within the cap has nothing to show.)
    const t0 = Date.now();
    while (longWaits < 15 && Date.now() - t0 < 4000) {
        const s = Date.now();
        spin.dispatch(N, big, iters);
        big.read(one);
        const ms = Date.now() - s;
        if (ms >= 35) longWaits++;
        else iters = Math.min(1000000, Math.ceil(iters * 1.5));
        if (ms > 150) iters = Math.ceil(iters / 2);
        for (let k = 0; k < 6; k++) {
            bytes.fill(++tag);
            small.write(bytes, 0);
            small.read(got);
            if (!got.every((v) => v === tag)) wrong++;
        }
    }
    assert(wrong === 0, `${wrong} of ${tag} reads returned other bytes (after ${longWaits} long waits)`);
    console.log(`PASS test_kernel_read_after_long_wait (${longWaits} long waits, ${tag} reads)`);
}
