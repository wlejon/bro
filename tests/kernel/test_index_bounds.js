// Headless test: no index in a .bk source reaches memory that is not its own.
//   - a local array's index is held to its elements, one element long or
//     nested in another array;
//   - a `shared` array's is too, on the CPU (kernel.check) and the GPU;
//   - stores: outside reads zero, is not written;
//   - a scene hook's read_buffer element outside the buffer reads zero.
if (!bro.kernel.available) {
    skipTest('bro.kernel is compiled out of this build');
} else {
    const mod = bro.kernel.compile(`
        @kernel @grid(1)
        fn k_one(g: grid<1>, OUT: write_store<i32, 1>, I: read_store<i32, 1>) {
            var a: array<i32, 1>;
            a[0] = 5;
            a[I[g.x()]] = 1094795585;
            OUT[g.x()] = a[0];
        }
        @kernel @grid(1)
        fn k_nested(g: grid<1>, OUT: write_store<i32, 1>, I: read_store<i32, 1>) {
            var a: array<array<i32, 3>, 2>;
            for (var r = 0; r < 2; r = r + 1) { for (var c = 0; c < 3; c = c + 1) { a[r][c] = r * 10 + c; } }
            OUT[g.x()] = a[I[g.x()]][I[g.x()]];
        }
        @kernel @grid(1)
        fn k_shared(g: grid<1>, OUT: write_store<i32, 1>, I: read_store<i32, 1>) {
            shared wg: array<i32, 4>;
            wg[I[g.x()]] = 1094795585;
            OUT[g.x()] = 1;
        }
        @kernel @grid(1)
        fn k_store(g: grid<1>, OUT: write_store<i32, 1>, S: rw_store<i32, 1>, I: read_store<i32, 1>) {
            OUT[g.x()] = S[I[g.x()]];
            S[I[g.x()]] = 9;
        }
    `, { file: 'index_bounds.bk' });

    const far = new Int32Array([400000000, -400000000, 2147483647, -2147483648]);
    const same = (got, want, what) => assert(got.join() === want.join(), `${what}: ${got.join()}, not ${want.join()}`);

    const out = new Int32Array(4);
    mod.kernel('k_one').run([4], out, far);
    same(out, [1094795585, 1094795585, 1094795585, 1094795585], 'an array of one');
    mod.kernel('k_nested').run([4], out, far);
    same(out, [12, 0, 12, 0], 'an array of arrays');
    const store = new Int32Array([1, 2, 3]);
    mod.kernel('k_store').run([4], out, store, far);
    same(out, [0, 0, 0, 0], 'a store read outside');
    same(store, [1, 2, 3], 'a store written outside');
    const chk = mod.kernel('k_shared').check([4], out, far, { gpu: false });
    assert(chk.ok, 'a shared array on the CPU: ' + JSON.stringify(chk));

    if (bro.kernel.gpu) {
        const idx = bro.kernel.createBuffer(far);
        const gpuOut = bro.kernel.createBuffer(16);
        const read = () => { const r = new Int32Array(4); gpuOut.read(r); return r; };
        mod.kernel('k_nested').dispatch([4], gpuOut, idx);
        same(read(), [12, 0, 12, 0], 'an array of arrays on the GPU');
        mod.kernel('k_shared').dispatch([4], gpuOut, idx);
        same(read(), [1, 1, 1, 1], 'a shared array on the GPU');

        const cv = document.createElement('canvas');
        cv.setAttribute('width', '32');
        cv.setAttribute('height', '32');
        document.body.appendChild(cv);
        flush();
        const sc = cv.getContext('scene');
        if (sc) {
            sc.setCamera({ fov: 50, near: 0.1, far: 100, position: [0, 0, 2], target: [0, 0, 0] });
            sc.setToneMap({ mode: 'linear', gamma: 1.0 });
            const quad = sc.createMesh({
                positions: new Float32Array([-2, -2, 0, 2, -2, 0, 2, 2, 0, -2, 2, 0]),
                normals: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]),
                indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
            });
            // Green where every element outside reads zero, red where one does not.
            quad.setShader({ module: `
                module hook;
                import mesh;
                @binding(4, 14) var vals: read_buffer<f32>;
                pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
                    var out = s;
                    let far = (v.pos.x * 0.0) as i32;
                    let outside = abs(vals[far - 1]) + abs(vals[far + 4]) + abs(vals[far + 1073741824]);
                    let inside = vals[far] + vals[far + 3];
                    out.base_color = vec3<f32>(0.0);
                    out.emissive = select(outside == 0.0 && inside == 5.0, vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 0.0, 0.0));
                    return out;
                }` });
            quad.setShaderBuffer('vals', bro.kernel.createBuffer(new Float32Array([1, 2, 3, 4])));
            const img = sc.captureFrame();
            const at = ((img.height >> 1) * img.width + (img.width >> 1)) * 4;
            const rgb = Array.from(img.data.slice(at, at + 3));
            assert(rgb[1] > 200 && rgb[0] < 50, 'a hook reads zero outside its buffer: ' + rgb.join());
        } else {
            missingGpuContext('scene');
        }
        document.body.removeChild(cv);
    }
    console.log('test_index_bounds passed');
}
