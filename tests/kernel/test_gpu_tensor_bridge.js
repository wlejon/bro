// Test GPU-resident bridge across bro.kernel, bro.tensor, 'kernel' canvas, and bro.scene.

const W = 16;
const H = 16;
const N = W * H;

// 1. KernelBuffer <-> GpuTensor round-trip via toTensor / copyToTensor / copyFromTensor
{
    const src = new Float32Array(N * 4);
    for (let i = 0; i < N; i++) {
        src[i * 4 + 0] = (i % W) / (W - 1);
        src[i * 4 + 1] = Math.floor(i / W) / (H - 1);
        src[i * 4 + 2] = 0.5;
        src[i * 4 + 3] = 1.0;
    }

    const kb = bro.kernel.createBuffer(src.byteLength, { residency: bro.kernel.gpu ? 'shared' : 'host' });
    kb.write(src);

    const t = bro.kernel.toTensor(kb, [N, 4], { dtype: 'f32', device: 'auto' });
    assert(t != null, 'toTensor should return a GpuTensor');
    const back = t.download();
    assert(back.length === N * 4, 'toTensor length matches');
    assert(Math.abs(back[0] - src[0]) < 1e-5 && Math.abs(back[back.length - 1] - 1.0) < 1e-5,
           'toTensor values match source KernelBuffer');

    // Modify in-place via copyToTensor and copyFromTensor
    src[0] = 0.25;
    src[1] = 0.75;
    kb.write(src);
    bro.kernel.copyToTensor(kb, t);
    const updated = t.download();
    assert(Math.abs(updated[0] - 0.25) < 1e-5 && Math.abs(updated[1] - 0.75) < 1e-5,
           'copyToTensor updates GpuTensor in place');

    const kb2 = bro.kernel.createBuffer(src.byteLength, { residency: bro.kernel.gpu ? 'shared' : 'host' });
    bro.kernel.copyFromTensor(t, kb2);
    const read2 = new Float32Array(N * 4);
    kb2.read(read2);
    assert(Math.abs(read2[0] - 0.25) < 1e-5 && Math.abs(read2[1] - 0.75) < 1e-5,
           'copyFromTensor copies GpuTensor into KernelBuffer');

    // Present GpuTensor directly to a 'kernel' canvas (auto rgba32f + rgba8)
    if (bro.kernel.gpu) {
        const cv = document.createElement('canvas');
        cv.width = W;
        cv.height = H;
        document.body.appendChild(cv);
        const kctx = cv.getContext('kernel');
        assert(kctx !== null, 'kernel canvas context available');
        kctx.present(t); // auto-detects rgba32f for FP32 [N, 4] tensor
        const u8buf = bro.kernel.createBuffer(N * 4);
        const u8t = bro.kernel.toTensor(u8buf, [N, 4], { dtype: 'u8', device: 'auto' });
        kctx.present(u8t); // auto-detects rgba8 for u8 [N, 4] tensor
        flush();
    }
}

// 2. SceneGraph captureToBuffer and captureTensor
{
    const scCanvas = document.createElement('canvas');
    scCanvas.width = 64;
    scCanvas.height = 64;
    scCanvas.style.width = '64px';
    scCanvas.style.height = '64px';
    document.body.appendChild(scCanvas);
    flush();

    const scene = scCanvas.getContext('scene');
    if (scene) {
        scene.setCamera({ position: [0, 0, 5], target: [0, 0, 0], fov: 45 });
        scene.createMesh({ mesh: 'box', color: [0.9, 0.3, 0.2], position: [0, 0, 0] });
        scene.createLight({ type: 'directional', direction: [-0.5, -1, -0.5], intensity: 2.0 });
        advanceTime(32);

        const capBuf = bro.kernel.createBuffer(64 * 64 * 4, { residency: bro.kernel.gpu ? 'shared' : 'host' });
        const info = scene.captureToBuffer(capBuf, 64, 64);
        assert(info && info.width === 64 && info.height === 64 && info.byteLength === 64 * 64 * 4,
               'captureToBuffer returns frame dimensions');
        const px = new Uint8Array(64 * 64 * 4);
        capBuf.read(px);
        let nonZero = 0;
        for (let i = 0; i < px.length; i += 4) {
            if (px[i] > 0 || px[i + 1] > 0 || px[i + 2] > 0) nonZero++;
        }
        assert(nonZero > 0, 'captureToBuffer copied non-empty rendered pixels');

        const capU8 = scene.captureTensor({ dtype: 'u8', width: 64, height: 64 });
        assert(capU8 && capU8.tensor && capU8.width === 64 && capU8.height === 64 && capU8.dtype === 'u8',
               'captureTensor u8 succeeds');

        const capF32 = scene.captureTensor({ dtype: 'f32', width: 64, height: 64 });
        assert(capF32 && capF32.tensor && capF32.width === 64 && capF32.height === 64 && capF32.dtype === 'f32',
               'captureTensor f32 succeeds');
        const fArr = capF32.tensor.download();
        assert(fArr.length === 64 * 64 * 4, 'captureTensor f32 length matches');
        assert(fArr[3] >= 0.0 && fArr[3] <= 1.0, 'captureTensor f32 values normalized to [0,1]');
    }
}

console.log('PASS: test_gpu_tensor_bridge');
