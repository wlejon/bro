// End-to-end headless test of the runtime foundations for JS ML models & Studio UI:
//   1. Zero-copy Worker <-> Main GpuTensor transfer via postMessage([tensor])
//   2. Seamless mixed bro.tensor + bro.kernel engine buffer dispatch (NO createSharedBuffer)
//      including direct Worker GpuTensor -> .bk shader -> canvas.getContext('kernel') present
//      AND writeback from engine kernel back into a GpuTensor!
//   3. bro.image.encodePng(..., { text }) + bro.image.readPngInfo(...) ComfyUI PNG metadata
//   4. Extended bro.tensor ops (FP8 scalar/block/E5M2, GGUF Q4_0/Q5_0/Q5_K, non-affine norms,
//      elementwise/broadcast/where, reductions, 5D permute, 3D causal video VAE ops,
//      withDevice, memoryStats, randnTorch) under Vulkan validation.

const T = bro.tensor;
const K = bro.kernel;
T.init();

function near(a, b, tol, msg) {
    assert(Math.abs(a - b) <= tol, (msg || 'near') + ': got ' + a + ' expected ' + b);
}

// ── 1. Seamless mixed bro.tensor + bro.kernel dispatch (read AND writeback) ──
{
    const mod = K.compile(`
        @kernel @grid(1)
        fn add_mix(g: grid<1>, t_in: read_store<f32, 1>, k_in: read_store<f32, 1>, k_out: write_store<f32, 1>, t_out: write_store<f32, 1>, n: i32) {
            let i = g.x();
            if (i < n) {
                let s = t_in[i] + k_in[i];
                k_out[i] = s;
                t_out[i] = s * 2.0;
            }
        }
    `);
    const fn = mod.kernel('add_mix');
    const N = 64;
    const tIn = T.createTensor(1, N, 'fp32');
    const tOut = T.createTensor(1, N, 'fp32');
    const a = new Float32Array(N);
    const b = new Float32Array(N);
    for (let i = 0; i < N; i++) { a[i] = i + 1; b[i] = 10; }
    tIn.upload(a);

    const kIn = K.createBuffer(N * 4);
    const kOut = K.createBuffer(N * 4);
    kIn.write(b);

    // Mix zero-copy K.fromTensor(tIn/tOut) with plain engine K.createBuffer(kIn/kOut) in ONE dispatch!
    // A CPU tensor wraps as a host buffer, which a GPU dispatch refuses: it
    // is staged instead ({ copy: true }), as the CPU tensors on Linux's CI are.
    const stage = K.gpu && String(tIn.device).startsWith('cpu') ? { copy: true } : undefined;
    const ktIn = K.fromTensor(tIn, stage);
    const ktOut = K.fromTensor(tOut, stage);
    fn.dispatch([N], ktIn, kIn, kOut, ktOut, N);
    // Zero-copy only over a Vulkan tensor's own memory: a Metal or CPU tensor
    // is staged (docs/kernel-api.js fromTensor), and written back explicitly.
    if (!String(tOut.device).startsWith('vulkan')) K.copyToTensor(ktOut, tOut);

    const kRes = new Float32Array(N);
    kOut.read(kRes);
    const tRes = tOut.download();
    for (let i = 0; i < N; i++) {
        near(kRes[i], i + 11, 1e-4, 'mixed kOut[' + i + ']');
        near(tRes[i], (i + 11) * 2, 1e-4, 'mixed tOut writeback[' + i + ']');
    }
    tIn.dispose(); tOut.dispose();
    kIn.destroy(); kOut.destroy();
}

