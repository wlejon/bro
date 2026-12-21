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
    // The rate falls over the last 15 steps: the loss is each step's before its update, so at a
    // constant rate the last update can leave the model off what the loss says.
    const met = model.trainLoraStep(inputIds, targetIds, { lr: 0.03 * Math.min(1, (35 - step) / 15), gradClip: 1.0 });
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

// 6. Multi-sequence gradient-accumulated batch training + chunked CE (L=36 > 16) + evalLoss
{
    const m2 = bro.lm.createSyntheticModel({
        vocabSize: 48,
        hiddenSize: 32,
        intermediateSize: 64,
        numLayers: 2,
        numHeads: 4,
        numKvHeads: 2,
        headDim: 8,
        maxSeqLen: 64,
        seed: 5678,
    });
    m2.attachLora({ rank: 4, alpha: 8, seed: 99, targets: ['q', 'v', 'o', 'down', 'lm_head'] });

    // 3 sequences including a 37-token sequence (L=36 target positions, spanning 3 CE chunks of 16)
    const seqLong = Array.from({ length: 37 }, (_, i) => (i % 12) + 1);
    const seqA = [15, 16, 17, 18, 19, 20, 21, 22, 23];
    const seqB = [30, 31, 32, 33, 34, 35, 36, 37, 38];

    const evBefore = m2.evalLoss(seqLong);
    assert(evBefore.tokens === 36 && Number.isFinite(evBefore.loss) && evBefore.perplexity > 5.0,
        `unexpected initial evalLoss: ${JSON.stringify(evBefore)}`);

    let bStart = 0, bEnd = 0;
    for (let ep = 0; ep < 35; ++ep) {
        const bm = m2.trainLoraBatch([seqLong, seqA, seqB], { lr: 0.03, gradClip: 1.0 });
        assert(bm.batchSize === 3 && Number.isFinite(bm.loss), `bad batch metrics: ${JSON.stringify(bm)}`);
        if (ep === 0) bStart = bm.loss;
        bEnd = bm.loss;
    }
    const evAfter = m2.evalLoss(seqLong);
    assert(bEnd < bStart * 0.25 && evAfter.loss < evBefore.loss * 0.25,
        `batch LoRA did not converge: batch ${bStart.toFixed(4)}->${bEnd.toFixed(4)}, eval ${evBefore.loss.toFixed(4)}->${evAfter.loss.toFixed(4)}`);
    console.log(`PASS test_lm_live_lora(batch+chunkedCE): batchLoss ${bStart.toFixed(4)}->${bEnd.toFixed(4)}, evalLoss(L=36) ${evBefore.loss.toFixed(4)}->${evAfter.loss.toFixed(4)} (ppl ${evBefore.perplexity.toFixed(1)}->${evAfter.perplexity.toFixed(2)})`);
}
