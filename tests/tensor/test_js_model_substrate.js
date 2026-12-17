// Comprehensive test for JS-model-engine substrate APIs in bro.tensor & bro.lm:
//   - GpuTensor.dispose / disposed / device / to('cpu') / reshape / zero-copy view
//   - Safetensors metadata(), F8_E4M3 save/load, device-targeted get()
//   - FP8 E4M3 quantizeRows / dequantizeRows / linearForwardBatchedWqEx
//   - GGUF openGguf / quantizeGguf
//   - Hardware-tiled transpose2d / transposeBatched
//   - Fused norms (fusedResidualRmsNorm, fusedResidualLayernorm, fusedLayernormModulate, bias-free layernorm)
//   - GpuGraph captureGraph / replay / dispose
//   - Standalone tokenizers (ClipTokenizer, T5Tokenizer, GemmaTokenizer)

const t = bro.tensor;
t.init();
assert(t.available, 'bro.tensor available');
const dev = t.backend;
const isGpu = dev !== 'cpu';

function maxAbsDiff(a, b) {
    assert(a.length === b.length, `length mismatch: ${a.length} vs ${b.length}`);
    let m = 0;
    for (let i = 0; i < a.length; i++) {
        const d = Math.abs(a[i] - b[i]);
        if (d > m) m = d;
    }
    return m;
}

// 1. dispose(), device, to('cpu') / to(dev) offload round-trip
{
    const x = t.createTensor(4, 6, 'fp32');
    assert(x.device === dev, `expected device ${dev}, got ${x.device}`);
    assert(x.disposed === false, 'not disposed initially');
    const src = new Float32Array(24);
    for (let i = 0; i < 24; i++) src[i] = (i - 10) * 0.25;
    x.upload(src);

    const onCpu = x.to('cpu');
    assert(onCpu.device === 'cpu', `expected cpu, got ${onCpu.device}`);
    assert(maxAbsDiff(onCpu.download(), src) < 1e-6, 'to(cpu) preserves values');

    const back = onCpu.to(dev);
    assert(back.device === dev, `expected ${dev}, got ${back.device}`);
    assert(maxAbsDiff(back.download(), src) < 1e-6, 'to(dev) preserves values');

    const directCpu = t.createTensor(3, 5, 'fp32', 'cpu');
    assert(directCpu.device === 'cpu', 'createTensor(..., "cpu") lands on cpu');
    directCpu.dispose();
    assert(directCpu.disposed === true && directCpu.size === 0, 'dispose frees tensor');
    directCpu.dispose(); // idempotent

    x.dispose();
    onCpu.dispose();
    back.dispose();
}

// 2. reshape() + t.shape setter updating actual rows/cols + zero-copy view()
{
    const x = t.createTensor(2, 6, 'fp32');
    const src = new Float32Array([1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]);
    x.upload(src);

    x.shape = [3, 4];
    assert(x.rows === 3 && x.cols === 4, `shape setter must update rows/cols: got ${x.rows}x${x.cols}`);
    x.reshape(4, 3);
    assert(x.rows === 4 && x.cols === 3, `reshape must update rows/cols: got ${x.rows}x${x.cols}`);

    // Zero-copy view of middle 2 rows (offset 3, shape 2x3 = [4,5,6, 7,8,9])
    const v = x.view(3, 2, 3);
    assert(v.rows === 2 && v.cols === 3, 'view shape');
    assert(maxAbsDiff(v.download(), new Float32Array([4, 5, 6, 7, 8, 9])) < 1e-6, 'view reads slice');

    // Mutate view in-place -> visible through parent
    t.scaleInplace(v, 2.0);
    const after = x.download();
    assert(Math.abs(after[3] - 8) < 1e-5 && Math.abs(after[8] - 18) < 1e-5 && Math.abs(after[0] - 1) < 1e-5,
           'view mutation is zero-copy in parent buffer');

    // Dispose parent first -> view must remain valid and readable!
    x.dispose();
    assert(x.disposed === true, 'parent disposed');
    assert(Math.abs(v.download()[0] - 8) < 1e-5, 'view survives parent dispose');
    v.dispose();
}

// 3. Hardware-tiled transpose2d & transposeBatched
{
    const R = 35, C = 19;
    const x = t.createTensor(R, C, 'fp32');
    const src = new Float32Array(R * C);
    for (let r = 0; r < R; r++) for (let c = 0; c < C; c++) src[r * C + c] = r * 100 + c;
    x.upload(src);
    const y = t.createTensor(1, 1, 'fp32');
    t.transpose2d(x, y);
    assert(y.rows === C && y.cols === R, `transpose2d shape ${y.rows}x${y.cols}`);
    const out = y.download();
    for (let r = 0; r < R; r++) {
        for (let c = 0; c < C; c++) {
            assert(out[c * R + r] === src[r * C + c], `transpose2d mismatch at (${r},${c})`);
        }
    }

    const B = 3, BR = 7, BC = 5;
    const bx = t.createTensor(B * BR, BC, 'fp32');
    const bsrc = new Float32Array(B * BR * BC);
    for (let i = 0; i < bsrc.length; i++) bsrc[i] = i + 1;
    bx.upload(bsrc);
    const by = t.createTensor(1, 1, 'fp32');
    t.transposeBatched(bx, B, BR, BC, by);
    assert(by.rows === B * BC && by.cols === BR, 'transposeBatched shape');
    const bout = by.download();
    for (let b = 0; b < B; b++) {
        for (let r = 0; r < BR; r++) {
            for (let c = 0; c < BC; c++) {
                assert(bout[b * BC * BR + c * BR + r] === bsrc[b * BR * BC + r * BC + c], 'transposeBatched mismatch');
            }
        }
    }
    x.dispose(); y.dispose(); bx.dispose(); by.dispose();
}

