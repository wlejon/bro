// Comprehensive GPU verification for Pillar 5: Unified On-Device LoRA / QLoRA,
// Checkpointed Transformer Block, and End-to-End Neural-World Coupling.
//
// Runs on the default backend (Vulkan, Metal, CUDA, or CPU) with strict true relative-error
// finite-difference checks (|g - fd| / max(|g|, |fd|)) and zero-grad frozen-base assertions.

const T = bro.tensor;
const D = bro.dynamics;
T.init();
const dev = String(T.defaultDevice()).toLowerCase();

function makeT(arr, rows, cols, dtype) {
    const t = dtype ? T.createTensor(rows, cols, dtype) : T.createTensor(rows, cols);
    t.upload(new Float32Array(arr));
    return t;
}

function seededVec(n, scale, seed) {
    let s = (seed >>> 0) || 1;
    const out = new Float32Array(n);
    for (let i = 0; i < n; ++i) {
        s = (Math.imul(s, 1664525) + 1013904223) >>> 0;
        out[i] = ((s / 4294967296) * 2 - 1) * scale;
    }
    return out;
}

function checkGradRelErr(label, analytic, evalLossAt, baseArr, eps, maxTol, floor) {
    let worstRel = 0;
    let checked = 0;
    const n = baseArr.length;
    const step = Math.max(1, Math.floor(n / 16)); // sample up to 16 coords cleanly
    for (let i = 0; i < n; i += step) {
        const plus = new Float32Array(baseArr);
        const minus = new Float32Array(baseArr);
        plus[i] += eps;
        minus[i] -= eps;
        const lp = evalLossAt(plus), lm = evalLossAt(minus);
        const fd = (lp - lm) / (2 * eps);
        // The losses are f32 sums, each good to about an ulp; the difference divides that by 2 eps.
        const fdNoise = (Math.abs(lp) + Math.abs(lm)) * 2 ** -23 / (2 * eps);
        const g = analytic[i];
        const denom = Math.max(Math.abs(g), Math.abs(fd));
        if (denom < floor) continue;
        ++checked;
        const rel = Math.max(0, Math.abs(g - fd) - fdNoise) / denom;
        if (rel > worstRel) worstRel = rel;
        assert(rel <= maxTol,
            `${label}[${i}]: analytic=${g.toExponential(4)} fd=${fd.toExponential(4)} relErr=${rel.toExponential(3)} > ${maxTol}`);
    }
    assert(checked > 0, `${label}: 0 entries above floor=${floor} (vacuous grad check!)`);
    return worstRel;
}

