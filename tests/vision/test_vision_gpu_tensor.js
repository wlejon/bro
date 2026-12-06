// End-to-end GPU-resident GpuTensor preprocessing in bro.vision:
//   - Captures non-square (96x64) 'u8' and 'f32' GPU tensors and a square
//     (64x64) 'u8' GPU tensor from a 3D bro.scene canvas via captureTensor().
//   - Feeds them into bro.vision models synchronously and asynchronously
//     (dropping local JS references immediately before pumping frames to prove
//     VisionJob::inputRef GC rooting + syncVisionInputForWorker).
//   - Verifies sync and async depth maps agree and produce finite values and
//     valid ImageBitmaps.
//   - If DINOv3 weights are present, also verifies ImageBitmap forwarding and
//     GPU tensor encoding on Dinov3.

const fs = require('node:fs');
const DIR = process.env.VISION_WEIGHTS_DIR || '../brovisionml/weights';

function pump(pred, timeoutMs, what) {
    const t0 = Date.now();
    while (Date.now() - t0 < timeoutMs) {
        advanceTime(16);
        if (pred()) return true;
        wallSleep(2);
    }
    assert(false, what + ' did not complete within ' + timeoutMs + 'ms');
    return false;
}

if (!bro.vision || bro.vision.available === false) {
    skipTest('bro.vision is compiled out');
} else if (!bro.gpu || !bro.gpu.available) {
    skipTest('no GPU backend');
} else if (!fs.existsSync(DIR + '/Depth-Anything-V2-Small/model.safetensors')) {
    skipTest('no vision weights at ' + DIR);
} else {
    const W = 96, H = 64;
    const scCanvas = document.createElement('canvas');
    scCanvas.width = W;
    scCanvas.height = H;
    scCanvas.style.width = W + 'px';
    scCanvas.style.height = H + 'px';
    document.body.appendChild(scCanvas);
    flush();

    const scene = scCanvas.getContext('scene');
    if (!scene) {
        skipTest('no scene context available');
    } else {
        scene.setCamera({ position: [0, 0, 4], target: [0, 0, 0], fov: 45 });
        scene.createMesh({ mesh: 'box', color: [0.85, 0.35, 0.2], position: [0, 0, 0] });
        scene.createLight({ type: 'directional', direction: [-0.5, -1, -0.5], intensity: 2.0 });
        advanceTime(32);

        const capU8 = scene.captureTensor({ dtype: 'u8', width: W, height: H });
        const capF32 = scene.captureTensor({ dtype: 'f32', width: W, height: H });
        const capSq = scene.captureTensor({ dtype: 'u8', width: 64, height: 64 });
        assert(capU8 && capU8.tensor && capU8.width === W && capU8.height === H, 'captureTensor u8 96x64');
        assert(capF32 && capF32.tensor && capF32.width === W && capF32.height === H, 'captureTensor f32 96x64');
        assert(capSq && capSq.tensor && capSq.width === 64 && capSq.height === 64, 'captureTensor u8 64x64');

        const depth = bro.vision.loadDepth(DIR + '/Depth-Anything-V2-Small');
        assert(depth && depth.device !== 'CPU', 'DepthEstimator loaded on GPU: ' + (depth && depth.device));

        // 1. Synchronous non-square u8 and f32 GPU tensors + direct square GPU tensor
        const rU8 = depth.estimate({ tensor: capU8.tensor, width: W, height: H });
        assert(rU8 && rU8.width === W && rU8.height === H && rU8.depth.length === W * H,
               'sync depth u8 96x64 shape');
        assert(rU8.image instanceof ImageBitmap && rU8.image.width === W && rU8.image.height === H,
               'sync depth u8 ImageBitmap');

        const rF32 = depth.estimate({ tensor: capF32.tensor, width: W, height: H });
        assert(rF32 && rF32.width === W && rF32.height === H && rF32.depth.length === W * H,
               'sync depth f32 96x64 shape');
        assert(rF32.image instanceof ImageBitmap && rF32.image.width === W && rF32.image.height === H,
               'sync depth f32 ImageBitmap');

        const rSq = depth.estimate(capSq.tensor);
        assert(rSq && rSq.width === 64 && rSq.height === 64 && rSq.depth.length === 64 * 64,
               'sync depth direct square GpuTensor');

        for (let i = 0; i < rU8.depth.length; i++) {
            if (!Number.isFinite(rU8.depth[i]) || !Number.isFinite(rF32.depth[i])) {
                assert(false, 'non-finite depth at index ' + i);
                break;
            }
        }

        // 2. Async onDone with dropped local JS tensor reference (tests VisionJob::inputRef rooting)
        let asyncRes = null, asyncInfo = null;
        (() => {
            let ephemeral = scene.captureTensor({ dtype: 'f32', width: W, height: H });
            depth.estimate({ tensor: ephemeral.tensor, width: W, height: H }, {
                onDone(res, info) {
                    asyncRes = res;
                    asyncInfo = info;
                },
            });
            ephemeral = null;
        })();
        // Trigger allocations while worker runs to exercise GC rooting
        for (let i = 0; i < 64; i++) { new Array(256).fill(i); }

        pump(() => asyncInfo !== null, 120000, 'async GPU tensor depth.estimate');
        assert(!asyncInfo.error && !asyncInfo.cancelled,
               'async depth succeeded: ' + JSON.stringify(asyncInfo));
        assert(asyncRes && asyncRes.width === W && asyncRes.height === H &&
               asyncRes.depth.length === W * H, 'async depth shape matches');
        assert(asyncRes.image instanceof ImageBitmap, 'async depth returns ImageBitmap');

        // Verify sync and async f32 depth maps match closely
        let maxDiff = 0;
        for (let i = 0; i < asyncRes.depth.length; i++) {
            const d = Math.abs(asyncRes.depth[i] - rF32.depth[i]);
            if (d > maxDiff) maxDiff = d;
        }
        assert(maxDiff < 1e-3, 'sync and async GPU tensor depth match (maxDiff=' + maxDiff + ')');

        // 2b. Full zero-copy GPU closed loop:
        //     scene.captureTensor() -> depth.estimate({ output: 'tensor' }) (sync + async)
        //     -> bro.kernel.dispatchTensors() consuming output GpuTensor directly on GPU
        const tSync = depth.estimate({ tensor: capF32.tensor, width: W, height: H }, { output: 'tensor' });
        assert(tSync && tSync.width === W && tSync.height === H, 'sync output:tensor dims');
        assert(tSync.depth === undefined && tSync.image === undefined && tSync.gray === undefined,
               'sync output:tensor performs zero host array/bitmap creation');
        assert(tSync.tensor && tSync.tensor.rows === H && tSync.tensor.cols === W,
               'sync output:tensor GpuTensor shape: ' + (tSync.tensor && tSync.tensor.rows + 'x' + tSync.tensor.cols));

        const tBoth = depth.estimate({ tensor: capF32.tensor, width: W, height: H }, { output: 'both' });
        assert(tBoth && tBoth.depth instanceof Float32Array && tBoth.depth.length === W * H &&
               tBoth.image instanceof ImageBitmap && tBoth.tensor &&
               tBoth.tensor.rows === H && tBoth.tensor.cols === W,
               'sync output:both returns depth, image, and GpuTensor');

        let tAsyncRes = null, tAsyncInfo = null;
        depth.estimate({ tensor: capF32.tensor, width: W, height: H }, {
            output: 'tensor',
            onDone(res, info) {
                tAsyncRes = res;
                tAsyncInfo = info;
            },
        });
        pump(() => tAsyncInfo !== null, 120000, 'async output:tensor depth.estimate');
        assert(!tAsyncInfo.error && !tAsyncInfo.cancelled,
               'async output:tensor succeeded: ' + JSON.stringify(tAsyncInfo));
        assert(tAsyncRes && tAsyncRes.tensor && tAsyncRes.depth === undefined && tAsyncRes.image === undefined &&
               tAsyncRes.tensor.rows === H && tAsyncRes.tensor.cols === W,
               'async output:tensor returned GpuTensor without host readback');

        // Dispatch a 2D Brass compute kernel directly over the async worker's GPU depth tensor
        const closedLoopMod = bro.kernel.compile(`
            @kernel @grid(2)
            fn k_scale_depth(g: grid<2>, out: rw_store<f32, 2>, inp: store<f32, 2>, scale: f32, bias: f32) {
                let x = g.x();
                let y = g.y();
                out[x, y] = inp[x, y] * scale + bias;
            }
        `, { file: 'vision_depth_closed_loop.bk' });
        const outGpu = bro.tensor.createTensor(H, W);
        bro.kernel.dispatchTensors(closedLoopMod.kernel('k_scale_depth'), [W, H], outGpu, tAsyncRes.tensor, 2.0, 0.25);
        const outHost = outGpu.download();
        let closedMaxDiff = 0;
        for (let i = 0; i < rF32.depth.length; i++) {
            const want = rF32.depth[i] * 2.0 + 0.25;
            const d = Math.abs(outHost[i] - want);
            if (d > closedMaxDiff) closedMaxDiff = d;
        }
        assert(closedMaxDiff < 1e-3, 'zero-copy GPU closed loop matches host depth (maxDiff=' + closedMaxDiff + ')');

        if (depth.dispose) depth.dispose();

        // 3. Optional DINOv3 check: ImageBitmap forwarding + GPU tensor input & output:'tensor'
        const dinoPath = DIR + '/dinov3/model.safetensors';
        if (fs.existsSync(dinoPath)) {
            const dino = bro.vision.loadDinov3(dinoPath);
            const eTensor = dino.encode({ tensor: capF32.tensor, width: W, height: H });
            assert(eTensor && eTensor.features instanceof Float32Array && eTensor.features.length > 0 &&
                   eTensor.tokens > 0 && eTensor.dim > 0,
                   'dinov3 GPU tensor encode returned features');
            const eGpu = dino.encode({ tensor: capF32.tensor, width: W, height: H }, { output: 'tensor' });
            assert(eGpu && eGpu.features === undefined && eGpu.tensor &&
                   eGpu.tensor.rows === eGpu.tokens && eGpu.tensor.cols === eGpu.dim,
                   'dinov3 output:tensor returned GpuTensor directly');
            const eBmp = dino.encode(rF32.image);
            assert(eBmp && eBmp.features instanceof Float32Array &&
                   eBmp.features.length === eTensor.features.length,
                   'dinov3 ImageBitmap encode returned matching features length');
            for (let i = 0; i < Math.min(256, eTensor.features.length); i++) {
                assert(Number.isFinite(eTensor.features[i]) && Number.isFinite(eBmp.features[i]),
                       'dinov3 features finite at ' + i);
            }
            if (dino.dispose) dino.dispose();
        }
    }
}

console.log('PASS: test_vision_gpu_tensor');