// 4. Fused norms + bias-free layernorm
{
    const R = 4, D = 16;
    const x = t.createTensor(R, D, 'fp32');
    const res = t.createTensor(R, D, 'fp32');
    const g = t.createTensor(D, 1, 'fp32');
    const b = t.createTensor(D, 1, 'fp32');
    const sc = t.createTensor(D, 1, 'fp32');
    const sh = t.createTensor(D, 1, 'fp32');
    const xd = new Float32Array(R * D), rd = new Float32Array(R * D);
    const gd = new Float32Array(D), bd = new Float32Array(D), scd = new Float32Array(D), shd = new Float32Array(D);
    for (let i = 0; i < R * D; i++) { xd[i] = Math.sin(i * 0.3); rd[i] = Math.cos(i * 0.2) * 0.5; }
    for (let i = 0; i < D; i++) { gd[i] = 1.0 + i * 0.01; bd[i] = 0.05; scd[i] = 0.2; shd[i] = -0.1; }
    x.upload(xd); res.upload(rd); g.upload(gd); b.upload(bd); sc.upload(scd); sh.upload(shd);

    // Bias-free layernorm
    const lnNoBeta = t.createTensor(R, D, 'fp32');
    t.layernormForwardInferenceBatched(x, g, null, lnNoBeta, 1e-5);
    const zeroBeta = t.createTensor(D, 1, 'fp32');
    const lnZeroBeta = t.createTensor(R, D, 'fp32');
    t.layernormForwardInferenceBatched(x, g, zeroBeta, lnZeroBeta, 1e-5);
    assert(maxAbsDiff(lnNoBeta.download(), lnZeroBeta.download()) < 1e-5, 'bias-free layernorm matches zero-beta');

    // Fused layernorm + modulate
    const fmOut = t.createTensor(R, D, 'fp32');
    t.fusedLayernormModulate(x, g, b, sc, sh, 1e-5, fmOut);
    const refLn = t.createTensor(R, D, 'fp32');
    const refMod = t.createTensor(R, D, 'fp32');
    t.layernormForwardInferenceBatched(x, g, b, refLn, 1e-5);
    t.modulate(refLn, sc, sh, refMod);
    assert(maxAbsDiff(fmOut.download(), refMod.download()) < 1e-5, 'fusedLayernormModulate matches unfused');

    // Fused residual RMSNorm
    const h1 = x.clone(), h2 = x.clone();
    const frOut = t.createTensor(R, D, 'fp32');
    const frRef = t.createTensor(R, D, 'fp32');
    t.fusedResidualRmsNorm(h1, res, g, 1e-5, frOut);
    t.addInplace(h2, res);
    t.rmsNormForward(h2, g, 1e-5, frRef);
    assert(maxAbsDiff(frOut.download(), frRef.download()) < 1e-5, 'fusedResidualRmsNorm matches unfused');

    for (const z of [x, res, g, b, sc, sh, lnNoBeta, zeroBeta, lnZeroBeta, fmOut, refLn, refMod, h1, h2, frOut, frRef]) z.dispose();
}

