// A misspelled DiffTape option is an error that names it, never a fit or an op that quietly runs
// with the default in its place.

const T = bro.tensor;
T.init();
T.setDefaultDevice('cpu');
const tape = T.createTape();
const make = (rows, cols, v = 0.5) => {
    const t = T.createTensor(rows, cols);
    t.upload(new Float32Array(rows * cols).fill(v));
    return t;
};

function refuses(name, key, takes, fn) {
    let msg = 'did not throw';
    try { fn(); } catch (e) { msg = e instanceof TypeError ? e.message : `not a TypeError: ${e}`; }
    assert(msg.includes(`no option '${key}'`) && msg.includes(takes), `${name}: ${msg}`);
}

const x = tape.param(make(1, 16));
const w = make(1, 9), one = make(1, 1, 1);
refuses('adamStep', 'learningRate', 'lr, beta1', () => tape.adamStep({ learningRate: 0.1 }));
refuses('sgdStep', 'beta1', 'momentum', () => tape.sgdStep({ lr: 0.1, beta1: 0.9 }));
refuses('fitGrad', 'iterations', 'steps', () => tape.fitGrad(() => 0, { iterations: 3 }));
refuses('eye.fitGrad', 'iterations', 'steps', () => bro.eye.fitGrad(tape, () => 0, { iterations: 3 }));
refuses('conv2d', 'padding', 'pad, padH', () => tape.conv2d(x, w, null, { H: 4, W: 4, padding: 1 }));
refuses('l2Norm','epsilon', 'eps', () => tape.l2Norm(x, { epsilon: 1e-3 }));
refuses('pad2d', 'top', 'padTop', () => tape.pad2d(x, { H: 4, W: 4, top: 1 }));
refuses('stft', 'hop', 'hopLength', () => tape.stft(make(1, 512), make(1, 256), { nFft: 256, hop: 64 }));
refuses('perceptualLoss', 'ssim', 'ssimWeight', () => tape.perceptualLoss(make(16, 3), make(16, 3), { ssim: 1 }));
refuses('audioPerceptualLoss', 'bark', 'barkWeight', () => tape.audioPerceptualLoss(make(1024, 1), make(1024, 1), { bark: 1 }));
refuses('compile', 'fused', 'fuse', () => tape.compile(() => {}, { fused: false }));

refuses('maskedMseLoss', 'channel', 'maskChannel', () => tape.maskedMseLoss(make(4, 3), make(4, 3), make(4, 4), { channel: 3 }));

// fitGrad's optimizer is the one it steps with: from 1, one SGD step on x^2 at rate 0.1 lands on
// 1 - 0.1 * 2 = 0.8, and one of Adam's, whose first step is the rate itself, on 0.9.
const fitted = (opts) => {
    const t = T.createTape(), p = t.param(make(1, 1, 1));
    t.fitGrad((tp) => tp.mseLoss(p, make(1, 1, 0)), { steps: 1, lr: 0.1, minLr: 0.1, ...opts });
    return p.download()[0];
};
for (const [opts, want] of [[{ optimizer: 'sgd' }, 0.8], [{ optimizer: 'adam' }, 0.9], [{}, 0.9]]) {
    const got = fitted(opts);
    assert(Math.abs(got - want) < 1e-4, `fitGrad ${JSON.stringify(opts)}: ${got}, not ${want}`);
}
let other = 'did not throw';
try { fitted({ optimizer: 'lbfgs' }); } catch (e) { other = e.message; }
assert(other.includes("'lbfgs'"), `fitGrad with an optimizer there isn't: ${other}`);

// The names each takes go through, and so does no object at all.
tape.begin();
const y = tape.conv2d(x, w, null, { N: 1, C_in: 1, H: 4, W: 4, C_out: 1, kH: 3, kW: 3, stride: 1, pad: 1, dilation: 1, groups: 1 });
const loss = tape.mseLoss(y, make(1, 16, 0));
assert(loss > 0, `conv2d and mseLoss: ${loss}`);
tape.backward();
tape.adamStep({ lr: 1e-2, beta1: 0.9, beta2: 0.99, eps: 1e-8 });
tape.adamStep();
tape.adamStep(null);

console.log('[OK] test_diff_tape_option_names');
