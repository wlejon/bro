// Headless verification test for M27 agent-facing formal verification APIs:
//   - bro.verify.formal (structured counterexamples + SMT certificates)
//   - bro.verify.verifyLowering (JS -> Bronze IL -> Brass MIR TV + proof bundle export)
//   - bro.verify.verifyBundle (zero-SAT cryptographic manifest/SHA-256/LRAT verifier)
//   - bro.verify.verifyFrameGraph (Vulkan 3D SceneFrameGraph hazard verifier)
//
// Pass a scratch directory as scriptArgs[0] (or use --sandbox-check to test EACCES without --grant files).

const fs = require('fs');
const path = require('path');

const sandboxCheck = typeof scriptArgs !== 'undefined' && scriptArgs.includes('--sandbox-check');
const scratchBase = (typeof scriptArgs !== 'undefined' && scriptArgs.length > 0 && !scriptArgs[0].startsWith('--'))
    ? scriptArgs[0]
    : '/tmp/bro_verify_formal_apis_test';

/// Makes a symbolic link. False where Windows lets only an administrator make one: what needs it is left out, and said.
function canLink(target, at) {
    try {
        fs.symlinkSync(target, at);
        return true;
    } catch (e) {
        if (process.platform !== 'win32' || !/privilege/.test(e.message)) throw e;
        console.log(`NOT CHECKED: ${path.basename(path.dirname(at))}, no privilege to make symbolic links`);
        return false;
    }
}

function expect(cond, msg, details) {
    if (!cond) {
        const cex = Object.assign({ kind: 'formal-api-failure', summary: msg }, details || {});
        console.error('FORMAL_COUNTEREXAMPLE_JSON: ' + JSON.stringify(cex));
        throw new Error('ASSERT FAILED: ' + msg);
    }
}

