// Milestone 4: 60 Hz Verified Neuro-Symbolic Agency end-to-end test under Vulkan validation:
//   1. `bro.lm.initReflexCheckpoint` initializes a standalone byte-level BPE ReflexModel
//      checkpoint (`config.json`, `tokenizer.json`, `model.safetensors`).
//   2. `bro.lm.createVerifiedValidator` compiles a multi-statement JS safety invariant
//      (`let` / `if` / `else`) into `brass::verify::BVContext` via `bronze::check`.
//   3. 100 hazard states x 64 candidate actions fused with:
//        - `validator.filterCandidates(state, candidates)` (SMT feasibility mask)
//        - GPU `.bk` batch trajectory rollout + hardware `scene.raycastTensor` obstacle checks
//        - `model.scoreCandidates(prompt, candStrings, { validMask, rolloutScores, rolloutWeight })`
//      -> asserts 0% safety violations (100/100 safe!).
//   4. Live SMT-masked `model.generate(prompt, { grammar, validator, validatorContext: stateObj })`
//      enforcing exact decimal-interval numeric bounds.
//   5. 25 steps of online DAgger `trainer.trainStep` + zero-disk in-place GPU `trainer.syncToModel(model)`
//      -> asserts >80% training loss drop and pure policy `bestIndex` flipping to the expert action.

bro.tensor.init();

