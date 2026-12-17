// Worker script for test_runtime_foundations.js:
// Creates a GPU tensor in a Worker realm, fills it via bro.tensor ops,
// and transfers ownership to the main realm with zero GPU copy via postMessage.
self.onmessage = function(e) {
    const T = bro.tensor;
    T.init();
    const msg = e.data;
    if (msg.cmd === 'generate') {
        const w = msg.width, h = msg.height;
        const t = T.createTensor(1, 3 * w * h, 'fp32');
        const arr = new Float32Array(3 * w * h);
        // Fill RGB gradient: R=1, G=0.5, B=0.25 (planar CHW)
        const hw = w * h;
        for (let i = 0; i < hw; i++) {
            arr[i] = 1.0;
            arr[hw + i] = 0.5;
            arr[2 * hw + i] = 0.25;
        }
        t.upload(arr);
        const dev = t.device;
        // Zero-copy transfer to main realm
        self.postMessage({ type: 'tensor', width: w, height: h, device: dev, tensor: t }, [t]);
        self.postMessage({ type: 'after', senderDisposed: t.disposed });
    } else if (msg.cmd === 'echo') {
        // Receive a GpuTensor from main, double it on GPU, transfer back
        const t = msg.tensor;
        T.scaleInplace(t, 2.0);
        self.postMessage({ type: 'echoed', tensor: t }, [t]);
    }
};