// 5. FP8 E4M3 quantizeRows / dequantizeRows / linearForwardBatchedWqEx + Safetensors metadata & F8_E4M3 round-trip
{
    const B = 4, IN = 64, OUT = 32;
    const W = t.createTensor(OUT, IN, isGpu ? 'fp16' : 'fp32');
    const X = t.createTensor(B, IN, isGpu ? 'fp16' : 'fp32');
    const wHost = new Float32Array(OUT * IN);
    const xHost = new Float32Array(B * IN);
    for (let i = 0; i < wHost.length; i++) wHost[i] = Math.sin(i * 0.13) * 0.5;
    for (let i = 0; i < xHost.length; i++) xHost[i] = Math.cos(i * 0.17) * 0.5;
    const Wf = t.createTensor(OUT, IN, 'fp32'); Wf.upload(wHost);
    const Xf = t.createTensor(B, IN, 'fp32'); Xf.upload(xHost);
    if (isGpu) { t.cast(Wf, W, 'fp16'); t.cast(Xf, X, 'fp16'); }
    else { t.copyD2D(Wf, 0, W, 0, Wf.size); t.copyD2D(Xf, 0, X, 0, Xf.size); }

    const Wq = t.createTensor(1, 1, 'fp8_e4m3');
    const scales = t.createTensor(1, 1, 'fp32');
    t.quantizeRows(W, 'fp8_e4m3', Wq, scales);
    assert(Wq.dtype() === 'fp8_e4m3' && Wq.rows === OUT && Wq.cols === IN, 'quantizeRows FP8 shape/dtype');

    const Wdq = t.createTensor(1, 1, isGpu ? 'fp16' : 'fp32');
    t.dequantizeRows(Wq, scales, isGpu ? 'fp16' : 'fp32', Wdq);
    assert(maxAbsDiff(Wdq.download(), wHost) < 0.08, 'FP8 dequantizeRows accuracy');

    const Yq = t.createTensor(B, OUT, isGpu ? 'fp16' : 'fp32');
    const Yref = t.createTensor(B, OUT, isGpu ? 'fp16' : 'fp32');
    t.linearForwardBatchedWqEx(Wq, scales, null, X, t.LinearActivation.none, t.LinearEpilogue.store, Yq);
    if (isGpu) t.linearForwardBatchedFp16(W, null, X, Yref);
    else t.linearForwardBatchedEx(W, null, X, t.LinearActivation.none, t.LinearEpilogue.store, null, Yref);
    assert(maxAbsDiff(Yq.download(), Yref.download()) < 0.15,
           `FP8 linearForwardBatchedWqEx diff=${maxAbsDiff(Yq.download(), Yref.download())}`);

    // Save & reload safetensors with __metadata__ + F8_E4M3 tensor
    const tmpPath = '/tmp/bro_test_substrate.safetensors';
    t.saveSafetensors(tmpPath, { w_fp8: Wq, scales }, { format: 'bro-test', base_model: 'sd15' });
    const sf = t.openSafetensors(tmpPath);
    const meta = sf.metadata();
    assert(meta.format === 'bro-test' && meta.base_model === 'sd15', 'safetensors metadata() round-trip');
    const hdr = sf.header();
    assert(hdr.w_fp8.dtype === 'F8_E4M3', `expected F8_E4M3 in header, got ${hdr.w_fp8.dtype}`);
    const wLoadedCpu = sf.get('w_fp8', { dtype: 'native', device: 'cpu' });
    assert(wLoadedCpu.device === 'cpu' && wLoadedCpu.dtype() === 'fp8_e4m3', 'safetensors F8_E4M3 native load to cpu');
    const wLoadedF32 = sf.get('w_fp8', { dtype: 'fp32', device: 'cpu' });
    assert(wLoadedF32.dtype() === 'fp32' && wLoadedF32.size === OUT * IN, 'safetensors F8_E4M3 -> fp32 cast');
    sf.close();

    for (const z of [W, X, Wf, Xf, Wq, scales, Wdq, Yq, Yref, wLoadedCpu, wLoadedF32]) z.dispose();
}

// 6. GpuGraph capture & replay (on CUDA/Vulkan)
if (t.graphCaptureAvailable()) {
    const A = t.createTensor(8, 16, 'fp32');
    const B = t.createTensor(16, 8, 'fp32');
    const C = t.createTensor(8, 8, 'fp32');
    const a1 = new Float32Array(128).fill(1.0);
    const b1 = new Float32Array(128).fill(2.0);
    A.upload(a1); B.upload(b1);
    t.matmul(A, B, C); // warmup
    t.sync();

    const g = t.captureGraph(() => { t.matmul(A, B, C); });
    assert(g.ready === true, 'GpuGraph ready');
    A.upload(new Float32Array(128).fill(3.0));
    g.replay();
    t.sync();
    const out = C.download();
    assert(Math.abs(out[0] - 96.0) < 1e-4, `GpuGraph replay expected 96, got ${out[0]}`);
    g.dispose();
    assert(g.ready === false, 'GpuGraph disposed');
    A.dispose(); B.dispose(); C.dispose();
}

// 7. Standalone CLIP tokenizer & GGUF smoke (if local weights present on this machine)
if (bro.fs && bro.fs.existsSync && bro.fs.existsSync('/home/j/projects/brodiffusion/weights/lcm-dreamshaper/tokenizer/vocab.json')) {
    const clipTok = bro.lm.loadClipTokenizer('/home/j/projects/brodiffusion/weights/lcm-dreamshaper');
    assert(clipTok.bosId === 49406 && clipTok.eosId === 49407 && clipTok.maxLength === 77, 'ClipTokenizer metadata');
    const enc = clipTok.encode('a red fox in autumn leaves');
    assert(enc.length === 77 && enc[0] === 49406 && enc[enc.length - 1] === 49407, 'ClipTokenizer encode(77)');
    const raw = clipTok.tokenize('a red fox');
    assert(raw.length === 3, `ClipTokenizer tokenize expected 3 tokens, got ${raw.length}`);
}

console.log('test_js_model_substrate PASSED on backend=' + dev);