if (sandboxCheck) {
    // Verify that without `--grant files`, filesystem-touching formal APIs throw EACCES:
    //   - writes outside the app's own folders and temp directory are refused;
    //   - reads inside $HOME outside the app's own folders are refused.
    const os = require('os');
    const homeDenied = path.join(os.homedir(), '.bro_verify_sandbox_denied_never_created');
    let threwWrite = false;
    try {
        bro.verify.verifyLowering('function id(x) { return (x | 0); }', {
            emitBundleDir: homeDenied + '_write',
        });
    } catch (e) {
        threwWrite = (e && e.code === 'EACCES');
    }
    expect(threwWrite, 'verifyLowering(emitBundleDir) must throw EACCES without files grant');

    let threwRead = false;
    try {
        bro.verify.verifyBundle(homeDenied + '_read');
    } catch (e) {
        threwRead = (e && e.code === 'EACCES');
    }
    expect(threwRead, 'verifyBundle(dir) must throw EACCES without files grant');
    // Verify symlink inside temp directory cannot bypass sandbox write gate.
    const symDir = path.join(scratchBase, 'sandbox_symlink_dir');
    fs.mkdirSync(symDir, { recursive: true });
    const symTarget = homeDenied + '_sym_victim';
    const symNames = [
        '0_bronze_il_pass_clamp_mix_il_pass_mismatch.cnf',
        '1_bronze_il_to_brass_mir_clamp_mix_il_mir_mismatch.cnf',
    ];
    if (symNames.every((nm) => {
        const p = path.join(symDir, nm);
        try { fs.unlinkSync(p); } catch (_) {}
        return canLink(symTarget, p);
    })) {
        let blockedSym = false;
        try {
            const sr = bro.verify.verifyLowering(
                'function clamp_mix(a, b) { const x = a | 0; const y = b | 0; return x < y ? ((x + y) | 0) : ((x ^ (y >>> 1)) | 0); }',
                { mirOpts: true, emitBundleDir: symDir }
            );
            blockedSym = (sr.ok === false);
        } catch (e) {
            blockedSym = (e && e.code === 'EACCES');
        }
        expect(blockedSym, 'symlink inside temp emitBundleDir must be blocked without files grant');
    }

    let threwKernelWrite = false;
    try {
        bro.verify.verifyKernel(
            '@kernel @grid(1) fn id_k(g: grid1d, a: read_store<f32, 1>, o: write_store<f32, 1>) { let i: i32 = g.x(); o[i] = a[i]; }',
            { emitBundleDir: homeDenied + '_kernel_write' }
        );
    } catch (e) {
        threwKernelWrite = (e && e.code === 'EACCES');
    }
    expect(threwKernelWrite, 'verifyKernel(emitBundleDir) must throw EACCES without files grant');

    console.log('PASS sandbox EACCES checks');
} else {
    // ── 1. bro.verify.formal: proven cert + structured counterexample ────────
    const provenRep = bro.verify.formal({
        name: 'linear_cancel',
        fn: (a, b) => ((a + b) - b) === a,
        bounds: { a: [-1000, 1000], b: [-1000, 1000] },
    });
    expect(provenRep.ok === true, 'expected provenRep.ok === true, got: ' + JSON.stringify(provenRep));
    expect(provenRep.proofs.length === 1, 'expected 1 proof');
    expect(provenRep.proofs[0].status === 'PROVEN', 'expected PROVEN status');
    expect(provenRep.proofs[0].proven === true, 'expected proven === true');
    expect(provenRep.proofs[0].smtCertified === true, 'expected smtCertified === true');
    expect(typeof provenRep.proofs[0].certKind === 'string' && provenRep.proofs[0].certKind.length > 0,
           'expected non-empty certKind');
    expect(provenRep.proofs[0].counterexample === undefined, 'PROVEN must not carry counterexample');

    const failPred = (qty, discount) => (qty * 10 - discount * 2) >= 0;
    const cexRep = bro.verify.formal({
        name: 'pricing_bounds',
        fn: failPred,
        bounds: { qty: [1, 50], discount: [0, 100] },
    });
    expect(cexRep.ok === false, 'expected cexRep.ok === false');
    expect(cexRep.proofs[0].status === 'COUNTEREXAMPLE', 'expected COUNTEREXAMPLE status');
    expect(cexRep.proofs[0].counterexample !== undefined, 'expected structured counterexample object');
    const cex = cexRep.proofs[0].counterexample;
    expect(Array.isArray(cex.args) && cex.args.length === 2, 'expected 2 counterexample args');
    expect(typeof cex.bindings.qty === 'number' && typeof cex.bindings.discount === 'number',
           'expected named counterexample bindings');
    expect(typeof cex.summary === 'string' && cex.summary.includes('qty=') && cex.summary.includes('discount='),
           'expected readable counterexample summary');
    expect(cex.bindings.qty >= 1 && cex.bindings.qty <= 50, 'counterexample qty inside bounds');
    expect(cex.bindings.discount >= 0 && cex.bindings.discount <= 100, 'counterexample discount inside bounds');
    expect(failPred(cex.bindings.qty, cex.bindings.discount) === false,
           'counterexample must genuinely falsify the JS predicate');
    expect(cex.args !== cexRep.proofs[0].witnessArgs && cex.bindings !== cexRep.proofs[0].witnessObject,
           'counterexample args/bindings must not alias witnessArgs/witnessObject');

    // ── 2. bro.verify.verifyLowering + proof bundle export ───────────────────
    const bundleDir = path.join(scratchBase, 'lowering_bundle');
    fs.mkdirSync(bundleDir, { recursive: true });

    const multiSrc = `
function clamp_mix(a, b) {
    const x = a | 0;
    const y = b | 0;
    return x < y ? ((x + y) | 0) : ((x ^ (y >>> 1)) | 0);
}
function scaled_diff(a, b) {
    const x = a | 0;
    const y = b | 0;
    return ((x - y) * 3) | 0;
}
`;
    const lowRep = bro.verify.verifyLowering(multiSrc, {
        mirOpts: true,
        domainMin: -10000,
        domainMax: 10000,
        emitBundleDir: bundleDir,
    });
    expect(lowRep.ok === true, 'verifyLowering failed: ' + (lowRep.error || JSON.stringify(lowRep)));
    expect(lowRep.functionsChecked === 2, 'expected 2 functions checked');
    expect(lowRep.functionsCertified === 2, 'expected 2 functions certified');
    expect(lowRep.bundleDir === bundleDir, 'expected bundleDir echoed');
    expect(lowRep.bundleEntries >= 4, 'expected >= 4 exported VCs');
    for (const f of lowRep.functions) {
        expect(f.ok === true, 'function ' + f.name + ' not ok: ' + f.diagnostic);
        expect(f.ilPassStatus === 'ProvenEquivalent' && f.ilPassRechecked === true, 'ilPass not rechecked');
        expect(f.ilMirStatus === 'ProvenEquivalent' && f.ilMirRechecked === true, 'ilMir not rechecked');
    }

    // 2b. 3-stage verifyJsAst: true (JS-AST -> Bronze IL -> Opt IL -> Brass MIR) + bundle check
    const jsAstBundleDir = path.join(scratchBase, 'js_ast_lowering_bundle');
    fs.mkdirSync(jsAstBundleDir, { recursive: true });
    const jsAstRep = bro.verify.verifyLowering(multiSrc, {
        verifyJsAst: true,
        mirOpts: true,
        domainMin: -10000,
        domainMax: 10000,
        emitBundleDir: jsAstBundleDir,
    });
    expect(jsAstRep.ok === true && jsAstRep.verifyJsAst === true,
           'verifyLowering(verifyJsAst: true) failed: ' + (jsAstRep.error || JSON.stringify(jsAstRep)));
    expect(jsAstRep.functionsCertified === 2, 'expected 2 functions certified with verifyJsAst');
    for (const f of jsAstRep.functions) {
        expect(f.jsToIlStatus === 'ProvenEquivalent' && f.jsToIlRechecked === true,
               'jsToIl not proven/rechecked for ' + f.name + ': ' + JSON.stringify(f));
    }
    const jsAstBun = bro.verify.verifyBundle(jsAstBundleDir);
    expect(jsAstBun.ok === true && jsAstBun.entriesVerified === jsAstRep.bundleEntries,
           'verifyBundle on 3-stage JS-AST bundle failed: ' + JSON.stringify(jsAstBun));
    expect(jsAstBun.entries.some((e) => e.stage === 'js_ast_to_bronze_il'),
           'expected js_ast_to_bronze_il stage in 3-stage proof bundle');
    expect(jsAstBun.entries.some((e) => e.stage === 'bronze_il_pass'),
           'expected bronze_il_pass stage in 3-stage proof bundle');
    expect(jsAstBun.entries.some((e) => e.stage === 'bronze_il_to_brass_mir'),
           'expected bronze_il_to_brass_mir stage in 3-stage proof bundle');

    // Negative TDZ JS source with verifyJsAst: true must fail closed as Unsupported
    const tdzRep = bro.verify.verifyLowering(
        'function tdz_bad(a) { let x = a | 0; { let x = x + 1; return x; } }',
        { verifyJsAst: true }
    );
    expect(tdzRep.ok === false && tdzRep.functions.length === 1 &&
           tdzRep.functions[0].jsToIlStatus === 'Unsupported',
           'TDZ source must fail closed under verifyJsAst: true, got: ' + JSON.stringify(tdzRep));

    // Function filter + direct JS Function inputs (named, arrow, anonymous) with verifyJsAst: true
    const fnObjRep = bro.verify.verifyLowering(function abs32(x) {
        const v = x | 0;
        return v < 0 ? ((-v) | 0) : v;
    }, { verifyJsAst: true, mirOpts: true });
    expect(fnObjRep.ok === true && fnObjRep.functionsCertified === 1 &&
           fnObjRep.functions[0].jsToIlStatus === 'ProvenEquivalent' &&
           fnObjRep.functions[0].jsToIlRechecked === true,
           'Named Function verifyLowering(verifyJsAst: true) failed: ' + JSON.stringify(fnObjRep));

    const arrowRep = bro.verify.verifyLowering((x) => ((x | 0) + 1) | 0, { verifyJsAst: true, mirOpts: true });
    expect(arrowRep.ok === true && arrowRep.functionsCertified === 1 &&
           arrowRep.functions[0].jsToIlStatus === 'ProvenEquivalent' &&
           arrowRep.functions[0].jsToIlRechecked === true,
           'Arrow Function verifyLowering(verifyJsAst: true) failed: ' + JSON.stringify(arrowRep));

    const anonRep = bro.verify.verifyLowering(function(x) { return ((x | 0) + 1) | 0; }, { verifyJsAst: true, mirOpts: true });
    expect(anonRep.ok === true && anonRep.functionsCertified === 1 &&
           anonRep.functions[0].jsToIlStatus === 'ProvenEquivalent' &&
           anonRep.functions[0].jsToIlRechecked === true,
           'Anonymous Function verifyLowering(verifyJsAst: true) failed: ' + JSON.stringify(anonRep));

    // M34/M36: Pure Math.* intrinsics + pure top-level helper calls via verifyLowering(verifyJsAst: true).
    // 1) Unspecialized Math.clz32/trunc/fround certify across Stage 1+2 while Stage 3 stays Unsupported.
    const mathHelperSrc = `
        function mul_mix(x, y) {
            return Math.imul(x | 0, y | 0);
        }
        function math_and_helper(a, b) {
            const p = mul_mix(a, b);
            const c = Math.clz32(p);
            const m = Math.max(Math.min(Math.abs(a), 100), -100);
            return ((p + c) | 0) + Math.trunc(Math.floor(Math.ceil(Math.fround(m))));
        }
    `;
    const mathRep = bro.verify.verifyLowering(mathHelperSrc, {
        fn: 'math_and_helper',
        verifyJsAst: true,
        mirOpts: true,
        domainMin: -500,
        domainMax: 500,
    });
    expect(mathRep.functions.length === 1 &&
           mathRep.functions[0].jsToIlStatus === 'ProvenEquivalent' &&
           mathRep.functions[0].jsToIlRechecked === true &&
           mathRep.functions[0].ilPassStatus === 'ProvenEquivalent' &&
           mathRep.functions[0].ilPassRechecked === true,
           'Math.* + helper verifyLowering(verifyJsAst: true) Stage 1+2 failed: ' + JSON.stringify(mathRep));

    // 2) M36+M40: ALL 11/11 pinned pure Math.{imul,clz32,abs,min,max,floor,ceil,trunc,round,sign,fround}
    //    + pure top-level helper calls certify end-to-end across ALL 3 stages
    //    (JS AST -> Unopt IL -> Opt IL -> Brass MIR) and verify via bro.verify.verifyBundle!
    const m36BundleDir = path.join(scratchBase, 'm36_math_helper_bundle');
    fs.mkdirSync(m36BundleDir, { recursive: true });
    const m36Src = `
        function m36_imul(x, y) {
            return Math.imul(x | 0, y | 0);
        }
        function m36_helper_call(a, b) {
            return (m36_imul(a, b) + m36_imul(b, a)) | 0;
        }
        function m36_clamp_minmax(a) {
            return Math.min(Math.max(Math.abs(a | 0), 0), 100);
        }
        function m36_floor_half(a) {
            return Math.floor((a | 0) * 0.5);
        }
        function m36_ceil_half(b) {
            return Math.ceil((b | 0) * 0.5);
        }
        function m40_clz32_mix(a) {
            return Math.clz32(a | 0);
        }
        function m40_trunc_half(a) {
            return Math.trunc((a | 0) * 0.5);
        }
        function m40_round_half(a) {
            return Math.round((a | 0) * 0.5);
        }
        function m40_sign_half(a) {
            return Math.sign((a | 0) * 0.5);
        }
        function m40_fround_half(a) {
            return Math.fround((a | 0) * 0.5);
        }
    `;
    const m36Rep = bro.verify.verifyLowering(m36Src, {
        verifyJsAst: true,
        mirOpts: true,
        domainMin: -500,
        domainMax: 500,
        emitBundleDir: m36BundleDir,
    });
    expect(m36Rep.ok === true && m36Rep.functionsChecked === 10 && m36Rep.functionsCertified === 10,
           'M36+M40 full 3-stage 11/11 Math.* + helper verifyLowering failed: ' + JSON.stringify(m36Rep));
    for (const f of m36Rep.functions) {
        expect(f.ok === true &&
               f.jsToIlStatus === 'ProvenEquivalent' && f.jsToIlRechecked === true &&
               f.ilPassStatus === 'ProvenEquivalent' && f.ilPassRechecked === true &&
               f.ilMirStatus === 'ProvenEquivalent' && f.ilMirRechecked === true,
               'M36+M40 3-stage check failed for ' + f.name + ': ' + JSON.stringify(f));
    }
    const m36Bun = bro.verify.verifyBundle(m36BundleDir);
    expect(m36Bun.ok === true && m36Bun.entriesVerified === m36Rep.bundleEntries && m36Bun.lratEntries >= 8,
           'M36+M40 verifyBundle failed: ' + JSON.stringify(m36Bun));
    for (const wantFn of ['m36_helper_call', 'm36_clamp_minmax', 'm40_clz32_mix',
                          'm40_trunc_half', 'm40_round_half', 'm40_sign_half', 'm40_fround_half']) {
        expect(m36Bun.entries.some((e) => e.stage === 'bronze_il_to_brass_mir' &&
                                          typeof e.function === 'string' &&
                                          e.function.includes(wantFn)),
               'M36+M40 bundle missing bronze_il_to_brass_mir entry for ' + wantFn);
    }

    // M46: 3-stage certified JS TypedArrays (Int32Array, Uint8Array, Uint32Array, Float32Array)
    //      & bounded loops via bro.verify.verifyLowering + verifyBundle.
    const m46BundleDir = path.join(scratchBase, 'm46_typed_array_bundle');
    fs.mkdirSync(m46BundleDir, { recursive: true });
    const m46Src = `
        function sumI32(arr) {
            let acc = 0;
            for (let i = 0; i < arr.length; i++) {
                acc = (acc + arr[i]) | 0;
            }
            return acc;
        }
        function xorU8(buf, mask) {
            const m = mask & 255;
            for (let i = 0; i < buf.length; i++) {
                buf[i] = buf[i] ^ m;
            }
            return buf[0] + buf[1];
        }
        function axpyF32(dst, src) {
            for (let i = 0; i < dst.length; i++) {
                dst[i] = dst[i] + src[i];
            }
            return dst[0];
        }
    `;
    const m46I32Rep = bro.verify.verifyLowering(m46Src, {
        fn: 'sumI32',
        verifyJsAst: true,
        mirOpts: true,
        loopUnrollBound: 6,
        typedArrays: { arr: { kind: 'Int32Array', length: 4 } },
        emitBundleDir: m46BundleDir,
    });
    expect(m46I32Rep.ok === true && m46I32Rep.functionsCertified === 1,
           'M46 sumI32 verifyLowering failed: ' + JSON.stringify(m46I32Rep));
    const m46Bun = bro.verify.verifyBundle(m46BundleDir);
    expect(m46Bun.ok === true && m46Bun.entriesVerified === m46I32Rep.bundleEntries &&
           m46Bun.entries.some((e) => e.stage === 'js_ast_to_bronze_il') &&
           m46Bun.entries.some((e) => e.stage === 'bronze_il_pass') &&
           m46Bun.entries.some((e) => e.stage === 'bronze_il_to_brass_mir'),
           'M46 verifyBundle failed: ' + JSON.stringify(m46Bun));

    const m46U8Rep = bro.verify.verifyLowering(m46Src, {
        fn: 'xorU8',
        verifyJsAst: true,
        mirOpts: true,
        loopUnrollBound: 6,
        domainMin: 0,
        domainMax: 255,
        typedArrays: { 0: { kind: 'Uint8Array', length: 4 } },
    });
    expect(m46U8Rep.ok === true && m46U8Rep.functionsCertified === 1,
           'M46 xorU8 verifyLowering failed: ' + JSON.stringify(m46U8Rep));

    const m46F32Rep = bro.verify.verifyLowering(m46Src, {
        fn: 'axpyF32',
        verifyJsAst: true,
        mirOpts: true,
        loopUnrollBound: 4,
        typedArrays: {
            dst: { kind: 'Float32Array', length: 2 },
            src: { kind: 'Float32Array', length: 2 },
        },
    });
    expect(m46F32Rep.ok === true && m46F32Rep.functionsCertified === 1,
           'M46 axpyF32 verifyLowering failed: ' + JSON.stringify(m46F32Rep));

    // Negative M46: OOB index must produce Counterexample; unknown param key must fail cleanly.
    const m46OobRep = bro.verify.verifyLowering('function oobRead(a, idx) { return a[idx]; }', {
        verifyJsAst: true,
        domainMin: 0,
        domainMax: 4,
        typedArrays: { a: { kind: 'Int32Array', length: 4 } },
    });
    expect(m46OobRep.ok === false && m46OobRep.functions[0].jsToIlStatus === 'Counterexample',
           'M46 OOB read must report Counterexample, got: ' + JSON.stringify(m46OobRep));
    const m46BadKeyRep = bro.verify.verifyLowering('function f(a) { return a[0]; }', {
        verifyJsAst: true,
        typedArrays: { nonexistent: { kind: 'Int32Array', length: 2 } },
    });
    expect(m46BadKeyRep.ok === false && /does not match/i.test(m46BadKeyRep.functions[0].diagnostic || ''),
           'M46 unknown typedArrays key must fail cleanly, got: ' + JSON.stringify(m46BadKeyRep));

    // Leading-zero numeric keys ("00") must be rejected, and Object.prototype pollution must not satisfy kind/length.
    const m46LeadZeroRep = bro.verify.verifyLowering('function f(a) { return a[0]; }', {
        verifyJsAst: true,
        typedArrays: { '00': { kind: 'Int32Array', length: 2 } },
    });
    expect(m46LeadZeroRep.ok === false && /leading zeros/i.test(m46LeadZeroRep.functions[0].diagnostic || ''),
           'M46 leading-zero key must fail cleanly, got: ' + JSON.stringify(m46LeadZeroRep));

    let protoThrew = false;
    Object.prototype.kind = 'Int32Array';
    try {
        bro.verify.verifyLowering('function f(a) { return a[0]; }', {
            verifyJsAst: true,
            typedArrays: { a: { length: 2 } },
        });
    } catch (e) {
        protoThrew = true;
    } finally {
        delete Object.prototype.kind;
    }
    expect(protoThrew, 'Object.prototype.kind pollution must not satisfy typedArrays entry');

    const missFnRep = bro.verify.verifyLowering(multiSrc, { fn: 'nonexistent_fn' });
    expect(missFnRep.ok === false && typeof missFnRep.error === 'string', 'unknown fn filter should fail');

    // requireLrat: true must reject functions that have any ConstantFalse VC (even when other VCs are LratSatProof).
    const cfFnRep = bro.verify.verifyLowering(multiSrc, { mirOpts: true, requireLrat: true });
    expect(cfFnRep.ok === false && cfFnRep.functions.some((f) => !f.ok && /requireLrat/i.test(f.diagnostic)),
           'requireLrat: true must reject multi-VC function containing ConstantFalse VCs, got: ' + JSON.stringify(cfFnRep));

    // Symlink target inside emitBundleDir must be refused and victim file untouched!
    const victimPath = path.join(scratchBase, 'victim_untouched.txt');
    fs.writeFileSync(victimPath, 'SENTINEL_UNTOUCHED');
    const symBundleDir = path.join(scratchBase, 'symlink_bundle');
    fs.mkdirSync(symBundleDir, { recursive: true });
    const origManifestPre = JSON.parse(fs.readFileSync(path.join(bundleDir, 'manifest.json'), 'utf8'));
    const firstLratPre = origManifestPre.entries.find((e) => e.cert_kind === 'LratSatProof');
    const symCnfPath = path.join(symBundleDir, firstLratPre.cnf_file);
    try { fs.unlinkSync(symCnfPath); } catch (_) {}
    if (canLink(victimPath, symCnfPath)) {
        const symRep = bro.verify.verifyLowering(multiSrc, { mirOpts: true, emitBundleDir: symBundleDir });
        expect(symRep.ok === false && /symbolic link/i.test(symRep.error || symRep.bundleError || ''),
               'symlink in emitBundleDir must fail export: ' + JSON.stringify(symRep));
        expect(fs.readFileSync(victimPath, 'utf8') === 'SENTINEL_UNTOUCHED',
               'symlink victim file must remain untouched!');
        expect(!fs.existsSync(path.join(symBundleDir, 'manifest.json')),
               'failed symlink export must not leave manifest.json behind');
    }

    // ── 3. bro.verify.verifyBundle: valid + tamper / traversal rejections ────
    const bunOk = bro.verify.verifyBundle(bundleDir, { requireLrat: false });
    expect(bunOk.ok === true, 'verifyBundle failed: ' + (bunOk.error || JSON.stringify(bunOk)));
    expect(bunOk.format === 'brass-proof-bundle-v1', 'expected brass-proof-bundle-v1 format');
    expect(bunOk.entriesVerified === lowRep.bundleEntries, 'expected all entries verified');
    expect(bunOk.lratEntries >= 1, 'expected >= 1 LratSatProof entry');
    expect(bunOk.totalProofSteps > 0 && bunOk.totalProofHints > 0, 'expected positive LRAT step/hint counts');
    for (const ent of bunOk.entries) {
        expect(ent.ok === true, 'entry failed: ' + ent.error);
        expect(/^[0-9a-f]{64}$/.test(ent.vcSmt2Sha256), 'invalid vcSmt2Sha256');
        expect(/^[0-9a-f]{64}$/.test(ent.cnfSha256), 'invalid cnfSha256');
    }

    const origManifestText = fs.readFileSync(path.join(bundleDir, 'manifest.json'), 'utf8');
    const manifestObj = JSON.parse(origManifestText);
    const firstEnt = manifestObj.entries.find((e) => e.cert_kind === 'LratSatProof');
    expect(firstEnt !== undefined, 'expected at least one LratSatProof entry in manifest');
    const firstLratIdx = manifestObj.entries.indexOf(firstEnt);

    function makeTempBundle(name, mutator) {
        const d = path.join(scratchBase, name);
        fs.mkdirSync(d, { recursive: true });
        for (const f of fs.readdirSync(bundleDir)) {
            fs.copyFileSync(path.join(bundleDir, f), path.join(d, f));
        }
        mutator(d);
        return d;
    }

    // 3.0 Pure LRAT bundle passes requireLrat: true
    const pureLratDir = makeTempBundle('pure_lrat', (d) => {
        const m = JSON.parse(origManifestText);
        m.entries = m.entries.filter((e) => e.cert_kind === 'LratSatProof');
        fs.writeFileSync(path.join(d, 'manifest.json'), JSON.stringify(m, null, 2));
    });
    const rPureLrat = bro.verify.verifyBundle(pureLratDir, { requireLrat: true });
    expect(rPureLrat.ok === true && rPureLrat.lratEntries >= 1 && rPureLrat.constantFalseEntries === 0,
           'pure LRAT bundle must pass requireLrat: true, got: ' + JSON.stringify(rPureLrat));

    // 3a. Tampered CNF content -> SHA-256 mismatch
    const tamperCnfDir = makeTempBundle('tamper_cnf', (d) => {
        const p = path.join(d, firstEnt.cnf_file);
        fs.writeFileSync(p, fs.readFileSync(p, 'utf8') + '\nc tampered\n');
    });
    const rTamperCnf = bro.verify.verifyBundle(tamperCnfDir);
    expect(rTamperCnf.ok === false && /cnf_sha256 mismatch/i.test(rTamperCnf.error),
           'expected cnf_sha256 mismatch, got: ' + JSON.stringify(rTamperCnf));

    // 3b. Tampered LRAT proof -> LRAT verification failure
    const tamperLratDir = makeTempBundle('tamper_lrat', (d) => {
        const p = path.join(d, firstEnt.lrat_file);
        fs.writeFileSync(p, '999999 0 1 0\n');
    });
    const rTamperLrat = bro.verify.verifyBundle(tamperLratDir);
    expect(rTamperLrat.ok === false, 'expected tampered LRAT to fail');

    // 3c. ConstantFalse downgrade rejected under requireLrat: true
    const cfDir = makeTempBundle('const_false', (d) => {
        const m = JSON.parse(origManifestText);
        m.entries = [{
            stage: 'bronze_il_pass',
            function: 'clamp_mix',
            vc: 'mismatch',
            cert_kind: 'ConstantFalse',
            cnf_file: '',
            lrat_file: '',
            vc_smt2_sha256: firstEnt.vc_smt2_sha256,
            cnf_sha256: '0'.repeat(64),
            proof_steps: 0,
            proof_hints: 0,
        }];
        fs.writeFileSync(path.join(d, 'manifest.json'), JSON.stringify(m, null, 2));
    });
    expect(bro.verify.verifyBundle(cfDir, { requireLrat: false }).ok === true,
           'valid ConstantFalse should pass when requireLrat=false');
    const rCfStrict = bro.verify.verifyBundle(cfDir, { requireLrat: true });
    expect(rCfStrict.ok === false && /ConstantFalse/i.test(rCfStrict.error),
           'ConstantFalse must be rejected when requireLrat=true');

    // 3d. Path traversal & Windows reserved device filename rejected
    const travDir = makeTempBundle('path_traversal', (d) => {
        const m = JSON.parse(origManifestText);
        m.entries[firstLratIdx].cnf_file = '../escape.cnf';
        fs.writeFileSync(path.join(d, 'manifest.json'), JSON.stringify(m, null, 2));
    });
    const rTrav = bro.verify.verifyBundle(travDir);
    expect(rTrav.ok === false && /unsafe/i.test(rTrav.error), 'path traversal must be rejected');

    const dosDir = makeTempBundle('dos_reserved', (d) => {
        const m = JSON.parse(origManifestText);
        m.entries[firstLratIdx].cnf_file = 'CON.cnf';
        fs.writeFileSync(path.join(d, 'manifest.json'), JSON.stringify(m, null, 2));
    });
    const rDos = bro.verify.verifyBundle(dosDir);
    expect(rDos.ok === false && /unsafe/i.test(rDos.error), 'Windows DOS device filename must be rejected');

    // 3e. Unknown extra key in manifest rejected
    const extraKeyDir = makeTempBundle('extra_key', (d) => {
        const m = JSON.parse(origManifestText);
        m.extra = 1;
        fs.writeFileSync(path.join(d, 'manifest.json'), JSON.stringify(m, null, 2));
    });
    const rExtra = bro.verify.verifyBundle(extraKeyDir);
    expect(rExtra.ok === false && /unknown top-level key/i.test(rExtra.error), 'unknown manifest key must fail');

    // 3f. Huge num_vars CNF (with valid matching SHA-256!) reaches parseDimacsCnf and fails cleanly without OOM
    const hugeVarsDir = makeTempBundle('huge_vars', (d) => {
        const crypto = require('crypto');
        const cnfText = 'p cnf 2147483646 1\n1 0\n';
        fs.writeFileSync(path.join(d, firstEnt.cnf_file), cnfText);
        const m = JSON.parse(origManifestText);
        const e0 = Object.assign({}, m.entries[firstLratIdx]);
        e0.cnf_sha256 = crypto.createHash('sha256').update(cnfText).digest('hex');
        m.entries = [e0];
        fs.writeFileSync(path.join(d, 'manifest.json'), JSON.stringify(m, null, 2));
    });
    const rHuge = bro.verify.verifyBundle(hugeVarsDir);
    expect(rHuge.ok === false && /excessive num_vars/i.test(rHuge.error || ''),
           'huge num_vars bundle must hit kMaxBundleVars guard, got: ' + JSON.stringify(rHuge));

    // 3g. Strict TypeError validation on malformed options & inputs
    function expectTypeError(fn, label) {
        let threw = false;
        try { fn(); } catch (e) { threw = (e instanceof TypeError) || /TypeError/i.test(String(e)); }
        expect(threw, 'expected TypeError for ' + label);
    }
    expectTypeError(() => bro.verify.verifyBundle(bundleDir, true), 'verifyBundle(dir, true)');
    expectTypeError(() => bro.verify.verifyBundle(bundleDir, { requireLrat: 1 }), 'verifyBundle requireLrat: 1');
    expectTypeError(() => bro.verify.verifyLowering(multiSrc, true), 'verifyLowering(src, true)');
    expectTypeError(() => bro.verify.verifyLowering(multiSrc, { requireLrat: 1 }), 'verifyLowering requireLrat: 1');
    expectTypeError(() => bro.verify.verifyLowering(multiSrc, { mirOpts: 'true' }), 'verifyLowering mirOpts string');
    expectTypeError(() => bro.verify.verifyLowering(multiSrc, { verifyJsAst: 1 }), 'verifyLowering verifyJsAst number');
    expectTypeError(() => bro.verify.verifyLowering(multiSrc, { fn: '' }), 'verifyLowering empty fn');
    expectTypeError(() => bro.verify.verifyLowering(multiSrc, { emitBundleDir: '' }), 'verifyLowering empty emitBundleDir');
    expectTypeError(() => bro.verify.verifyKernel(123), 'verifyKernel non-string');
    expectTypeError(() => bro.verify.verifyKernel(''), 'verifyKernel empty string');
    expectTypeError(() => bro.verify.verifyKernel('@kernel @grid(1) fn a(g: grid1d) {}', true), 'verifyKernel non-object opts');
    expectTypeError(() => bro.verify.verifyKernel('@kernel @grid(1) fn a(g: grid1d) {}', { verifySpirv: 1 }), 'verifyKernel verifySpirv number');
    expectTypeError(() => bro.verify.verifyKernel('@kernel @grid(1) fn a(g: grid1d) {}', { fn: '' }), 'verifyKernel empty fn');
    expectTypeError(() => bro.verify.verifyKernel('@kernel @grid(1) fn a(g: grid1d) {}', { emitBundleDir: '' }), 'verifyKernel empty emitBundleDir');
    expectTypeError(() => bro.verify.verifyKernel('@kernel @grid(1) fn a(g: grid1d) {}', { verifySpirv: false, emitBundleDir: bundleDir }),
                    'verifyKernel verifySpirv=false with emitBundleDir');
    expectTypeError(() => bro.verify.verifyKernel('@kernel @grid(1) fn a(g: grid1d) {}', { verifySpirv: false, requireLrat: true }),
                    'verifyKernel verifySpirv=false with requireLrat');
    expectTypeError(() => bro.verify.verifyFrameGraph({ length: 1 }), 'verifyFrameGraph non-array passes');
    expectTypeError(() => bro.verify.verifyFrameGraph([null]), 'verifyFrameGraph null pass');
    expectTypeError(() => bro.verify.verifyFrameGraph([{ name: 'p', uses: { image: 'a', access: 'sampled' } }]),
                    'verifyFrameGraph non-array uses');
    expectTypeError(() => bro.verify.verifyFrameGraph([{ name: 'p', hdr: 'hdr' }]), 'verifyFrameGraph string hdr');
    expectTypeError(() => bro.verify.verifyFrameGraph([{ name: 'p' }], { emitSameLayoutBarriers: 0 }),
                    'verifyFrameGraph numeric emitSameLayoutBarriers');

    // ── 4. bro.verify.verifyFrameGraph: valid 3D schedule + all hazards ──────
    const fgCfg = {
        msaa: true,
        asyncComputeActive: true,
        hdr: 'hdr',
        hdrMsaa: 'hdrMsaa',
        depth: 'depth',
        depthMsaa: 'depthMsaa',
        gbuffer: ['gb0', 'gb1'],
        gbufferMsaa: ['gb0Msaa', 'gb1Msaa'],
        externallyInitialized: ['history'],
    };
    const validPasses = [
        { name: 'Shadow', uses: [{ image: 'shadow', access: 'depthTarget' }] },
        {
            name: 'GBuffer',
            hdr: { gbuffer: true },
            readsCompute: true,
            consumesComputeOutput: true,
            uses: [{ image: 'shadow', access: 'sampled' }],
        },
        {
            name: 'DeferredLight',
            hdr: { gbuffer: false, readOnlyDepth: false },
            uses: [
                { image: 'gb0', access: 'sampled' },
                { image: 'gb1', access: 'sampled' },
                { image: 'shadow', access: 'sampled' },
            ],
        },
        {
            name: 'Transparent',
            hdr: { gbuffer: false, readOnlyDepth: true },
            uses: [{ image: 'history', access: 'sampled' }],
        },
        {
            name: 'PostFx',
            uses: [
                { image: 'hdr', access: 'sampled' },
                { image: 'out', access: 'colorTarget' },
            ],
        },
        {
            name: 'Overlay',
            uses: [{ image: 'out', access: 'colorTarget' }],
        },
    ];
    const fgValid = bro.verify.verifyFrameGraph(validPasses, fgCfg);
    expect(fgValid.ok === true, 'valid frame graph failed: ' + JSON.stringify(fgValid));
    expect(fgValid.passesVerified === validPasses.length, 'passesVerified mismatch');
    expect(fgValid.hazards.length === 0, 'expected zero hazards on valid schedule');
    expect(fgValid.layoutTransitions > 0, 'expected layoutTransitions > 0');
    expect(fgValid.sameLayoutBarriers >= 1, 'expected sameLayoutBarriers >= 1 (PostFx -> Overlay)');
    expect(fgValid.scopeOpens === 3 && fgValid.scopeCloses === 3, 'expected 3 balanced HdrScopes');

    // 4a. Intra-pass conflict
    const fgIntra = bro.verify.verifyFrameGraph([
        {
            name: 'BadConflict',
            uses: [
                { image: 'tex', access: 'colorTarget' },
                { image: 'tex', access: 'sampled' },
            ],
        },
    ]);
    expect(fgIntra.ok === false && fgIntra.hazards.some((h) => h.kind === 'intra-pass-conflict' && h.image === 'tex'),
           'expected intra-pass-conflict');

    // 4b. HdrScope feedback loop
    const fgFeedback = bro.verify.verifyFrameGraph([
        { name: 'Init', hdr: true },
        { name: 'SelfSample', hdr: true, uses: [{ image: 'hdr', access: 'sampled' }] },
    ], { hdr: 'hdr', depth: 'depth' });
    expect(fgFeedback.ok === false && fgFeedback.hazards.some((h) => h.kind === 'hdr-scope-feedback'),
           'expected hdr-scope-feedback');

    // 4c. Layout mismatch with read-only depth scope
    const fgLayout = bro.verify.verifyFrameGraph([
        { name: 'Init', hdr: true },
        { name: 'BadDepthWrite', hdr: { readOnlyDepth: true }, uses: [{ image: 'depth', access: 'depthTarget' }] },
    ], { hdr: 'hdr', depth: 'depth' });
    expect(fgLayout.ok === false && fgLayout.hazards.some((h) => h.kind === 'layout-mismatch'),
           'expected layout-mismatch');

    // 4d. Uninitialized read
    const fgUninit = bro.verify.verifyFrameGraph([
        { name: 'ReadUndef', uses: [{ image: 'uninitTex', access: 'sampled' }] },
    ]);
    expect(fgUninit.ok === false && fgUninit.hazards.some((h) => h.kind === 'uninitialized-read' && h.image === 'uninitTex'),
           'expected uninitialized-read');

    // 4e. Missing same-layout barrier (fault injection)
    const fgBarrier = bro.verify.verifyFrameGraph([
        { name: 'WriteStorage', uses: [{ image: 'img', access: 'storage' }] },
        { name: 'ReadStorage', uses: [{ image: 'img', access: 'storage' }] },
    ], { emitSameLayoutBarriers: false });
    expect(fgBarrier.ok === false && fgBarrier.hazards.some((h) => h.kind === 'missing-same-layout-barrier'),
           'expected missing-same-layout-barrier');

    // 4f. Async-compute join hazard
    const fgAsync = bro.verify.verifyFrameGraph([
        { name: 'ReadsComputeWithoutJoin', consumesComputeOutput: true },
    ], { asyncComputeActive: true });
    expect(fgAsync.ok === false && fgAsync.hazards.some((h) => h.kind === 'async-compute-hazard'),
           'expected async-compute-hazard');

    // 4g. initialLayouts marks a pre-existing image as initialized without externallyInitialized
    const fgInitLayout = bro.verify.verifyFrameGraph([
        { name: 'ReadPreInit', uses: [{ image: 'preInit', access: 'sampled' }] },
    ], { initialLayouts: { preInit: 'shaderReadOnly' } });
    expect(fgInitLayout.ok === true && fgInitLayout.hazards.length === 0 && fgInitLayout.layoutTransitions === 0,
           'initialLayouts pre-initialized image should pass with 0 transitions');

    // ── 5. bro.verify.verifyKernel: .bk GPU kernel -> MIR -> SPIR-V TV + bundle
    const bkGoodSrc = `
        shared var tile: array<f32, 64>;

        @kernel @grid(1) fn saxpy_1d(g: grid1d, a: read_store<f32, 1>, b: read_store<f32, 1>, out: write_store<f32, 1>, scale: f32) {
            let i: i32 = g.x();
            out[i] = a[i] * scale + b[i];
        }

        @kernel @grid(1) fn tile_shared_mix(g: grid1d, inp: read_store<f32, 1>, out: write_store<f32, 1>) {
            let i: i32 = g.x();
            let lid: i32 = i % 64;
            tile[lid] = inp[i];
            workgroup_barrier();
            out[i] = tile[lid] * 0.5 + tile[63 - lid] * 0.5;
        }
    `;
    const kernelBundleDir = path.join(scratchBase, 'kernel_spirv_bundle');
    fs.mkdirSync(kernelBundleDir, { recursive: true });
    const kRep = bro.verify.verifyKernel(bkGoodSrc, { emitBundleDir: kernelBundleDir });
    expect(kRep.ok === true, 'verifyKernel failed: ' + (kRep.error || JSON.stringify(kRep)));
    expect(kRep.verifySpirv === true && kRep.kernelsChecked === 2 && kRep.kernelsCertified === 2,
           'expected 2 certified kernels: ' + JSON.stringify(kRep));
    expect(kRep.bundleDir === kernelBundleDir && kRep.bundleEntries >= 2,
           'expected exported GPU proof bundle entries');
    for (const k of kRep.kernels) {
        expect(k.ok === true && k.mirSafetyProven === true && k.spirvEquivProven === true && k.rechecked === true,
               'kernel ' + k.name + ' failed: ' + JSON.stringify(k));
        expect(/^[0-9a-f]{64}$/.test(k.spirvSha256), 'invalid spirvSha256');
        expect(/^[0-9a-f]{64}$/.test(k.vcBundleSha256), 'invalid vcBundleSha256');
        expect(/^[0-9a-f]{64}$/.test(k.spirvEquivBundleSha256), 'invalid spirvEquivBundleSha256');
    }
    const kBun = bro.verify.verifyBundle(kernelBundleDir);
    expect(kBun.ok === true && kBun.entriesVerified === kRep.bundleEntries,
           'verifyBundle on GPU kernel bundle failed: ' + JSON.stringify(kBun));
    expect(kBun.entries.some((e) => e.stage === 'gpu_mir_safety'), 'expected gpu_mir_safety stage');
    expect(kBun.entries.some((e) => e.stage === 'gpu_mir_to_spirv'), 'expected gpu_mir_to_spirv stage');
    expect(kBun.totalProofSteps === kRep.totalProofSteps,
           'verifyKernel totalProofSteps must match verifyBundle totalProofSteps (' +
           kRep.totalProofSteps + ' vs ' + kBun.totalProofSteps + ')');

    // fn filter + verifySpirv: false mode (must still certify Brass MIR safety with zero-SAT recheck!)
    const kSingle = bro.verify.verifyKernel(bkGoodSrc, { fn: 'saxpy_1d', verifySpirv: false });
    expect(kSingle.ok === true && kSingle.kernelsChecked === 1 && kSingle.kernels[0].name === 'saxpy_1d' &&
           kSingle.kernels[0].mirSafetyProven === true && kSingle.kernels[0].spirvEquivProven === false &&
           kSingle.kernels[0].rechecked === true,
           'verifyKernel fn filter + verifySpirv=false failed: ' + JSON.stringify(kSingle));

    // Dynamic-loop sneaky OOB write MUST fail closed under BOTH verifySpirv: true AND verifySpirv: false!
    const sneakyOobSrc = `
        @kernel @grid(1) fn sneaky_oob(g: grid1d, n: i32, a: read_store<i32, 1>, out: write_store<i32, 1>) {
            let i: i32 = g.x();
            var acc: i32 = 0;
            for (var k: i32 = 0; k < n; k = k + 1) {
                if k >= 4 { out[i + 999999] = a[i]; }
                acc = acc + 1;
            }
            out[i] = acc;
        }
    `;
    const kOobTrue = bro.verify.verifyKernel(sneakyOobSrc, { verifySpirv: true });
    expect(kOobTrue.ok === false && kOobTrue.kernels[0].mirSafetyProven === false,
           'sneaky_oob must fail under verifySpirv: true: ' + JSON.stringify(kOobTrue));
    const kOobFalse = bro.verify.verifyKernel(sneakyOobSrc, { verifySpirv: false });
    expect(kOobFalse.ok === false && kOobFalse.kernels[0].mirSafetyProven === false,
           'sneaky_oob must fail closed under verifySpirv: false: ' + JSON.stringify(kOobFalse));

    // requireLrat: true rejects kernel containing ConstantFalse VCs; unknown fn, @cpu, and @vertex fail closed
    const kReqLrat = bro.verify.verifyKernel(bkGoodSrc, { requireLrat: true });
    expect(kReqLrat.ok === false && kReqLrat.kernels.some((k) => !k.ok && /requireLrat/i.test(k.diagnostic || '')),
           'verifyKernel requireLrat: true must reject ConstantFalse VCs: ' + JSON.stringify(kReqLrat));
    const kMissFn = bro.verify.verifyKernel(bkGoodSrc, { fn: 'no_such_kernel' });
    expect(kMissFn.ok === false && typeof kMissFn.error === 'string', 'unknown kernel fn must fail');
    const kCpu = bro.verify.verifyKernel('@cpu fn cpu_only_k(x: f32) -> f32 { return x + 1.0; }');
    expect(kCpu.ok === false, '@cpu-only source must fail verifyKernel');
    const kVert = bro.verify.verifyKernel('@vertex fn vs_main(i: i32) -> vec4f { return vec4f(0.0, 0.0, 0.0, 1.0); }');
    expect(kVert.ok === false, '@vertex-only source must fail verifyKernel');

    // Negative: divergent workgroup_barrier and unguarded integer division MUST fail closed
    const kDivBar = bro.verify.verifyKernel(`
        @kernel @grid(1) fn div_bar(g: grid1d, inp: read_store<i32, 1>, out: write_store<i32, 1>) {
            let i: i32 = g.x();
            if inp[i] > 0 {
                workgroup_barrier();
            }
            out[i] = inp[i];
        }
    `);
    expect(kDivBar.ok === false && kDivBar.kernelsChecked === 1 && kDivBar.kernelsCertified === 0,
           'divergent barrier kernel must fail verification: ' + JSON.stringify(kDivBar));

    const kDivZero = bro.verify.verifyKernel(`
        @kernel @grid(1) fn div_zero(g: grid1d, a: read_store<i32, 1>, b: read_store<i32, 1>, out: write_store<i32, 1>) {
            let i: i32 = g.x();
            out[i] = a[i] / b[i];
        }
    `);
    expect(kDivZero.ok === false && kDivZero.kernelsChecked === 1 && kDivZero.kernelsCertified === 0,
           'unguarded division-by-zero kernel must fail verification: ' + JSON.stringify(kDivZero));

    // Symlink defenses: file symlink, symlink dir with trailing '/', intermediate symlink dir, symlink manifest.json
    const kSymDir = path.join(scratchBase, 'kernel_sym_bundle');
    fs.mkdirSync(kSymDir, { recursive: true });
    const kManifestObj = JSON.parse(fs.readFileSync(path.join(kernelBundleDir, 'manifest.json'), 'utf8'));
    const kFirstLrat = kManifestObj.entries.find((e) => e.cert_kind === 'LratSatProof');
    if (kFirstLrat) {
        const kSymPath = path.join(kSymDir, kFirstLrat.cnf_file);
        try { fs.unlinkSync(kSymPath); } catch (_) {}
        if (canLink(victimPath, kSymPath)) {
            const kSymRep = bro.verify.verifyKernel(bkGoodSrc, { emitBundleDir: kSymDir });
            expect(kSymRep.ok === false && /symbolic link/i.test(kSymRep.error || kSymRep.bundleError || ''),
                   'symlink in verifyKernel emitBundleDir must fail: ' + JSON.stringify(kSymRep));
            expect(fs.readFileSync(victimPath, 'utf8') === 'SENTINEL_UNTOUCHED',
                   'verifyKernel symlink victim must remain untouched');
            expect(!fs.existsSync(path.join(kSymDir, 'manifest.json')),
                   'failed verifyKernel symlink export must not leave manifest.json');
        }
    }

    // Trailing slash on symlinked bundle dir & intermediate symlink dir & symlinked manifest.json
    const realTargetDir = path.join(scratchBase, 'real_target_dir');
    fs.mkdirSync(realTargetDir, { recursive: true });
    const sentinelManifest = path.join(realTargetDir, 'manifest.json');
    fs.writeFileSync(sentinelManifest, 'SENTINEL_MANIFEST');
    const symDirLink = path.join(scratchBase, 'sym_dir_link');
    try { fs.unlinkSync(symDirLink); } catch (_) {}
    if (canLink(realTargetDir, symDirLink)) {

        const rTrailSlash = bro.verify.verifyKernel(bkGoodSrc, { emitBundleDir: symDirLink + '/' });
        expect(rTrailSlash.ok === false && /symbolic link/i.test(rTrailSlash.error || ''),
               'symlinked emitBundleDir with trailing slash must fail: ' + JSON.stringify(rTrailSlash));
        expect(fs.readFileSync(sentinelManifest, 'utf8') === 'SENTINEL_MANIFEST',
               'trailing-slash symlink target manifest must remain untouched');

        const rIntermSym = bro.verify.verifyLowering(multiSrc, { emitBundleDir: path.join(symDirLink, 'nested_sub') });
        expect(rIntermSym.ok === false && /symbolic link/i.test(rIntermSym.error || ''),
               'intermediate symlink emitBundleDir must fail: ' + JSON.stringify(rIntermSym));
        expect(!fs.existsSync(path.join(realTargetDir, 'nested_sub')),
               'intermediate symlink nested_sub must not be created');
    }

    const symManDir = path.join(scratchBase, 'sym_manifest_dir');
    fs.mkdirSync(symManDir, { recursive: true });
    const symManPath = path.join(symManDir, 'manifest.json');
    try { fs.unlinkSync(symManPath); } catch (_) {}
    if (canLink(victimPath, symManPath)) {
        const rSymMan = bro.verify.verifyLowering(multiSrc, { emitBundleDir: symManDir });
        expect(rSymMan.ok === false && /symbolic link/i.test(rSymMan.error || ''),
               'symlink manifest.json must be refused: ' + JSON.stringify(rSymMan));
        expect(fs.readFileSync(victimPath, 'utf8') === 'SENTINEL_UNTOUCHED',
               'symlink manifest victim must remain untouched');
        expect(fs.lstatSync(symManPath).isSymbolicLink(), 'symlink manifest.json must not be deleted');
    }

    console.log('PASS bro.verify formal APIs (formal, verifyLowering, verifyKernel, verifyBundle, verifyFrameGraph)');
}
