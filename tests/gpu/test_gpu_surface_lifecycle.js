// Regression test for GPU surface and allocator lifecycle across repeated
// create / resize / destroy cycles without window composites in between:
//   - Canvas2D surfaces must recycle promptly via SkiaGpu::collect() inside
//     makeSurface()/finish() instead of accumulating unbounded retired VkImages.
//   - WebGL2 contexts must release all VulkanMemoryPool allocations on destroy.
//   - 3D <scene> contexts must keep VulkanMemoryPool allocations bounded across
//     repeated create / render / resize / destroy cycles.

function settleAllocs() {
    for (let i = 0; i < 3; i++) {
        __host.gc();
        advanceTime(16);
        flush();
    }
    const g = __host.memory().gpu;
    assert(g && typeof g.poolAllocations === 'number', 'GPU memory stats available');
    return g;
}

function waitPoolBounded(limit, label) {
    let last = 0;
    const ok = waitUntil(() => {
        __host.gc();
        advanceTime(16);
        flush();
        last = __host.memory().gpu.poolAllocations;
        return last <= limit;
    });
    assert(ok, `${label}: late=${last} limit=${limit}`);
}

const probeCv = document.createElement('canvas');
probeCv.setAttribute('width', '16');
probeCv.setAttribute('height', '16');
document.body.appendChild(probeCv);
flush();
const probeGl = probeCv.getContext('webgl2');
document.body.removeChild(probeCv);
flush();

if (!probeGl) {
    missingGpuContext('webgl2');
} else {
    // 1. Canvas2D: 24 cycles x 3 resizes = 72 surface creations without frameImage().
    // Before SkiaGpu::collect() in makeSurface()/finish(), poolAllocations grew
    // linearly by +1 per surface (72+ live retired allocations).
    let c2dEarly = null;
    for (let c = 0; c < 24; c++) {
        let cv = document.createElement('canvas');
        cv.setAttribute('width', '128');
        cv.setAttribute('height', '128');
        document.body.appendChild(cv);
        flush();
        let ctx = cv.getContext('2d');
        assert(ctx, '2d context created');
        for (const [w, h] of [[128, 128], [256, 128], [96, 160]]) {
            cv.setAttribute('width', String(w));
            cv.setAttribute('height', String(h));
            ctx.fillStyle = '#3366cc';
            ctx.fillRect(0, 0, w, h);
            advanceTime(16);
        }
        document.body.removeChild(cv);
        cv = null;
        ctx = null;
        flush();
        if (c === 5) c2dEarly = settleAllocs();
    }
    waitPoolBounded(c2dEarly.poolAllocations + 12,
                    `Canvas2D retired surfaces must not accumulate linearly (early=${c2dEarly.poolAllocations})`);

    // 2. WebGL2: 12 create / draw / resize / destroy cycles must stay bounded.
    let glEarly = null;
    for (let c = 0; c < 12; c++) {
        let cv = document.createElement('canvas');
        cv.setAttribute('width', '128');
        cv.setAttribute('height', '128');
        document.body.appendChild(cv);
        flush();
        let gl = cv.getContext('webgl2');
        assert(gl, 'webgl2 context created');
        const buf = gl.createBuffer();
        gl.bindBuffer(gl.ARRAY_BUFFER, buf);
        gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(4096), gl.STATIC_DRAW);
        const tex = gl.createTexture();
        gl.bindTexture(gl.TEXTURE_2D, tex);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 64, 64, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(64 * 64 * 4));
        for (const [w, h] of [[128, 128], [192, 96]]) {
            cv.setAttribute('width', String(w));
            cv.setAttribute('height', String(h));
            advanceTime(16);
            gl.clearColor(0.2, 0.4, 0.6, 1.0);
            gl.clear(gl.COLOR_BUFFER_BIT);
        }
        assert(gl.getError() === gl.NO_ERROR, 'webgl2 lifecycle no error');
        document.body.removeChild(cv);
        cv = null;
        gl = null;
        flush();
        if (c === 3) glEarly = settleAllocs();
    }
    waitPoolBounded(glEarly.poolAllocations + 4,
                    `WebGL2 pool allocations must stay bounded (early=${glEarly.poolAllocations})`);

    // 3. 3D <scene>: 8 create / render / resize / destroy cycles must stay bounded.
    let scEarly = null;
    for (let c = 0; c < 8; c++) {
        let cv = document.createElement('canvas');
        cv.setAttribute('width', '128');
        cv.setAttribute('height', '128');
        document.body.appendChild(cv);
        flush();
        let sc = cv.getContext('scene');
        assert(sc, 'scene context created');
        sc.setCamera({ fov: 60, near: 0.1, far: 50, position: [0, 2, 5], target: [0, 0, 0] });
        sc.createLight({ type: 'directional', direction: [-0.5, -1, -0.5], intensity: 2, castsShadow: true });
        sc.createMesh({ mesh: Mesh.box(1, 1, 1), color: [0.8, 0.3, 0.2, 1] });
        sc.setBloom({ threshold: 1, intensity: 0.5, radius: 1.5 });
        for (const [w, h] of [[128, 128], [160, 96]]) {
            cv.setAttribute('width', String(w));
            cv.setAttribute('height', String(h));
            advanceTime(16);
            const img = sc.captureFrame();
            assert(img && img.width > 0, 'scene captured');
        }
        document.body.removeChild(cv);
        cv = null;
        sc = null;
        flush();
        if (c === 2) scEarly = settleAllocs();
    }
    waitPoolBounded(scEarly.poolAllocations + 8,
                    `Scene pool allocations must stay bounded (early=${scEarly.poolAllocations})`);
}
