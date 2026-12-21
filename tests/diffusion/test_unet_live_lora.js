// End-to-end Vulkan GPU test for brodiffusion::unet::UNet live LoRA attachment,
// on-device noise-prediction fine-tuning, diffusers/PEFT .safetensors save/load,
// detach (bit-exact base restoration), and in-place merge.

assert(bro.diffusion && bro.diffusion.available === true, 'bro.diffusion must be available');
const T = bro.tensor;
T.init();

const H = 8, W = 8, C = 4, Lctx = 4, Dctx = 16;
const unet = bro.diffusion.createSyntheticUNet({
    inChannels: C,
    outChannels: C,
    blockOutChannels: [16, 32],
    layersPerBlock: 1,
    normNumGroups: 4,
    crossAttentionDim: Dctx,
    attentionHeadDim: 8,
    timeEmbedMult: 2,
    seed: 2026,
});

function seededT(rows, cols, seed, amp = 0.6) {
    let s = seed >>> 0;
    const arr = new Float32Array(rows * cols);
    for (let i = 0; i < arr.length; ++i) {
        s = (Math.imul(s, 1664525) + 1013904223) >>> 0;
        arr[i] = ((s / 4294967296) * 2 - 1) * amp;
    }
    const t = T.createTensor(rows, cols);
    t.upload(arr);
    return t;
}

function maxAbsDiff(a, b) {
    let m = 0;
    for (let i = 0; i < a.length; ++i) m = Math.max(m, Math.abs(a[i] - b[i]));
    return m;
}

const sample = seededT(1, C * H * W, 11, 0.6);
const ctx = seededT(Lctx, Dctx, 22, 0.6);
// Reachable target noise within GroupNorm -> SiLU -> frozen conv_out dynamic range
const targetNoise = seededT(1, C * H * W, 33, 0.12);
const timestep = 500.0;

// 1. Baseline UNet forward before LoRA
const baseOut = Array.from(unet.forward(sample, H, W, timestep, ctx).download());

// 2. Attach LoRA (all attention Q/K/V/Out + proj_in/proj_out + ff1/ff2)
const att = unet.attachLora({
    rank: 4,
    alpha: 8,
    seed: 99,
    targets: ['attn1.q', 'attn1.k', 'attn1.v', 'attn1.out', 'attn2.q', 'attn2.k', 'attn2.v', 'attn2.out', 'proj_in', 'proj_out', 'ff1', 'ff2'],
});
assert(unet.hasLora === true && att.adaptedCount > 0, `expected >0 adapted projections, got ${JSON.stringify(att)}`);

// Zero-init B -> baseline output unchanged
const initOut = Array.from(unet.forward(sample, H, W, timestep, ctx).download());
assert(maxAbsDiff(baseOut, initOut) < 1e-4, 'zero-init UNet LoRA should not perturb forward');

// 3. Train UNet LoRA on noise-prediction MSE directly on GPU!
let lossStart = 0, lossEnd = 0;
for (let step = 0; step < 80; ++step) {
    const met = unet.trainLoraStep(sample, H, W, timestep, ctx, targetNoise, { lr: 0.008, gradClip: 1.0 });
    if (step === 0) lossStart = met.loss;
    lossEnd = met.loss;
    assert(Number.isFinite(met.loss) && Number.isFinite(met.gradNorm), `non-finite UNet LoRA metrics: ${JSON.stringify(met)}`);
}
assert(lossEnd < lossStart * 0.25,
    `UNet LoRA training did not converge: ${lossStart.toFixed(4)} -> ${lossEnd.toFixed(4)}`);

const trainedOut = Array.from(unet.forward(sample, H, W, timestep, ctx).download());
assert(maxAbsDiff(baseOut, trainedOut) > 0.05, 'trained UNet LoRA must shift noise prediction');

// 4. Save diffusers/PEFT .safetensors -> detach (bit-exact base restored!) -> reload -> merge!
const loraPath = bro.app.cacheDir + '/test_unet_live_lora.safetensors';
unet.saveLora(loraPath);

unet.detachLora();
assert(unet.hasLora === false && unet.loraCount === 0, 'detachLora must clear adapters');
const detachOut = Array.from(unet.forward(sample, H, W, timestep, ctx).download());
const detachDiff = maxAbsDiff(baseOut, detachOut);
assert(detachDiff < 1e-5, `detached UNet diverged from baseline: ${detachDiff}`);

const loaded = unet.loadLora(loraPath);
assert(loaded.loadedCount === att.adaptedCount, `expected ${att.adaptedCount} loaded, got ${loaded.loadedCount}`);
const reloadOut = Array.from(unet.forward(sample, H, W, timestep, ctx).download());
const reloadDiff = maxAbsDiff(trainedOut, reloadOut);
assert(reloadDiff < 1e-4, `reloaded UNet LoRA diverged: ${reloadDiff}`);

const merged = unet.mergeLora();
assert(merged.mergedCount === att.adaptedCount && unet.hasLora === false, 'mergeLora must fold and clear adapters');
const mergeOut = Array.from(unet.forward(sample, H, W, timestep, ctx).download());
const mergeDiff = maxAbsDiff(trainedOut, mergeOut);
assert(mergeDiff < 1e-4, `merged UNet diverged: ${mergeDiff}`);

console.log(`PASS test_unet_live_lora: adapted=${att.adaptedCount}, loss ${lossStart.toFixed(4)} -> ${lossEnd.toFixed(4)}, detachDiff=${detachDiff.toExponential(2)}, reloadDiff=${reloadDiff.toExponential(2)}, mergeDiff=${mergeDiff.toExponential(2)}`);