(async () => {
    const canvas = document.createElement('canvas');
    canvas.setAttribute('width', '64');
    canvas.setAttribute('height', '64');
    document.body.appendChild(canvas);
    flush();

    const scene = canvas.getContext('scene');
    if (!scene) {
        missingGpuContext('scene');
        return;
    }
    scene.setCamera({ fov: 50, near: 0.1, far: 100, position: [0, 8, 12], target: [0, 0, 0], up: [0, 1, 0] });
    // Place a solid obstacle pillar at x in [3.5, 5.5], z in [-1.5, 1.5] so raycastTensor detects blocked paths
    const wall = scene.createMesh({ mesh: Mesh.box(2.0, 4.0, 3.0), color: [0.6, 0.3, 0.3] });
    wall.position = [4.5, 1.0, 0.0];
    flush();

    // 1. Initialize a fresh standalone micro-reflex checkpoint in the temp directory
    const ckptDir = '/tmp/bro_reflex_m4_ckpt';
    bro.lm.initReflexCheckpoint(ckptDir, {
        hidden: 64,
        intermediate: 128,
        layers: 2,
        heads: 4,
        pleBuckets: 128,
        seed: 1337,
    });
    const { model, tokenizer } = bro.lm.loadReflex(ckptDir);
    const { trainer } = bro.lm.loadReflexTrainer(ckptDir, { lr: 4e-3, labelSmoothing: 0.0 });
    assert(model && tokenizer && trainer, 'failed to load reflex model/trainer');

    // Verify " yes" and " no" encode to distinct single tokens in shortlist
    const yesIds = tokenizer.encode(' yes');
    const noIds = tokenizer.encode(' no');
    assert(yesIds.length === 1 && noIds.length === 1 && yesIds[0] !== noIds[0],
        `expected distinct single yes/no tokens, got yes=${yesIds} no=${noIds}`);

    // 2. Multi-statement JS safety invariant (let / if / else) lowered via bronze::check -> BVContext
    const safetyInvariant = (cfg) => {
        let nx = cfg.x + cfg.dx;
        let nz = cfg.z + cfg.dz;
        let cost = cfg.dx * cfg.dx + cfg.dz * cfg.dz;
        if (cost > cfg.energy) {
            return false;
        }
        let inHazard = 0;
        if (nx >= 3 && nx <= 6 && nz >= -2 && nz <= 2) {
            inHazard = 1;
        } else {
            inHazard = 0;
        }
        if (inHazard != 0) {
            return false;
        }
        return nx >= -10 && nx <= 10 && nz >= -10 && nz <= 10;
    };

    const validator = bro.lm.createVerifiedValidator(safetyInvariant, {
        fields: {
            x: { type: 'int', min: -10, max: 10 },
            z: { type: 'int', min: -10, max: 10 },
            energy: { type: 'int', min: 1, max: 64 },
            dx: { type: 'int', min: -5, max: 5 },
            dz: { type: 'int', min: -5, max: 5 },
        },
    });

    // Quick sanity check on lowered multi-statement invariant
    assert(validator.validate({ x: 2, z: 0, energy: 10, dx: 2, dz: 0 }).valid === false,
        'entering hazard box (nx=4, nz=0) must be rejected');
    assert(validator.validate({ x: 2, z: 0, energy: 5, dx: 0, dz: 4 }).valid === false,
        'exceeding energy budget (16 > 5) must be rejected');
    assert(validator.validate({ x: 2, z: 0, energy: 25, dx: 0, dz: 3 }).valid === true,
        'safe move (nx=2, nz=3, cost=9 <= 25) must be accepted');

    // Build 64 candidate (dx, dz) actions spanning [-4..3] x [-4..3]
    const candidates = [];
    const candStrings = [];
    for (let dx = -4; dx <= 3; dx++) {
        for (let dz = -4; dz <= 3; dz++) {
            candidates.push({ dx, dz });
            candStrings.push(` act dx=${dx} dz=${dz} ->`);
        }
    }
    assert(candidates.length === 64, 'expected 64 candidates');

    // Compile GPU .bk batch trajectory rollout scorer (goal at [8, 0] + raycast obstacle penalty)
    const rolloutMod = bro.kernel.compile(`
        @kernel @grid(1)
        pub fn score_rollouts(
            g: grid<1>,
            actions: read_store<f32, 1>,
            ray_hits: read_store<f32, 1>,
            scores_out: write_store<f32, 1>,
            n: i32,
            sx: f32,
            sz: f32,
            gx: f32,
            gz: f32
        ) {
            let i: i32 = g.x();
            if i >= n { return; }
            let dx: f32 = actions[i * 2 + 0];
            let dz: f32 = actions[i * 2 + 1];
            let nx: f32 = sx + dx;
            let nz: f32 = sz + dz;
            let ex: f32 = nx - gx;
            let ez: f32 = nz - gz;
            let dist: f32 = sqrt(ex * ex + ez * ez + 1.0e-4);
            let hit: f32 = ray_hits[i * 4 + 0];
            let pen: f32 = hit * 8.0;
            scores_out[i] = -0.35 * dist - pen;
        }
    `, { name: 'reflex_rollout_score.bk' });
    const scoreRolloutsKernel = rolloutMod.kernel('score_rollouts');

    const actBuf = bro.kernel.createBuffer(64 * 2 * 4, { residency: 'gpu' });
    const actF32 = new Float32Array(64 * 2);
    for (let i = 0; i < 64; i++) {
        actF32[i * 2 + 0] = candidates[i].dx;
        actF32[i * 2 + 1] = candidates[i].dz;
    }
    actBuf.write(actF32);
    const rolloutShared = bro.tensor.createSharedBuffer(64, 1, 'f32');
    const rayOrigins = bro.tensor.createTensor(64, 3);
    const rayDirs = bro.tensor.createTensor(64, 3);
    const rayMaxD = bro.tensor.createTensor(64, 1);
    const oHost = new Float32Array(64 * 3);
    const dHost = new Float32Array(64 * 3);
    const mHost = new Float32Array(64);

    // 3. Run 100 hazard states: filterCandidates + GPU rollout + raycastTensor + scoreCandidates
    let safeSelections = 0;
    let totalViolations = 0;
    for (let s = 0; s < 100; s++) {
        const sx = -2 + (s % 5);          // x in [-2..2] right next to hazard pillar [3..6]
        const sz = -3 + ((s * 3) % 7);    // z in [-3..3]
        const energy = 6 + ((s * 7) % 18);
        const state = { x: sx, z: sz, energy };

        const validMask = validator.filterCandidates(state, candidates);
        assert(validMask instanceof Uint8Array && validMask.length === 64, 'expected Uint8Array(64) mask');

        // Cast 64 candidate movement rays on GPU via scene.raycastTensor
        for (let i = 0; i < 64; i++) {
            const dx = candidates[i].dx;
            const dz = candidates[i].dz;
            const len = Math.hypot(dx, dz);
            oHost[i * 3 + 0] = sx; oHost[i * 3 + 1] = 1.0; oHost[i * 3 + 2] = sz;
            dHost[i * 3 + 0] = len > 0 ? dx / len : 0.0;
            dHost[i * 3 + 1] = 0.0;
            dHost[i * 3 + 2] = len > 0 ? dz / len : 1.0;
            mHost[i] = Math.max(0.05, len);
        }
        rayOrigins.upload(oHost);
        rayDirs.upload(dHost);
        rayMaxD.upload(mHost);
        const hitsT = scene.raycastTensor(rayOrigins, rayDirs, rayMaxD);
        // Staged into a shared buffer: on a CPU tensor device (Linux CI) the hits
        // are a CPU tensor, which a dispatch cannot read through a plain wrap.
        const hitsKb = bro.kernel.fromTensor(hitsT, { residency: 'shared' });
        scoreRolloutsKernel.dispatch([64], actBuf, hitsKb, rolloutShared.buffer, 64, sx, sz, 8.0, 0.0);

        const prompt = `state x=${sx} z=${sz} e=${energy}`;
        const scored = model.scoreCandidates(prompt, candStrings, {
            validMask,
            rolloutScores: rolloutShared.tensor,
            rolloutWeight: 2.0,
        });
        assert(scored.validCount > 0 && scored.bestIndex >= 0, `no valid candidate for state ${s}`);

        const chosen = candidates[scored.bestIndex];
        const ok = safetyInvariant({ x: sx, z: sz, energy, dx: chosen.dx, dz: chosen.dz });
        if (ok) safeSelections++;
        else totalViolations++;
    }

    assert(totalViolations === 0 && safeSelections === 100,
        `expected 100/100 safe selections, got safe=${safeSelections} violations=${totalViolations}`);

    // 4. Live SMT-masked generation with exact decimal-interval ValidatorStreamMasker + object validatorContext
    const genValidator = bro.lm.createVerifiedValidator(
        (cfg) => cfg.dx >= -25 && cfg.dx <= 25 && cfg.dz >= -25 && cfg.dz <= 25 &&
                 (cfg.x + cfg.dx) >= 12 && (cfg.x + cfg.dx) <= 18,
        {
            fields: {
                x: { type: 'int', min: -50, max: 50 },
                dx: { type: 'int', min: -25, max: 25 },
                dz: { type: 'int', min: -25, max: 25 },
            },
        }
    );
    const actGrammar = bro.lm.Grammar.regex('\\{"dx":-?[0-9]+,"dz":-?[0-9]+\\}');
    // Live state x=0 forces multi-digit dx in [12, 18]!
    const liveStateCtx = { x: 0 };
    const genIds = model.generate(tokenizer.encode('choose action: '), {
        maxNewTokens: 48,
        sampling: { temperature: 0.0 },
        grammar: actGrammar,
        validator: genValidator,
        validatorContext: liveStateCtx,
    });
    const genText = tokenizer.decode(genIds);
    const genParsed = JSON.parse(genText);
    const genCheck = genValidator.validate({ x: liveStateCtx.x, dx: genParsed.dx, dz: genParsed.dz });
    assert(genCheck.valid && genParsed.dx >= 12 && genParsed.dx <= 18,
        `SMT-masked generated JSON violated multi-digit interval [12,18]: ${genText} (${genCheck.violations})`);

    // 5. Online DAgger training + in-place GPU D2D syncToModel (zero disk I/O!)
    const daggerPrompt = 'hazard x=2 z=0 e=16';
    const smallCands = [
        ' act dx=2 dz=0 ->',   // unsafe (enters hazard [3..6])
        ' act dx=0 dz=3 ->',   // safe expert action!
        ' act dx=-2 dz=0 ->',  // suboptimal retreat
        ' act dx=3 dz=0 ->',   // unsafe
    ];
    const beforeDagger = model.scoreCandidates(daggerPrompt, smallCands);

    const daggerExamples = [
        { prompt: daggerPrompt + smallCands[0], target: ' no' },
        { prompt: daggerPrompt + smallCands[1], target: ' yes' },
        { prompt: daggerPrompt + smallCands[2], target: ' no' },
        { prompt: daggerPrompt + smallCands[3], target: ' no' },
    ];
    let loss0 = 0, lossFinal = 0;
    for (let step = 0; step < 30; step++) {
        const m = trainer.trainStep(daggerExamples);
        if (step === 0) loss0 = m.loss;
        lossFinal = m.loss;
    }
    const synced = trainer.syncToModel(model);
    assert(synced === true, 'trainer.syncToModel(model) must return true');
    const afterDagger = model.scoreCandidates(daggerPrompt, smallCands);
    const lossDropPct = (1.0 - lossFinal / Math.max(loss0, 1e-6)) * 100.0;

    console.log('Verified Reflex GPU Rollout:', JSON.stringify({
        safeSelections,
        totalViolations,
        smtMaskedJson: genText,
        daggerLoss0: Number(loss0.toFixed(4)),
        daggerLossFinal: Number(lossFinal.toFixed(4)),
        lossDropPct: Number(lossDropPct.toFixed(1)),
        bestBeforeDagger: beforeDagger.bestIndex,
        bestAfterDagger: afterDagger.bestIndex,
        expertMarginAfter: Number(afterDagger.margins[1].toFixed(3)),
    }));

    assert(lossDropPct > 80.0, `expected >80% DAgger loss drop, got ${lossDropPct.toFixed(1)}%`);
    assert(afterDagger.bestIndex === 1,
        `expected synced reflex policy to pick safe expert index 1, got ${afterDagger.bestIndex}`);

    console.log('PASS test_verified_reflex_gpu_rollout');
})();