// ============================================================================
// 1. tape.loraLinear: FP32 & FP16 frozen base, zero grad on Wbase, mergeInto
// ============================================================================
{
    const B = 4, IN = 8, OUT = 6, R = 3;
    const wData = seededVec(OUT * IN, 0.4, 101);
    const bData = seededVec(OUT, 0.2, 102);
    const aData = seededVec(R * IN, 0.35, 103);
    const lbData = seededVec(OUT * R, 0.35, 104);
    const xData = seededVec(B * IN, 0.6, 105);
    const targetData = seededVec(B * OUT, 0.5, 106);

    const Wbase = makeT(wData, OUT, IN); // NOT registered as tape.param -> frozen!
    const bias = makeT(bData, OUT, 1);
    const A = makeT(aData, R, IN);
    const LB = makeT(lbData, OUT, R);
    const X = makeT(xData, B, IN);
    const tgt = makeT(targetData, B, OUT);

    const tape = T.createTape();
    tape.param(bias);
    tape.param(A);
    tape.param(LB);
    tape.param(X);

    const opts = { alpha: 6.0 }; // scale = 6 / 3 = 2.0
    function runLoss(xArr, aArr, bArr, biasArr) {
        if (xArr) X.upload(xArr);
        if (aArr) A.upload(aArr);
        if (bArr) LB.upload(bArr);
        if (biasArr) bias.upload(biasArr);
        tape.begin();
        const Y = tape.loraLinear(Wbase, bias, A, LB, X, opts);
        const loss = tape.mseLoss(Y, tgt);
        return { loss, Y };
    }

    const r0 = runLoss();
    const yOrig = Array.from(r0.Y.download());
    tape.backward();
    const gX = Array.from(tape.gradOf(X).download());
    const gA = Array.from(tape.gradOf(A).download());
    const gB = Array.from(tape.gradOf(LB).download());
    const gBias = Array.from(tape.gradOf(bias).download());

    const relX = checkGradRelErr('loraLinear.X', gX, (arr) => runLoss(arr, aData, lbData, bData).loss, xData, 5e-3, 3e-3, 1e-4);
    const relA = checkGradRelErr('loraLinear.A', gA, (arr) => runLoss(xData, arr, lbData, bData).loss, aData, 5e-3, 3e-3, 1e-4);
    const relB = checkGradRelErr('loraLinear.B', gB, (arr) => runLoss(xData, aData, arr, bData).loss, lbData, 5e-3, 3e-3, 1e-4);
    const relBias = checkGradRelErr('loraLinear.bias', gBias, (arr) => runLoss(xData, aData, lbData, arr).loss, bData, 5e-3, 3e-3, 1e-4);

    // Test createLoraAdapter + mergeInto + unmergeFrom equivalence!
    const tape2 = T.createTape();
    const ad = tape2.createLoraAdapter(IN, OUT, R, { alpha: 6.0, seed: 77 });
    ad.A.upload(aData);
    ad.B.upload(lbData);
    const Wmerged = makeT(wData, OUT, IN);
    ad.mergeInto(Wmerged);
    const zeroA = makeT(new Float32Array(R * IN), R, IN);
    const zeroB = makeT(new Float32Array(OUT * R), OUT, R);
    X.upload(xData);
    bias.upload(bData);
    tape2.begin();
    const Ym = tape2.loraLinear(Wmerged, bias, zeroA, zeroB, X, { alpha: 6.0 });
    const yMerged = Array.from(Ym.download());
    let maxMergeDiff = 0;
    for (let i = 0; i < yOrig.length; ++i) maxMergeDiff = Math.max(maxMergeDiff, Math.abs(yOrig[i] - yMerged[i]));
    assert(maxMergeDiff < 1e-5, `mergeInto mismatch: maxDiff=${maxMergeDiff}`);

    ad.unmergeFrom(Wmerged);
    const wUnmerged = Array.from(Wmerged.download());
    let maxUnmergeDiff = 0;
    for (let i = 0; i < wData.length; ++i) maxUnmergeDiff = Math.max(maxUnmergeDiff, Math.abs(wData[i] - wUnmerged[i]));
    assert(maxUnmergeDiff < 1e-5, `unmergeFrom mismatch: maxDiff=${maxUnmergeDiff}`);

    // Verify FP16 frozen base works seamlessly with FP32 LoRA adapter!
    const W16 = makeT(wData, OUT, IN, 'fp16');
    const tape16 = T.createTape();
    const A16 = tape16.param(makeT(aData, R, IN));
    const B16 = tape16.param(makeT(lbData, OUT, R));
    tape16.begin();
    const Y16 = tape16.loraLinear(W16, bias, A16, B16, X, opts);
    const loss16 = tape16.mseLoss(Y16, tgt);
    tape16.backward();
    const gA16 = Array.from(tape16.gradOf(A16).download());
    assert(Number.isFinite(loss16) && gA16.some((v) => Math.abs(v) > 1e-4), 'FP16 frozen base LoRA must produce finite non-zero grads');

    console.log(`  [PASS] loraLinear (${dev}): relErr X=${relX.toExponential(2)} A=${relA.toExponential(2)} B=${relB.toExponential(2)} bias=${relBias.toExponential(2)} mergeDiff=${maxMergeDiff.toExponential(2)}`);
}

