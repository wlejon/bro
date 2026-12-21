// End-to-end GPU test for live brolm::hf::Model (LMModel) LoRA attachment,
// on-device activation-checkpointed fine-tuning, PEFT .safetensors save/load,
// detach, and in-place weight merge on a real GQA RoPE SwiGLU LMModel.

assert(bro.lm && bro.lm.available === true, 'bro.lm must be available');

const model = bro.lm.createSyntheticModel({
    vocabSize: 32,
    hiddenSize: 32,
    intermediateSize: 64,
    numLayers: 2,
    numHeads: 4,
    numKvHeads: 2,   // GQA (2 query heads per KV head, like Qwen3/Llama3)
    headDim: 8,
    maxSeqLen: 64,
    seed: 1234,
});

const inputIds = [1, 2, 3, 4, 5, 6, 7, 8];
const targetIds = [2, 3, 4, 5, 6, 7, 8, 9];

function runLogits(ids) {
    model.resetCache();
    return Array.from(model.forward(ids));
}

function maxAbsDiff(a, b) {
    assert(a.length === b.length, `length mismatch: ${a.length} vs ${b.length}`);
    let m = 0;
    for (let i = 0; i < a.length; ++i) m = Math.max(m, Math.abs(a[i] - b[i]));
    return m;
}

// 1. Baseline forward before LoRA
const baseLogits = runLogits(inputIds);
assert(baseLogits.length === inputIds.length * 32, 'unexpected logits shape');

// 2. Attach LoRA -> B is zero-initialized, so forward matches baseline identically!
const attached = model.attachLora({
    rank: 4,
    alpha: 8,
    seed: 77,
    targets: ['q', 'k', 'v', 'o', 'gate', 'up', 'down', 'lm_head'],
});
assert(model.hasLora === true && attached.adaptedCount === 15,
    `expected 15 adapted projections (2 layers * 7 + lm_head), got ${JSON.stringify(attached)}`);
const initLoraLogits = runLogits(inputIds);
const initDiff = maxAbsDiff(baseLogits, initLoraLogits);
assert(initDiff < 1e-4, `zero-init LoRA changed base logits: maxDiff=${initDiff}`);

// 3. On-device activation-checkpointed fine-tuning!
let lossStart = 0, lossEnd = 0;
for (let step = 0; step < 35; ++step) {
    const met = model.trainLoraStep(inputIds, targetIds, { lr: 0.03, gradClip: 1.0 });
    if (step === 0) lossStart = met.loss;
    lossEnd = met.loss;
    assert(Number.isFinite(met.loss) && Number.isFinite(met.gradNorm),
        `non-finite trainLoraStep metrics: ${JSON.stringify(met)}`);
}
assert(lossEnd < lossStart * 0.15,
    `LMModel LoRA training failed to converge: ${lossStart.toFixed(4)} -> ${lossEnd.toFixed(4)}`);

// Verify live model.forward & model.generate immediately use trained LoRA!
const trainedLogits = runLogits(inputIds);
const trainedDiff = maxAbsDiff(baseLogits, trainedLogits);
assert(trainedDiff > 1.0, `trained LoRA should visibly shift logits, got maxDiff=${trainedDiff}`);

model.resetCache();
const gen = Array.from(model.generate([1, 2, 3], { maxNewTokens: 4, temperature: 0 }));
assert(gen[0] === 4 && gen[1] === 5 && gen[2] === 6 && gen[3] === 7,
    `greedy decode after LoRA fine-tuning should predict [4,5,6,7], got ${JSON.stringify(gen)}`);

// 4. Save PEFT .safetensors -> detach (base restored bit-exact!) -> reload (trained restored!)
const loraPath = bro.app.cacheDir + '/test_lm_live_lora.safetensors';
model.saveLora(loraPath);

model.detachLora();
assert(model.hasLora === false && model.loraCount === 0, 'detachLora must clear adapters');
const detachedLogits = runLogits(inputIds);
const detachDiff = maxAbsDiff(baseLogits, detachedLogits);
assert(detachDiff < 1e-5, `detached model must match base logits: maxDiff=${detachDiff}`);

const loaded = model.loadLora(loraPath);
assert(loaded.loadedCount === 15 && model.hasLora === true, `expected 15 loaded adapters, got ${JSON.stringify(loaded)}`);
const reloadedLogits = runLogits(inputIds);
const reloadDiff = maxAbsDiff(trainedLogits, reloadedLogits);
assert(reloadDiff < 1e-4, `reloaded LoRA logits mismatch: maxDiff=${reloadDiff}`);

// 5. Merge LoRA in-place into dense base weights -> zero runtime LoRA overhead!
const merged = model.mergeLora();
assert(merged.mergedCount === 15 && model.hasLora === false, `expected 15 merged adapters, got ${JSON.stringify(merged)}`);
const mergedLogits = runLogits(inputIds);
const mergeDiff = maxAbsDiff(trainedLogits, mergedLogits);
// A merge into FP16 base weights (the Metal default) rounds W + s*BA to FP16, which
// runtime LoRA (an FP32 side path) never does: allow a few FP16 steps of the logits.
const logitScale = trainedLogits.reduce((m, v) => Math.max(m, Math.abs(v)), 0);
const mergeTol = Math.max(2e-2, 4e-3 * logitScale);
assert(mergeDiff < mergeTol,
    `merged base model logits diverged from runtime LoRA: maxDiff=${mergeDiff} (tol ${mergeTol.toFixed(4)}, max|logit|=${logitScale.toFixed(2)})`);

model.resetCache();
const genMerged = Array.from(model.generate([1, 2, 3], { maxNewTokens: 4, temperature: 0 }));
assert(genMerged[0] === 4 && genMerged[1] === 5 && genMerged[2] === 6 && genMerged[3] === 7,
    `greedy decode after mergeLora should still predict [4,5,6,7], got ${JSON.stringify(genMerged)}`);

console.log(`PASS test_lm_live_lora: loss ${lossStart.toFixed(4)} -> ${lossEnd.toFixed(4)}, greedy=${JSON.stringify(genMerged)}, detachDiff=${detachDiff.toExponential(2)}, reloadDiff=${reloadDiff.toExponential(2)}, mergeDiff=${mergeDiff.toExponential(2)}`);
