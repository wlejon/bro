// test_kernel_vjp.js — Verify reverse-mode buffer & @knob VJP (`mod.vjp`) from JS
// across both CPU TypedArrays and GPU KernelBuffers (Mode A grid-to-scalar loss
// and Mode B -> Mode A chained multi-dispatch GPU PDE trajectory backprop).

const mod = bro.kernel.compile(`
    @knob const DIFF: f32 = 0.16;
    @knob const DECAY: f32 = 0.05;

    @kernel @grid(1)
    pub fn step_pde(g: grid<1>, u_in: read_store<f32, 1>, n: i32, u_out: write_store<f32, 1>) {
        let i: i32 = g.x();
        if (i >= n) { return; }
        let il: i32 = i > 0 ? i - 1 : 0;
        let ir: i32 = i + 1 < n ? i + 1 : n - 1;
        let uc: f32 = u_in[i];
        let lap: f32 = u_in[il] - 2.0 * uc + u_in[ir];
        u_out[i] = uc + DIFF * lap - DECAY * sin(uc);
    }

    pub fn mse_loss(g: grid<1>, u: read_store<f32, 1>, target: read_store<f32, 1>) -> f32 {
        let i: i32 = g.x();
        let d: f32 = u[i] - target[i];
        return 0.5 * d * d;
    }

    @kernel @grid(1)
    pub fn sum_mse(g: grid<1>, u: read_store<f32, 1>, target: read_store<f32, 1>, out_l: rw_store<f32, 1>) {
        out_l.atomic_add(0, mse_loss(g, u, target));
    }
`, { file: 'test_kernel_vjp.bk', runtimeKnobs: true });

const kStep = mod.kernel('step_pde');
const kSum = mod.kernel('sum_mse');
const kVjpStep = mod.vjp('step_pde', { stores: ['u_in'], knobs: ['DIFF', 'DECAY'], gridDim: 1 });
const kVjpLoss = mod.vjp('mse_loss', { stores: ['u'], gridDim: 1 });

const N = 16;
const u0 = new Float32Array(N);
const target = new Float32Array(N);
for (let i = 0; i < N; i++) {
    u0[i] = 0.45 + 0.35 * Math.sin(i * 0.5);
    target[i] = 0.25 + 0.20 * Math.cos(i * 0.4);
}

const diff0 = 0.21, decay0 = 0.09;

function rolloutCpu(initU, diffK, decayK) {
    kStep.setKnobs({ DIFF: diffK, DECAY: decayK });
    const u1 = new Float32Array(N);
    const u2 = new Float32Array(N);
    const outL = new Float32Array(1);
    kStep.run(N, initU, N, u1);
    kStep.run(N, u1, N, u2);
    kSum.run(N, u2, target, outL);
    return outL[0];
}

// 1. CPU VJP chained backprop
kStep.setKnobs({ DIFF: diff0, DECAY: decay0 });
kVjpStep.setKnobs({ DIFF: diff0, DECAY: decay0 });
const u1Cpu = new Float32Array(N), u2Cpu = new Float32Array(N);
kStep.run(N, u0, N, u1Cpu);
kStep.run(N, u1Cpu, N, u2Cpu);

const du2Cpu = new Float32Array(N), du1Cpu = new Float32Array(N), du0Cpu = new Float32Array(N);
const dkCpu = new Float32Array(2);
kVjpLoss.run(N, u2Cpu, target, 1.0, du2Cpu);
kVjpStep.run(N, u1Cpu, N, du2Cpu, du1Cpu, dkCpu);
kVjpStep.run(N, u0, N, du1Cpu, du0Cpu, dkCpu);

const eps = 1e-3;
let maxUErr = 0;
for (let i = 0; i < N; i++) {
    const up = new Float32Array(u0), um = new Float32Array(u0);
    up[i] += eps; um[i] -= eps;
    const fd = (rolloutCpu(up, diff0, decay0) - rolloutCpu(um, diff0, decay0)) / (2 * eps);
    maxUErr = Math.max(maxUErr, Math.abs(du0Cpu[i] - fd));
}
const fdDiff = (rolloutCpu(u0, diff0 + eps, decay0) - rolloutCpu(u0, diff0 - eps, decay0)) / (2 * eps);
const fdDecay = (rolloutCpu(u0, diff0, decay0 + eps) - rolloutCpu(u0, diff0, decay0 - eps)) / (2 * eps);
const maxKErr = Math.max(Math.abs(dkCpu[0] - fdDiff), Math.abs(dkCpu[1] - fdDecay));
console.log('CPU VJP chained errors:', JSON.stringify({ maxUErr, maxKErr }));
assert(maxUErr < 1e-3, `CPU VJP store grad error ${maxUErr} < 1e-3`);
assert(maxKErr < 1e-3, `CPU VJP knob grad error ${maxKErr} < 1e-3`);

// 2. GPU KernelBuffer chained VJP parity (when GPU is available)
if (bro.kernel.gpuAvailable) {
    const bU0 = bro.kernel.createBuffer(N * 4);
    const bU1 = bro.kernel.createBuffer(N * 4);
    const bU2 = bro.kernel.createBuffer(N * 4);
    const bTgt = bro.kernel.createBuffer(N * 4);
    const bDU2 = bro.kernel.createBuffer(N * 4);
    const bDU1 = bro.kernel.createBuffer(N * 4);
    const bDU0 = bro.kernel.createBuffer(N * 4);
    const bDK = bro.kernel.createBuffer(8);

    const zeroN = new Float32Array(N);
    const zero2 = new Float32Array(2);
    bU0.write(u0);
    bTgt.write(target);
    bDU2.write(zeroN);
    bDU1.write(zeroN);
    bDU0.write(zeroN);
    bDK.write(zero2);

    kStep.setKnobs({ DIFF: diff0, DECAY: decay0 });
    kVjpStep.setKnobs({ DIFF: diff0, DECAY: decay0 });
    kStep.dispatch(N, bU0, N, bU1);
    kStep.dispatch(N, bU1, N, bU2);
    kVjpLoss.dispatch(N, bU2, bTgt, 1.0, bDU2);
    kVjpStep.dispatch(N, bU1, N, bDU2, bDU1, bDK);
    kVjpStep.dispatch(N, bU0, N, bDU1, bDU0, bDK);

    const du0Gpu = bDU0.read(new Float32Array(N));
    const dkGpu = bDK.read(new Float32Array(2));
    let gpuDiff = Math.max(Math.abs(dkGpu[0] - dkCpu[0]), Math.abs(dkGpu[1] - dkCpu[1]));
    for (let i = 0; i < N; i++) gpuDiff = Math.max(gpuDiff, Math.abs(du0Gpu[i] - du0Cpu[i]));
    console.log('GPU VJP parity diff:', gpuDiff);
    assert(gpuDiff < 1e-4, `GPU VJP parity diff ${gpuDiff} < 1e-4`);

    bU0.destroy(); bU1.destroy(); bU2.destroy(); bTgt.destroy();
    bDU2.destroy(); bDU1.destroy(); bDU0.destroy(); bDK.destroy();
}

console.log('PASS: test_kernel_vjp');