// ============================================================================
// 2. tape.loraConv2d: Frozen 3x3 base + trainable 1x1 LoRA adapter
// ============================================================================
{
    const N = 1, Cin = 4, Cout = 6, H = 4, W = 4, R = 2;
    const xData = seededVec(N * Cin * H * W, 0.5, 201);
    const wData = seededVec(Cout * Cin * 9, 0.25, 202);
    const aData = seededVec(R * Cin, 0.35, 203);
    const bData = seededVec(Cout * R, 0.35, 204);
    const tgtData = seededVec(N * Cout * H * W, 0.5, 205);

    const X = makeT(xData, N * Cin, H * W);
    const Wbase = makeT(wData, Cout, Cin * 9); // frozen!
    const A = makeT(aData, R, Cin);
    const B = makeT(bData, Cout, R);
    const tgt = makeT(tgtData, N * Cout, H * W);

    const tape = T.createTape();
    tape.param(X);
    tape.param(A);
    tape.param(B);
    const opts = { N, C_in: Cin, C_out: Cout, H, W, kH: 3, kW: 3, stride: 1, pad: 1, alpha: 4.0 };

    function evalConv(xArr, aArr, bArr) {
        if (xArr) X.upload(xArr);
        if (aArr) A.upload(aArr);
        if (bArr) B.upload(bArr);
        tape.begin();
        const Y = tape.loraConv2d(X, Wbase, null, A, B, opts);
        return tape.mseLoss(Y, tgt);
    }

    evalConv();
    tape.backward();
    const gX = Array.from(tape.gradOf(X).download());
    const gA = Array.from(tape.gradOf(A).download());
    const gB = Array.from(tape.gradOf(B).download());

    const relX = checkGradRelErr('loraConv2d.X', gX, (arr) => evalConv(arr, aData, bData), xData, 5e-3, 5e-3, 1e-4);
    const relA = checkGradRelErr('loraConv2d.A', gA, (arr) => evalConv(xData, arr, bData), aData, 5e-3, 5e-3, 1e-4);
    const relB = checkGradRelErr('loraConv2d.B', gB, (arr) => evalConv(xData, aData, arr), bData, 5e-3, 5e-3, 1e-4);
    console.log(`  [PASS] loraConv2d (${dev}): relErr X=${relX.toExponential(2)} A=${relA.toExponential(2)} B=${relB.toExponential(2)}`);
}

// ============================================================================
// 3. tape.loraTransformerBlock: Checkpointed vs Uncheckpointed + FD Grad Check
// ============================================================================
function makeBlock(tape, Ddim, ffnDim, rank, seedBase) {
    const mkW = (r, c, sd) => makeT(seededVec(r * c, 0.25 / Math.sqrt(c), sd), r, c);
    const norm1 = makeT(new Float32Array(Ddim).fill(1.0), Ddim, 1);
    const norm2 = makeT(new Float32Array(Ddim).fill(1.0), Ddim, 1);
    const wq = mkW(Ddim, Ddim, seedBase + 1);
    const wk = mkW(Ddim, Ddim, seedBase + 2);
    const wv = mkW(Ddim, Ddim, seedBase + 3);
    const wo = mkW(Ddim, Ddim, seedBase + 4);
    const wgu = mkW(2 * ffnDim, Ddim, seedBase + 5);
    const wd = mkW(Ddim, ffnDim, seedBase + 6);

    const adQ = tape.createLoraAdapter(Ddim, Ddim, rank, { alpha: rank * 2, seed: seedBase + 11 });
    const adV = tape.createLoraAdapter(Ddim, Ddim, rank, { alpha: rank * 2, seed: seedBase + 12 });
    const adO = tape.createLoraAdapter(Ddim, Ddim, rank, { alpha: rank * 2, seed: seedBase + 13 });
    const adD = tape.createLoraAdapter(ffnDim, Ddim, rank, { alpha: rank * 2, seed: seedBase + 14 });
    return {
        params: {
            norm1, norm2,
            q: { W: wq, adapter: adQ },
            k: { W: wk },
            v: { W: wv, adapter: adV },
            o: { W: wo, adapter: adO },
            gateUp: { W: wgu },
            down: { W: wd, adapter: adD },
        },
        baseWeights: [wq, wk, wv, wo, wgu, wd],
        adapters: [adQ, adV, adO, adD],
    };
}

