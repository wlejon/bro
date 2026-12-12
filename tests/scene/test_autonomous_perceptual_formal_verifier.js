// Autonomous Perceptual + Formal App Verifier (`bro.verify` & `bro-ctl verify`)
// End-to-end test under strict Vulkan validation:
//   Stage A: `bro.verify.formal` + `bro.verify.synthesizeInputs` (bitvector-SMT counterexample + div-by-zero hazard)
//   Stage B: Full `bro.verify.run({ strategy: 'mcts', shrink: true })` over a live 2D + 3D Vulkan + AudioContext app
//            catching planted defects across all 6 pillars (eye 2D+3D, a11y, themes, ear, runtime, formal),
//            verifying SMT counterexample injection into live UI controls, `ddmin` trace shrinking,
//            `bro.themes` Oklch suggestedHex repairs, and annotated PNG contact-sheet / spectrogram export.
//   Stage C: Applying repairs, proving the fixed pricing reducer UNSAT (`proven: true`), and verifying
//            both `bro.verify.run` and `bro.ctl.call(['verify', '--json'])` report `ok: true` with 0 errors.

const fs = require('fs');

(async () => {
    // ── Stage A: Symbolic SMT Prover & Concolic Input Synthesis ───────────────
    function buggyPricingInvariant(qty, discountPct) {
        const unitPrice = 10;
        const gross = qty * unitPrice;
        // Bug: applies an extra flat penalty when qty >= 12 && discountPct >= 85 -> negative total!
        const extraPenalty = (qty >= 12 && discountPct >= 85) ? 200 : 0;
        const total = gross - ((Math.imul(gross, discountPct) / 100) | 0) - extraPenalty;
        return total >= 0;
    }

    function buggyDivisorFn(qty, discountPct) {
        const denom = 100 - (qty + discountPct);
        return (1000 / denom) | 0;
    }

    const formalPre = bro.verify.formal([
        {
            name: 'pricing_non_negative',
            fn: buggyPricingInvariant,
            bounds: { qty: [1, 30], discountPct: [0, 100] },
        },
        {
            name: 'divisor_safety',
            fn: buggyDivisorFn,
            bounds: { qty: [1, 60], discountPct: [0, 100] },
        },
    ]);
    assert(formalPre.ok === false, 'expected buggy formal specs to fail');
    assert(formalPre.proofs.length === 2, `expected 2 proofs, got ${formalPre.proofs.length}`);
    const pPrice = formalPre.proofs[0];
    const pDiv = formalPre.proofs[1];
    assert(pPrice.proven === false && pPrice.status === 'COUNTEREXAMPLE',
        `expected pricing COUNTEREXAMPLE, got ${JSON.stringify(pPrice)}`);
    assert(pPrice.witnessArgs && pPrice.witnessArgs.length === 2, 'expected 2-arg pricing witness');
    assert(buggyPricingInvariant(pPrice.witnessArgs[0], pPrice.witnessArgs[1]) === false,
        `SMT witness did not violate pricing invariant: ${JSON.stringify(pPrice.witnessArgs)}`);
    assert(pDiv.safe === false && pDiv.hazards.some(h => h.kind === 'div-by-zero'),
        `expected div-by-zero hazard, got ${JSON.stringify(pDiv.hazards)}`);

    const synth = bro.verify.synthesizeInputs(buggyPricingInvariant, { min: 1, max: 100, maxPaths: 16 });
    assert(synth.ok === true && synth.inputs.length >= 2,
        `expected >=2 synthesized inputs, got ${JSON.stringify(synth)}`);

    // ── Stage B: Multi-Modal 2D + 3D + Audio App with Planted Multi-Step Bugs ─
    const audioCtx = new AudioContext();

    // Build clean baseline HTML/CSS layout (explicit dark theme with legible defaults)
    document.body.innerHTML = '';
    document.body.style.margin = '0';
    document.body.style.padding = '12px';
    document.body.style.backgroundColor = '#181a20';
    document.body.style.color = '#f0f3f8';
    document.body.style.fontFamily = 'sans-serif';
    document.body.style.fontSize = '15px';

    const styleEl = document.createElement('style');
    styleEl.textContent = `
        * { box-sizing: border-box; }
        .row { display: flex; gap: 10px; align-items: center; margin-bottom: 10px; }
        button {
            min-width: 96px; min-height: 34px; padding: 6px 12px;
            background: #2b3548; color: #f5f7fb; border: 2px solid #7f95ba;
            border-radius: 4px; font-size: 14px; cursor: pointer;
        }
        input {
            width: 110px; height: 34px; padding: 4px 8px;
            background: #10131a; color: #f5f7fb; border: 2px solid #7f95ba;
            border-radius: 4px; font-size: 14px;
        }
        .panel {
            padding: 12px; margin-bottom: 10px;
            background: #202024; border: 1px solid #4c566a; border-radius: 6px;
        }
        .hidden { display: none; }
        #checkout-dialog {
            position: fixed; left: 520px; top: 260px; width: 320px; padding: 14px;
            background: #1d2230; border: 2px solid #8fa8d4; border-radius: 8px;
            z-index: 50;
        }
    `;
    document.head.appendChild(styleEl);

    const appRoot = document.createElement('div');
    appRoot.id = 'app-root';
    appRoot.innerHTML = `
        <div class="row" id="nav-bar">
            <button id="tab-order" type="button">Order Desk</button>
            <button id="tab-settings" type="button">Settings</button>
            <button id="open-dialog" type="button">Open Checkout</button>
            <input id="bg-note" type="text" aria-label="Order Note" value="ok" />
            <span id="status-badge" style="padding:4px 8px; background:#686868; color:#767676;">Ready</span>
        </div>

        <div id="order-panel" class="panel">
            <div class="row">
                <label for="qty">Quantity</label>
                <input id="qty" type="number" aria-label="Quantity" value="2" />
                <label for="discount">Discount</label>
                <input id="discount" type="number" aria-label="Discount" value="10" />
                <button id="apply-order" type="button">Apply Order</button>
                <span id="order-total-label">Total: 18</span>
            </div>
            <div class="row">
                <button id="unlock-adv" type="button">Unlock Advanced</button>
                <button id="run-legacy" type="button" class="hidden">Run Legacy Hook</button>
                <button id="spawn-float" type="button">Spawn Floating Crate</button>
            </div>
        </div>

        <div id="settings-panel" class="panel hidden">
            <div class="row">
                <button id="icon-btn" type="button" style="min-width:36px;"></button>
                <input id="faint-input" type="text" aria-label="Faint Token" value="abc"
                       style="background:#252528; border:1px solid #26262a; color:#f0f3f8;" />
                <button id="test-alarm" type="button">Test Alarm</button>
            </div>
        </div>

        <div id="checkout-dialog" role="dialog" aria-modal="true" class="hidden">
            <div style="margin-bottom:8px; color:#f0f3f8;">Confirm Checkout</div>
            <button id="close-dialog" type="button">Close Checkout</button>
        </div>

        <canvas id="scene-canvas" width="256" height="192" style="width:256px; height:192px; display:block;"></canvas>
    `;
    document.body.appendChild(appRoot);
    flush();

    const canvas = document.getElementById('scene-canvas');
    const scene = canvas.getContext('scene');
    if (!scene) {
        missingGpuContext('scene');
        return;
    }

    // Build a clean 3D scene with a ground floor and grounded pedestal box
    scene.setCamera({ fov: 45, near: 0.1, far: 100, position: [0, 3.0, 7.5], target: [0, 0.8, 0], up: [0, 1, 0] });
    const dirLight = scene.createLight({ kind: 'directional', direction: [-0.4, -1.0, -0.5], color: '#fffaf0', intensity: 2.6 });
    const ground = scene.createMesh({
        mesh: Mesh.box(12, 0.2, 12),
        name: 'ground_floor',
        position: [0, -0.1, 0],
        color: [0.32, 0.36, 0.42, 1.0],
        roughness: 0.85,
    });
    const crateMesh = scene.createMesh({
        mesh: Mesh.box(1.0, 1.0, 1.0),
        name: 'cargo_crate',
        position: [0, 0.5, 0],
        color: [0.78, 0.42, 0.22, 1.0],
        roughness: 0.6,
    });
    assert(dirLight && ground && crateMesh, '3D scene setup failed');
    flush();

    // App state & defect flags (Stage B: all bugs active; Stage C: all bugs remediated)
    const appState = {
        fixedMode: false,
        orderTotal: 18,
        advUnlocked: false,
        floatingSpawned: false,
    };

    const orderPanel = document.getElementById('order-panel');
    const settingsPanel = document.getElementById('settings-panel');
    const dialogEl = document.getElementById('checkout-dialog');
    const bgNote = document.getElementById('bg-note');
    const qtyEl = document.getElementById('qty');
    const discEl = document.getElementById('discount');
    const totalLbl = document.getElementById('order-total-label');
    const runLegacyBtn = document.getElementById('run-legacy');
    const closeDialogBtn = document.getElementById('close-dialog');

    const computeOrderTotal = (qty, discountPct) => {
        const gross = qty * 10;
        if (appState.fixedMode) {
            const clampedPct = Math.max(0, Math.min(100, discountPct));
            return Math.max(0, gross - Math.floor((gross * clampedPct) / 100));
        }
        const extraPenalty = (qty >= 12 && discountPct >= 85) ? 200 : 0;
        return gross - Math.floor((gross * discountPct) / 100) - extraPenalty;
    };

    const playAlarm = () => {
        const sr = audioCtx.sampleRate || 48000;
        const len = Math.floor(sr * 0.18);
        const buf = audioCtx.createBuffer(1, len, sr);
        const ch = buf.getChannelData(0);
        for (let i = 0; i < len; i++) {
            const t = i / sr;
            if (appState.fixedMode) {
                ch[i] = 0.18 * Math.sin(2 * Math.PI * 520 * t) * Math.exp(-t * 14);
            } else {
                // Deliberate DC bias + heavy +14 dB overload into master limiter
                ch[i] = 0.45 + 3.5 * Math.sin(2 * Math.PI * 880 * t);
            }
        }
        const src = audioCtx.createBufferSource();
        src.buffer = buf;
        src.connect(audioCtx.destination);
        src.start(0);
    };

    document.getElementById('tab-order').addEventListener('click', () => {
        orderPanel.className = 'panel';
        settingsPanel.className = 'panel hidden';
    });
    document.getElementById('tab-settings').addEventListener('click', () => {
        orderPanel.className = 'panel hidden';
        settingsPanel.className = 'panel';
    });
    document.getElementById('open-dialog').addEventListener('click', () => {
        dialogEl.className = '';
        if (appState.fixedMode) {
            closeDialogBtn.focus();
        } else {
            // Bug: leaves focus trapped outside modal dialog on main-scope input!
            bgNote.focus();
        }
    });
    closeDialogBtn.addEventListener('click', () => {
        dialogEl.className = 'hidden';
    });
    document.getElementById('apply-order').addEventListener('click', () => {
        const q = parseInt(qtyEl.value, 10) || 0;
        const d = parseInt(discEl.value, 10) || 0;
        appState.orderTotal = computeOrderTotal(q, d);
        totalLbl.textContent = 'Total: ' + appState.orderTotal;
    });
    document.getElementById('unlock-adv').addEventListener('click', () => {
        appState.advUnlocked = true;
        runLegacyBtn.className = '';
    });
    runLegacyBtn.addEventListener('click', () => {
        if (!appState.fixedMode) {
            setTimeout(() => {
                throw new TypeError('legacy hook dereferenced null payload');
            }, 0);
            Promise.reject(new Error('legacy async hook unhandled rejection'));
        }
    });
    document.getElementById('spawn-float').addEventListener('click', () => {
        appState.floatingSpawned = true;
        if (appState.fixedMode) {
            crateMesh.position = [0, 0.5, 0];
        } else {
            // Bug: lifts crate 1.4m above the ground -> caught by bro.eye.scene 'floating'
            crateMesh.position = [0, 1.9, 0];
        }
    });
    document.getElementById('test-alarm').addEventListener('click', () => {
        playAlarm();
    });

    const resetApp = () => {
        orderPanel.className = 'panel';
        settingsPanel.className = 'panel hidden';
        dialogEl.className = 'hidden';
        runLegacyBtn.className = 'hidden';
        qtyEl.value = '2';
        discEl.value = '10';
        appState.orderTotal = 18;
        appState.advUnlocked = false;
        appState.floatingSpawned = false;
        totalLbl.textContent = 'Total: 18';
        crateMesh.position = [0, 0.5, 0];
        if (document.activeElement && document.activeElement.blur) document.activeElement.blur();
    };
    resetApp();
    flush();

    const sheetPath = '/tmp/bro_verify_sheet.png';
    const specPath = '/tmp/bro_verify_spec.png';
    try { fs.unlinkSync(sheetPath); } catch (_) {}
    try { fs.unlinkSync(specPath); } catch (_) {}

    const rep = bro.verify.run({
        strategy: 'mcts',
        maxSteps: 80,
        mctsIterations: 6,
        rolloutDepth: 3,
        // maxSteps, not the clock, ends the run, so the seeded walk reaches the
        // same states on a software GPU (lavapipe stopped at 51 of 80 in 45 s).
        budgetMs: 200000,
        seed: 0x1337,
        reset: resetApp,
        shrink: true,
        maxShrinkTrials: 32,
        minContrast: 4.5,
        minApca: 45,
        minUiContrast: 3.0,
        maxDcOffset: 0.03,
        maxLimiterReductionDb: -3.0,
        extractState: () => ({
            orderTotal: appState.orderTotal,
            advUnlocked: appState.advUnlocked,
            floatingSpawned: appState.floatingSpawned,
        }),
        invariants: [
            { name: 'order_total_non_negative', check: (s) => s.orderTotal >= 0 },
        ],
        formal: [
            {
                name: 'pricing_non_negative',
                fn: buggyPricingInvariant,
                bounds: { qty: [1, 30], discountPct: [0, 100] },
                controls: ['#qty', '#discount'],
                submit: '#apply-order',
            },
        ],
        theme: {
            background: '#1e1e22',
            foreground: '#38383d',
        },
        sheetPath,
        audioSpectrogramPath: specPath,
    });

    console.log('Stage B Verifier Report:', JSON.stringify({
        ok: rep.ok,
        score: rep.score,
        statesVisited: rep.statesVisited,
        transitionsRun: rep.transitionsRun,
        controlCoverage: Number(rep.controlCoverage.toFixed(2)),
        errorCount: rep.errorCount,
        warningCount: rep.warningCount,
        categories: rep.categories,
        formalProofs: rep.formalProofs.map(p => ({
            name: p.name, status: p.status, proven: p.proven,
            injectedIntoUi: p.injectedIntoUi, uiConfirmed: p.uiConfirmed,
            witnessArgs: p.witnessArgs,
        })),
        issueKinds: rep.issues.map(i => `${i.category}:${i.kind}(${i.minimalTrace.length}/${i.trace.length})`),
        sheetPath: rep.sheetPath,
        audioSpectrogramPath: rep.audioSpectrogramPath,
    }));

    assert(rep.ok === false && rep.errorCount >= 6, `expected >=6 errors across pillars, got ${rep.errorCount}`);
    assert(rep.statesVisited >= 4, `expected >=4 unique states visited, got ${rep.statesVisited}`);
    assert(rep.controlCoverage >= 0.6, `expected >=0.6 control coverage, got ${rep.controlCoverage}`);

    const findIssue = (cat, kind) => rep.issues.find(i => i.category === cat && i.kind === kind);

    // 1. eye (2D text contrast + bro.themes Oklch suggestedHex + 3D floating mesh)
    const contrastIss = findIssue('eye', 'text-contrast');
    assert(contrastIss && contrastIss.suggestedHex, `expected eye:text-contrast with suggestedHex, got ${JSON.stringify(contrastIss)}`);
    assert(bro.themes.contrast(contrastIss.suggestedHex, contrastIss.bgHex) >= 4.45,
        `suggestedHex ${contrastIss.suggestedHex} on ${contrastIss.bgHex} did not meet WCAG AA`);
    const floatIss = findIssue('eye', 'floating');
    assert(floatIss, 'expected automatic 3D SceneGraph eye:floating defect');

    // 2. a11y (unnamed icon button + modal dialog focus escape)
    const unnamedIss = findIssue('a11y', 'unnamed-control');
    assert(unnamedIss, 'expected a11y:unnamed-control on icon-btn');
    const dialogEscIss = findIssue('a11y', 'dialog-focus-escape');
    assert(dialogEscIss, 'expected a11y:dialog-focus-escape on checkout dialog');

    // 3. themes (control-surface-contrast + theme-contrast with valid suggestedHex)
    const surfaceIss = findIssue('themes', 'control-surface-contrast');
    assert(surfaceIss && surfaceIss.suggestedHex, 'expected themes:control-surface-contrast with suggestedHex');
    assert(bro.themes.contrast(surfaceIss.suggestedHex, surfaceIss.bgHex) >= 2.95,
        `control suggestedHex ${surfaceIss.suggestedHex} on ${surfaceIss.bgHex} did not meet WCAG 3:1`);
    const themeIss = findIssue('themes', 'theme-contrast');
    assert(themeIss && themeIss.suggestedHex, 'expected themes:theme-contrast with suggestedHex');

    // 4. ear (audio-clip / audio-dc-offset from Alarm button)
    const earIss = rep.issues.find(i => i.category === 'ear' && (i.kind === 'audio-clip' || i.kind === 'audio-dc-offset'));
    assert(earIss, `expected ear audio-clip or audio-dc-offset issue, got ${JSON.stringify(rep.issues.filter(i => i.category === 'ear'))}`);

    // 5. runtime (uncaught-error + unhandled-rejection caught cleanly without failing headless!)
    const uncaughtIss = findIssue('runtime', 'uncaught-error');
    const rejIss = findIssue('runtime', 'unhandled-rejection');
    assert(uncaughtIss, 'expected runtime:uncaught-error from legacy hook');
    assert(rejIss, 'expected runtime:unhandled-rejection from legacy hook');
    assert(uncaughtIss.minimalTrace.length >= 1 && uncaughtIss.minimalTrace.length <= 2,
        `expected ddmin to shrink legacy hook trace to <=2 steps, got ${JSON.stringify(uncaughtIss.minimalTrace)}`);
    assert(uncaughtIss.reproducer && uncaughtIss.reproducer.ctlBatch.length > 0, 'expected ctlBatch reproducer');

    // 6. formal (SMT counterexample injected straight into live UI & confirmed concrete invariant failure!)
    assert(rep.formalProofs[0].injectedIntoUi === true && rep.formalProofs[0].uiConfirmed === true,
        `expected SMT counterexample injected & confirmed in live UI: ${JSON.stringify(rep.formalProofs[0])}`);
    const invIss = findIssue('formal', 'invariant-violation');
    assert(invIss, 'expected formal:invariant-violation confirmed after SMT counterexample UI injection');

    // 7. Diagnostic PNG contact sheet & spectrogram verification
    assert(rep.sheetPath === sheetPath && fs.existsSync(sheetPath), 'expected contact sheet PNG on disk');
    const sheetM = bro.eye.measure(sheetPath);
    assert(sheetM.width > 100 && sheetM.height > 100, `invalid sheet dimensions ${sheetM.width}x${sheetM.height}`);
    assert(rep.audioSpectrogramPath === specPath && fs.existsSync(specPath), 'expected spectrogram PNG on disk');
    const specM = bro.eye.measure(specPath);
    assert(specM.width > 100 && specM.height > 100, `invalid spectrogram dimensions ${specM.width}x${specM.height}`);

    try { fs.unlinkSync(sheetPath); } catch (_) {}
    try { fs.unlinkSync(specPath); } catch (_) {}

    // ── Stage C: Closed-Loop Remediation, Formal UNSAT Proof & bro.ctl verify ─
    appState.fixedMode = true;
    resetApp();
    // Apply verifier's own bro.themes Oklch suggestedHex repairs & a11y fixes!
    document.getElementById('status-badge').style.color = contrastIss.suggestedHex;
    document.getElementById('faint-input').style.borderColor = surfaceIss.suggestedHex;
    document.getElementById('icon-btn').setAttribute('aria-label', 'Reset Preferences');
    document.getElementById('icon-btn').textContent = 'Reset';
    flush();

    function fixedPricingInvariant(qty, discountPct) {
        const gross = qty * 10;
        const clamped = discountPct < 0 ? 0 : (discountPct > 100 ? 100 : discountPct);
        const total = gross - ((Math.imul(gross, clamped) / 100) | 0);
        return total >= 0;
    }

    const cleanRep = bro.verify.run({
        strategy: 'mcts',
        maxSteps: 28,
        mctsIterations: 8,
        rolloutDepth: 2,
        seed: 0x4242,
        reset: resetApp,
        restoreInitialOnExit: true,
        minContrast: 4.5,
        minApca: 45,
        minUiContrast: 3.0,
        maxDcOffset: 0.03,
        maxLimiterReductionDb: -3.0,
        extractState: () => ({ orderTotal: appState.orderTotal }),
        invariants: [
            { name: 'order_total_non_negative', check: (s) => s.orderTotal >= 0 },
        ],
        formal: [
            {
                name: 'pricing_non_negative_fixed',
                fn: fixedPricingInvariant,
                bounds: { qty: [1, 30], discountPct: [0, 100] },
                controls: ['#qty', '#discount'],
                submit: '#apply-order',
            },
        ],
        theme: {
            background: '#1e1e22',
            foreground: themeIss.suggestedHex,
        },
    });

    console.log('Stage C Clean Report:', JSON.stringify({
        ok: cleanRep.ok,
        score: cleanRep.score,
        statesVisited: cleanRep.statesVisited,
        transitionsRun: cleanRep.transitionsRun,
        errorCount: cleanRep.errorCount,
        warningCount: cleanRep.warningCount,
        formalProofs: cleanRep.formalProofs.map(p => ({ name: p.name, status: p.status, proven: p.proven })),
        issues: cleanRep.issues.map(i => `${i.category}:${i.kind}:${i.severity}:${i.message}`),
    }));

    assert(cleanRep.ok === true && cleanRep.errorCount === 0,
        `expected clean remediated app ok:true / 0 errors, got ${JSON.stringify(cleanRep.issues)}`);
    assert(cleanRep.formalProofs[0].proven === true && cleanRep.formalProofs[0].status === 'PROVEN',
        `expected fixed pricing invariant PROVEN (UNSAT), got ${JSON.stringify(cleanRep.formalProofs[0])}`);

    // Verify the `bro-ctl verify --json` agent-control command in-process!
    const ctlPromise = bro.ctl.call(['verify', '--steps=10', '--strategy=coverage', '--json']);
    for (let i = 0; i < 6; i++) {
        advanceTime(16);
        flush();
    }
    const ctlRaw = await ctlPromise;
    const ctlRep = JSON.parse(ctlRaw);
    assert(ctlRep.ok === true && ctlRep.errorCount === 0,
        `expected bro.ctl verify --json ok:true, got ${ctlRaw}`);

    audioCtx.close();
    console.log('PASS test_autonomous_perceptual_formal_verifier');
})();
