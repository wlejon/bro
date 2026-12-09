// Headless test: a kernel's arguments by name, one plain object in place of
// the positional ones (dispatch, run, eval, bind, compareCpuGpu), and an
// integer parameter refusing a fraction instead of truncating it.

function throwsWith(fn, pattern) {
    try { fn(); } catch (e) { return pattern.test(String(e.message || e)) ? true : String(e.message || e); }
    return 'did not throw';
}
const near = (a, b) => Math.abs(a - b) < 1e-5;

assert(typeof bro.kernel === 'object', 'bro.kernel namespace exists');
if (!bro.kernel.available) {
    skipTest('bro.kernel is compiled out of this build');
} else {
    const mod = bro.kernel.compile(`
        @kernel @grid(1)
        fn k_fill(g: grid<1>, src: read_store<f32, 1>, dst: write_store<f32, 1>, gain: f32, bias: f32) {
            dst[g.x()] = src[g.x()] * gain + bias;
        }
        @cpu @kernel
        fn k_pt(x: f32, gain: f32, n: i32) -> f32 { return x * gain + (n as f32); }

        pub struct Params { gain: f32, bias: f32 }
        @kernel @grid(1)
        fn k_struct(g: grid<1>, p: Params, dst: write_store<f32, 1>) {
            dst[g.x()] = (g.x() as f32) * p.gain + p.bias;
        }
        pub fn scale(x: f32, k: f32) -> f32 { return x * k; }
        @kernel @grid(1)
        fn k_probed(g: grid<1>, dst: write_store<f32, 1>, gain: f32) {
            let v = probe("v", (g.x() as f32) * gain);
            dst[g.x()] = v;
        }
        @kernel @grid(1)
        fn k_noop(g: grid<1>, s: f32) { }
        @kernel @grid(1)
        fn k_two(g: grid<1>, a: Params, b: Params) -> f32 { return a.gain * b.gain + a.bias + b.bias; }
        @cpu @kernel
        fn k_lead(p: Params, x: f32) -> f32 { return x * p.gain + p.bias; }
        @kernel @grid(1)
        fn k_only(g: grid<1>, p: Params) -> f32 { return (g.x() as f32) * p.gain + p.bias; }
    `, { file: 'named_args.bk' });
    const N = 8;
    const input = new Float32Array([1, 2, 3, 4, 5, 6, 7, 8]);
    const fill = mod.kernel('k_fill');

    // run (CPU) by name, in any order, equals the positional call.
    const pos = new Float32Array(N), byName = new Float32Array(N);
    fill.run([N], input, pos, 2, 1);
    fill.run([N], { bias: 1, dst: byName, gain: 2, src: input });
    assert(byName.every((v, i) => v === pos[i]) && byName[0] === 3, `run by name matches positional (${byName.slice(0, 3)})`);

    // A name the kernel lacks, one left out, and the grid named.
    let r = throwsWith(() => fill.run([N], { src: input, dst: byName, gain: 2, bais: 1 }), /no parameter 'bais'.*takes src, dst, gain, bias/);
    assert(r === true, `an unknown name is named with what the kernel takes (${r})`);
    r = throwsWith(() => fill.run([N], { src: input, dst: byName }), /missing 'gain', 'bias'/);
    assert(r === true, `every missing name is listed (${r})`);
    r = throwsWith(() => fill.run([N], { g: 1, src: input, dst: byName, gain: 2, bias: 1 }), /'g'.*is not an argument/);
    assert(r === true, `the grid is not an argument by name (${r})`);

    // Point kernels: eval by name; an integer parameter refuses a fraction.
    const pt = mod.kernel('k_pt');
    assert(near(pt.eval({ x: 2, gain: 3, n: 1 }), 7), `eval by name (${pt.eval({ x: 2, gain: 3, n: 1 })})`);
    assert(near(pt.eval(2, 3, 1), 7), 'eval positional still works');
    r = throwsWith(() => pt.eval(2, 3, 1.7), /'n' is i32 and takes an integer, got 1\.7/);
    assert(r === true, `a fraction for an i32 is refused (${r})`);
    r = throwsWith(() => pt.eval({ x: 2, gain: 3, n: 0.5 }), /'n' is i32 and takes an integer/);
    assert(r === true, `a fraction for an i32 by name is refused (${r})`);

    // bind by name: the named are pinned, the rest are holes in order.
    const bound = pt.bind({ gain: 3, n: 1 });
    assert(near(bound(2), 7) && near(bound(4), 13), `bind by name leaves x a hole (${bound(2)}, ${bound(4)})`);
    const boundPos = pt.bind(undefined, 3, 1);
    assert(near(boundPos(2), 7), 'positional bind still works');

    // A mod.fn harness and the diagnostics take names too.
    const scale = mod.fn('scale');
    assert(near(scale.eval({ x: 2, k: 4 }), 8), `fn.eval by name (${scale.eval({ x: 2, k: 4 })})`);
    const fr = scale.run(3, { x: new Float32Array([1, 2, 3]), k: 2 });
    assert(fr[2] === 6, `fn.run by name, a typed array and a broadcast (${fr})`);
    const chk = fill.check([N], { src: input, dst: new Float32Array(N), gain: 2, bias: 1 });
    assert(chk && chk.ok !== false, `check by name (${JSON.stringify(chk).slice(0, 100)})`);

    // probe and probeIf take names (with the options after them).
    const probed = mod.kernel('k_probed');
    const pv = probed.probe(3, [N], { dst: new Float32Array(N), gain: 2 });
    assert(pv && pv.v === 6, `probe by name (${JSON.stringify(pv)})`);
    const hits = probed.probeIf([N], { dst: new Float32Array(N), gain: 2 }, { gpu: false, maxSamples: 4 });
    assert(hits !== undefined, `probeIf by name with options (${JSON.stringify(hits).slice(0, 80)})`);

    // Structs: two struct parameters positionally are not names; an object of
    // the first parameter's fields is that struct, not names (bind pins it).
    const two = mod.kernel('k_two').run([1], { gain: 2, bias: 1 }, { gain: 3, bias: 1 });
    assert(two[0] === 8, `two struct parameters positionally (${two[0]})`);
    const lead = mod.kernel('k_lead').bind({ gain: 2, bias: 1 });
    assert(near(lead(3), 7), `bind of the first parameter's struct pins it (${lead(3)})`);
    const leadNamed = mod.kernel('k_lead').bind({ x: 3 });
    assert(near(leadNamed({ gain: 2, bias: 1 }), 7), `bind by name leaves the struct a hole (${leadNamed({ gain: 2, bias: 1 })})`);

    // A single struct parameter keeps taking a plain object of its fields;
    // { p: {...} } is that parameter by name.
    const only = mod.kernel('k_only');
    const a = only.run([4], { gain: 2, bias: 1 });
    const b = only.run([4], { p: { gain: 2, bias: 1 } });
    assert(a[3] === 7 && b[3] === 7, `one struct parameter: its fields, or it by name (${a[3]}, ${b[3]})`);

    // compareCpuGpu takes (grid, {named}, opts).
    if (bro.kernel.gpu) {
        const rep = fill.compareCpuGpu([N], { src: input, dst: new Float32Array(N), gain: 2, bias: 1 }, { absTol: 1e-6 });
        assert(rep.ok && rep.elementsCompared === N, `compareCpuGpu by name with options (${JSON.stringify(rep).slice(0, 120)})`);
    }

    if (!bro.kernel.gpu) {
        skipTest('no GPU device for bro.kernel (CPU cases ran)');
    } else {
        // dispatch (GPU) by name equals positional.
        const src = bro.kernel.createBuffer(input);
        const d1 = bro.kernel.createBuffer(N * 4), d2 = bro.kernel.createBuffer(N * 4);
        fill.dispatch([N], src, d1, 2, 1);
        fill.dispatch([N], { gain: 2, bias: 1, src, dst: d2 });
        const o1 = new Float32Array(N), o2 = new Float32Array(N);
        d1.read(o1); d2.read(o2);
        assert(o2.every((v, i) => v === o1[i]) && o2[7] === 17, `dispatch by name matches positional (${o2.slice(5)})`);

        // A struct parameter from a plain object, positional and by name.
        const ks = mod.kernel('k_struct');
        const s1 = bro.kernel.createBuffer(N * 4), s2 = bro.kernel.createBuffer(N * 4);
        ks.dispatch([N], { gain: 0.5, bias: 2 }, s1);
        ks.dispatch([N], { dst: s2, p: { gain: 0.5, bias: 2 } });
        const q1 = new Float32Array(N), q2 = new Float32Array(N);
        s1.read(q1); s2.read(q2);
        assert(q1[4] === 4 && q2[4] === 4, `a struct parameter from an object, on the GPU (${q1[4]}, ${q2[4]})`);

        // dispatchCounted, a batch, a KernelFn's dispatch, and a recorded
        // graph (its scalars are handles inside the names) by name.
        const counts = bro.kernel.createBuffer(new Uint32Array([1, 1, 1]));
        const c1 = bro.kernel.createBuffer(N * 4), c2 = bro.kernel.createBuffer(N * 4), c3 = bro.kernel.createBuffer(N * 4);
        fill.dispatchCounted(counts, 0, [N], { src, dst: c1, gain: 2, bias: 1 });
        bro.kernel.batch(() => fill.dispatch([N], { src, dst: c2, gain: 2, bias: 1 }));
        const graph = bro.kernel.record((rec) => {
            fill.dispatch([N], { src, dst: c3, gain: rec.scalar('gain', 2), bias: 1 });
        });
        graph.run({ gain: 3 });
        const r1 = new Float32Array(N), r2 = new Float32Array(N), r3 = new Float32Array(N);
        c1.read(r1); c2.read(r2); c3.read(r3);
        assert(r1[7] === 17 && r2[7] === 17, `dispatchCounted and a batch by name (${r1[7]}, ${r2[7]})`);
        assert(r3[7] === 25, `a recorded graph by name, its scalar patched (${r3[7]})`);
        // A graph scalar handle is an argument, not names, even alone.
        const g2 = bro.kernel.record((rec) => { mod.kernel('k_noop').dispatch([1], rec.scalar('s', 1)); });
        g2.run({ s: 2 });
        assert(g2.commandCount === 1, 'a lone graph scalar is a positional argument');
        graph.destroy(); g2.destroy();
        const fx = bro.kernel.createBuffer(new Float32Array([1, 2, 3]));
        const fo = new Float32Array(3);
        scale.dispatch(3, { x: fx, k: 2 }).read(fo);
        assert(fo[2] === 6, `KernelFn.dispatch by name (${fo})`);
    }
}