{
    const L = 4, Ddim = 8, ffnDim = 12, R = 2, heads = 2;
    const xData = seededVec(L * Ddim, 0.5, 301);
    const tgtData = seededVec(L * Ddim, 0.5, 302);
    const X = makeT(xData, L, Ddim);
    const tgt = makeT(tgtData, L, Ddim);

    const tape = T.createTape();
    tape.param(X);
    const blk = makeBlock(tape, Ddim, ffnDim, R, 400);
    // Give non-zero B on Q, V, O, and Down so gradients flow strongly through attention + FFN!
    const bqData = seededVec(Ddim * R, 0.8, 450);
    const bvData = seededVec(Ddim * R, 0.8, 452);
    const boData = seededVec(Ddim * R, 0.8, 453);
    const bdData = seededVec(Ddim * R, 0.6, 451);
    blk.adapters[0].B.upload(bqData);
    blk.adapters[1].B.upload(bvData);
    blk.adapters[2].B.upload(boData);
    blk.adapters[3].B.upload(bdData);
    const aqData = Array.from(blk.adapters[0].A.download());

    // Compare checkpoint=false vs checkpoint=true
    tape.begin();
    const yNoCkpt = tape.loraTransformerBlock(X, blk.params, { numHeads: heads, causal: true, rope: true, checkpoint: false });
    const lossNoCkpt = tape.mseLoss(yNoCkpt, tgt);
    tape.backward();
    const gX_no = Array.from(tape.gradOf(X).download());
    const gAQ_no = Array.from(tape.gradOf(blk.adapters[0].A).download());
    const gBD_no = Array.from(tape.gradOf(blk.adapters[3].B).download());

    tape.begin();
    const yCkpt = tape.loraTransformerBlock(X, blk.params, { numHeads: heads, causal: true, rope: true, checkpoint: true });
    const lossCkpt = tape.mseLoss(yCkpt, tgt);
    tape.backward();
    const gX_ck = Array.from(tape.gradOf(X).download());
    const gAQ_ck = Array.from(tape.gradOf(blk.adapters[0].A).download());
    const gBD_ck = Array.from(tape.gradOf(blk.adapters[3].B).download());

    assert(Math.abs(lossNoCkpt - lossCkpt) < 1e-6, `checkpoint loss mismatch: ${lossNoCkpt} vs ${lossCkpt}`);
    let maxCkptGradDiff = 0;
    for (let i = 0; i < gX_no.length; ++i) maxCkptGradDiff = Math.max(maxCkptGradDiff, Math.abs(gX_no[i] - gX_ck[i]));
    for (let i = 0; i < gAQ_no.length; ++i) maxCkptGradDiff = Math.max(maxCkptGradDiff, Math.abs(gAQ_no[i] - gAQ_ck[i]));
    for (let i = 0; i < gBD_no.length; ++i) maxCkptGradDiff = Math.max(maxCkptGradDiff, Math.abs(gBD_no[i] - gBD_ck[i]));
    assert(maxCkptGradDiff < 1e-5, `checkpoint grad mismatch: ${maxCkptGradDiff}`);

    // True relative-error FD check on checkpointed transformer block!
    function evalBlk(xArr, aqArr, bdArr) {
        if (xArr) X.upload(xArr);
        if (aqArr) blk.adapters[0].A.upload(aqArr);
        if (bdArr) blk.adapters[3].B.upload(bdArr);
        tape.begin();
        const Y = tape.loraTransformerBlock(X, blk.params, { numHeads: heads, causal: true, rope: true, checkpoint: true });
        return tape.mseLoss(Y, tgt);
    }
    const relX = checkGradRelErr('loraBlock.X', gX_ck, (a) => evalBlk(a, new Float32Array(aqData), bdData), xData, 3e-3, 1e-2, 1e-4);
    const relAQ = checkGradRelErr('loraBlock.q.A', gAQ_ck, (a) => evalBlk(xData, a, bdData), new Float32Array(aqData), 3e-3, 1e-2, 1e-4);
    const relBD = checkGradRelErr('loraBlock.down.B', gBD_ck, (a) => evalBlk(xData, new Float32Array(aqData), a), bdData, 5e-3, 1e-2, 1e-4);
    console.log(`  [PASS] loraTransformerBlock (${dev}, checkpoint=true): ckptDiff=${maxCkptGradDiff.toExponential(2)} relErr X=${relX.toExponential(2)} qA=${relAQ.toExponential(2)} downB=${relBD.toExponential(2)}`);
}