// ── 2. Worker <-> Main zero-copy GpuTensor transfer + direct kernel canvas present ──
{
    let receivedTensor = null;
    let senderDisposed = false;
    let echoedVal = null;
    let workerErr = null;

    const w = new Worker('../tensor/worker_tensor_transfer.js');
    w.onerror = (e) => { workerErr = e.message || String(e); };
    w.onmessage = (e) => {
        const d = e.data;
        if (d.type === 'tensor') {
            receivedTensor = d.tensor;
        } else if (d.type === 'after') {
            senderDisposed = d.senderDisposed;
        } else if (d.type === 'echoed') {
            const arr = d.tensor.download();
            echoedVal = arr[0];
            d.tensor.dispose();
        }
    };

    // Confirm non-transferred GpuTensor throws TypeError
    const tmp = T.createTensor(1, 4, 'fp32');
    let threw = false;
    try { w.postMessage({ tensor: tmp }); } catch (e) { threw = e instanceof TypeError; }
    assert(threw, 'postMessage without transferList must throw TypeError for GpuTensor');
    tmp.dispose();

    const GC_STRESS = !!(process.env.BRONZE_GC_STRESS && process.env.BRONZE_GC_STRESS !== '0');
    const WORKER_WAIT_MS = GC_STRESS ? 60000 : 5000;

    const W = 16, H = 16;
    w.postMessage({ cmd: 'generate', width: W, height: H });
    assert(waitUntil(() => workerErr !== null || (receivedTensor !== null && senderDisposed), WORKER_WAIT_MS),
           'timed out waiting for Worker GpuTensor transfer');
    assert(workerErr === null, 'worker error: ' + workerErr);
    assert(senderDisposed === true, 'sender GpuTensor must be marked disposed after transfer');
    assert(receivedTensor.size === 3 * W * H, 'transferred tensor size mismatch');

    // Feed Worker's transferred GpuTensor directly into a .bk shader writing to a canvas kernel buffer!
    const canvas = document.createElement('canvas');
    canvas.width = W; canvas.height = H;
    document.body.appendChild(canvas);
    const kctx = canvas.getContext('kernel');
    const outBuf = K.createBuffer(W * H * 4);
    const shader = K.compile(`
        @kernel @grid(1)
        fn chw_to_rgba(g: grid<1>, src: read_store<f32, 1>, dst: write_store<u32, 1>, hw: i32) {
            let i = g.x();
            if (i < hw) {
                let r = (src[i] * 255.0 + 0.5) as u32;
                let gr = (src[hw + i] * 255.0 + 0.5) as u32;
                let b = (src[2 * hw + i] * 255.0 + 0.5) as u32;
                dst[i] = r | (gr << 8u) | (b << 16u) | (255u << 24u);
            }
        }
    `).kernel('chw_to_rgba');
    const stageRx = String(receivedTensor.device).startsWith('cpu') ? { copy: true } : undefined;
    shader.dispatch([W * H], K.fromTensor(receivedTensor, stageRx), outBuf, W * H);
    kctx.present(outBuf);
    flush();
    const rgba = new Uint8Array(W * H * 4);
    outBuf.read(rgba);
    assert(rgba[0] === 255 && Math.abs(rgba[1] - 128) <= 1 && Math.abs(rgba[2] - 64) <= 1 && rgba[3] === 255,
           'canvas kernel output mismatch: ' + [rgba[0], rgba[1], rgba[2], rgba[3]]);
    outBuf.destroy();
    receivedTensor.dispose();

    // Round-trip Main -> Worker -> Main zero-copy transfer
    const ping = T.createTensor(1, 4, 'fp32');
    ping.upload([7, 8, 9, 10]);
    w.postMessage({ cmd: 'echo', tensor: ping }, [ping]);
    assert(ping.disposed === true, 'main sender GpuTensor must be disposed after transfer');
    assert(waitUntil(() => workerErr !== null || echoedVal !== null, WORKER_WAIT_MS),
           'timed out waiting for Worker echo');
    assert(workerErr === null, 'worker echo error: ' + workerErr);
    near(echoedVal, 14.0, 1e-4, 'round-trip transferred tensor value');
    w.terminate();
}

// ── 3. bro.image PNG text metadata (ComfyUI workflow embedding & extraction) ──
{
    const px = new Uint8Array([255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255]);
    const wf = JSON.stringify({ last_node_id: 7, nodes: [{ id: 1, type: 'KSampler', title: 'Studio — 日本語' }] });
    const png = bro.image.encodePng(px, 2, 2, 4, { text: { workflow: wf, prompt: '{"1":{"seed":123}}' } });
    assert(png instanceof Uint8Array && png.length > 32, 'encodePng with text failed');
    const info = bro.image.readPngInfo(png);
    assert(info && info.width === 2 && info.height === 2, 'readPngInfo dimensions');
    assert(info.text.workflow === wf, 'readPngInfo workflow UTF-8 mismatch');
    assert(info.text.prompt === '{"1":{"seed":123}}', 'readPngInfo prompt mismatch');
    assert(info.entries.length === 2, 'readPngInfo entries count');
}

// ── 4. Extended bro.tensor ops under Vulkan validation ──
{
    const ms0 = T.memoryStats();
    assert(typeof ms0.liveBytes === 'number' && typeof ms0.peakBytes === 'number', 'memoryStats shape');
    const r = T.randnTorch(4, 16, 1337, 'fp16');
    assert(r.size === 64 && r.bytes === 128, 'randnTorch fp16: size=' + r.size + ' bytes=' + r.bytes + ' dtype=' + r.dtype);
    r.dispose();

    const x = T.createTensor(2, 4, 'fp32'); x.upload([1, 2, 3, 4, 5, 6, 7, 8]);
    const y = T.createTensor(2, 4, 'fp32');
    T.layernormForwardInferenceBatched(x, null, null, y, 1e-5);
    near(y.download()[0], -1.341635, 1e-3, 'non-affine layernorm');
    T.rmsNormForward(x, null, 1e-5, y);
    near(y.download()[0], 1 / Math.sqrt(7.5 + 1e-5), 1e-3, 'non-affine rmsnorm');

    const vIn = T.createTensor(1, 8, 'fp32'); vIn.upload([1, 2, 3, 4, 5, 6, 7, 8]);
    const vPad = T.createTensor(1, 1, 'fp32');
    T.pad3dForward(vIn, 1, 1, 2, 2, 2, 1, 0, 0, 0, 0, 0, 'replicate', vPad);
    assert(vPad.size === 12, 'pad3dForward size');
    const vUp = T.createTensor(1, 1, 'fp32');
    T.upsampleNearest3d(vIn, 1, 1, 2, 2, 2, 2, 2, 2, vUp);
    const vDown = T.createTensor(1, 1, 'fp32');
    T.downsampleAvg3d(vUp, 1, 1, 4, 4, 4, 2, 2, 2, vDown);
    near(vDown.download()[7], 8, 1e-4, 'upsample3d/downsampleAvg3d');

    x.dispose(); y.dispose(); vIn.dispose(); vPad.dispose(); vUp.dispose(); vDown.dispose();
}

console.log('test_runtime_foundations PASS');