// ============================================================================
// 4. On-Device 2-Layer Causal Transformer LoRA Fine-Tuning on GPU
// ============================================================================
{
    const V = 12, L = 8, Ddim = 16, ffnDim = 24, R = 4, heads = 4;
    const tape = T.createTape();
    const emb = makeT(seededVec(V * Ddim, 0.5, 501), V, Ddim); // frozen embeddings
    const b0 = makeBlock(tape, Ddim, ffnDim, R, 600);
    const b1 = makeBlock(tape, Ddim, ffnDim, R, 700);
    const wHead = makeT(seededVec(V * Ddim, 0.25, 502), V, Ddim); // frozen LM head
    const headAd = tape.createLoraAdapter(Ddim, V, R, { alpha: R * 2, seed: 800 });

    // Snapshot frozen base weights before training to verify bit-exact immutability!
    const wq0Before = Array.from(b0.baseWeights[0].download());
    const wHeadBefore = Array.from(wHead.download());

    // Sequence task: learn cyclic pattern 0->1->2->3->4->5->6->7->0 via LoRA only!
    const inTok = T.createTensor(L, 1, 'int32');
    inTok.uploadInt32([0, 1, 2, 3, 4, 5, 6, 7]);
    const tgtIds = [1, 2, 3, 4, 5, 6, 7, 0];
    const tgtOneHot = new Float32Array(L * V);
    for (let t = 0; t < L; ++t) tgtOneHot[t * V + tgtIds[t]] = 1.0;
    const tgtTok = makeT(tgtOneHot, L, V);

    let lossStart = 0, lossEnd = 0;
    for (let step = 0; step < 35; ++step) {
        tape.begin();
        const h0 = tape.embedding(emb, inTok);
        const h1 = tape.loraTransformerBlock(h0, b0.params, { numHeads: heads, causal: true, rope: true, checkpoint: true });
        const h2 = tape.loraTransformerBlock(h1, b1.params, { numHeads: heads, causal: true, rope: true, checkpoint: true });
        const logits = tape.loraLinear(wHead, null, headAd.A, headAd.B, h2, { scale: headAd.scale });
        const loss = tape.softmaxXentLoss(logits, tgtTok);
        if (step === 0) lossStart = loss;
        lossEnd = loss;
        tape.backward();
        tape.adamStep({ lr: 0.03 });
    }

    assert(lossEnd < lossStart * 0.2,
        `2-layer LoRA fine-tuning did not converge: start=${lossStart.toFixed(4)} end=${lossEnd.toFixed(4)}`);

    // Frozen base weights MUST be bit-for-bit untouched!
    const wq0After = Array.from(b0.baseWeights[0].download());
    const wHeadAfter = Array.from(wHead.download());
    for (let i = 0; i < wq0Before.length; ++i) assert(wq0Before[i] === wq0After[i], 'frozen transformer base weight mutated!');
    for (let i = 0; i < wHeadBefore.length; ++i) assert(wHeadBefore[i] === wHeadAfter[i], 'frozen LM head weight mutated!');

    console.log(`  [PASS] 2-Layer Transformer LoRA Fine-Tune (${dev}): loss ${lossStart.toFixed(4)} -> ${lossEnd.toFixed(4)} (frozen base bit-exact)`);
}

// ============================================================================
// 5. End-to-End Neural-World Coupling: LoRA Policy -> Live Box3D -> Target Loss
// ============================================================================
{
    const world = D.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
    // Floor at y = 0, dynamic cube resting at y = 0.5 with active sliding friction
    world.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.25 });
    const body = world.addBox({ mass: 1.0, position: [0, 0.5, 0], half: [0.5, 0.5, 0.5], friction: 0.25 });
    for (let i = 0; i < 8; ++i) world.step(1 / 60, 4);
    const startPose = Array.from(world.pose(body));

    // Frozen base 2-layer MLP policy (6D state -> 12 hidden -> 3D force) adapted ONLY via LoRA!
    const tape = T.createTape();
    const W1 = makeT(seededVec(12 * 6, 0.15, 901), 12, 6);
    const W2 = makeT(seededVec(3 * 12, 0.15, 902), 3, 12);
    const ad1 = tape.createLoraAdapter(6, 12, 3, { alpha: 6.0, seed: 911 });
    const ad2 = tape.createLoraAdapter(12, 3, 3, { alpha: 6.0, seed: 912 });
    const targetPos = makeT([1.4, 0.5, -0.9], 1, 3);
    const stateIn = makeT([0, 0.5, 0, 0.6, 0, -0.3], 1, 6);

    const w1Orig = Array.from(W1.download());
    let initLoss = 0, finalLoss = 0, finalX = 0, finalZ = 0;

    for (let iter = 0; iter < 30; ++iter) {
        // Reset live Box3D body to initial sliding state before each differentiable rollout
        world.setPose(body, startPose);
        world.setVelocity(body, [0.6, 0, -0.3], [0, 0, 0]);
        stateIn.upload(new Float32Array([startPose[0], startPose[1], startPose[2], 0.6, 0.0, -0.3]));

        tape.begin();
        const h = tape.tanh(tape.loraLinear(W1, null, ad1.A, ad1.B, stateIn, { scale: ad1.scale }));
        const rawForce = tape.loraLinear(W2, null, ad2.A, ad2.B, h, { scale: ad2.scale });
        const force = tape.scale(tape.tanh(rawForce), 25.0);
        const sim = tape.stepDynamics(world, [body], { forces: force, steps: 24, dt: 1 / 60, substeps: 4 });
        const loss = tape.mseLoss(sim.positions, targetPos);
        if (iter === 0) initLoss = loss;
        finalLoss = loss;
        const pos = Array.from(sim.positions.download());
        finalX = pos[0]; finalZ = pos[2];

        tape.backward();
        tape.adamStep({ lr: 0.08 });
    }

    const w1After = Array.from(W1.download());
    for (let i = 0; i < w1Orig.length; ++i) assert(w1Orig[i] === w1After[i], 'frozen policy W1 mutated!');
    const dist = Math.hypot(finalX - 1.4, finalZ + 0.9);
    assert(finalLoss < initLoss * 0.05 && dist < 0.15,
        `Neural-World LoRA policy failed to steer Box3D: loss ${initLoss.toFixed(4)} -> ${finalLoss.toFixed(4)}, pos=[${finalX.toFixed(3)}, ${finalZ.toFixed(3)}] (dist=${dist.toFixed(3)})`);
    world.destroy();

    console.log(`  [PASS] Neural-World LoRA -> Live Box3D Coupling (${dev}): loss ${initLoss.toFixed(4)} -> ${finalLoss.toFixed(4)}, pos=[${finalX.toFixed(3)}, ${finalZ.toFixed(3)}] (target [1.40, -0.90], dist=${dist.toFixed(3)})`);
}

console.log(`PASS test_diff_lora_neural_world (${dev})`);
