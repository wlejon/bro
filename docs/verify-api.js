/**
 * =============================================================================
 * bro.verify - Autonomous Perceptual + Formal App Verifier
 * =============================================================================
 *
 * Explores a live 2D HTML/CSS, 3D Vulkan `SceneGraph`, and `AudioContext` /
 * `WorldAudio` application using PUCT MCTS (`brogameagent`), BFS, coverage, or
 * online UCB1 search over `@view` controls while auditing all six pillars at
 * every reachable state and transition:
 *
 *   1. `eye`     - rendered pixel contrast (WCAG 2.1 + APCA), truncation,
 *                  overflow clip, overlap, offscreen bounds, hit targets,
 *                  exposure/banding/tiling, and automatic 3D `SceneGraph`
 *                  geometric/radiometric inspection (`bro.eye.scene` + `diagnose`)
 *   2. `a11y`    - unnamed interactive controls, duplicate sibling labels,
 *                  and modal dialog keyboard-focus containment (`@view` + DOM)
 *   3. `themes`  - WCAG 2.1 SC 1.4.11 UI control-surface contrast & explicit
 *                  theme palette compliance via `bro.themes`, with Oklch
 *                  `suggestedHex` repairs
 *   4. `ear`     - post-limiter monitor tap + `bro.ear` signal integrity:
 *                  NaN/Inf, clipping & limiter overload, DC offset, slew
 *                  glitches, LUFS / Zwicker sone loudness, DIN 45692 sharpness
 *   5. `runtime` - scoped interception of uncaught JS exceptions, unhandled
 *                  Promise rejections, and `<appview>` compartment faults
 *   6. `formal`  - `bronze::check` bitvector-SMT universal invariant proofs,
 *                  concolic hazard/path synthesis, **automatic injection of SMT
 *                  counterexamples into live UI controls**, and concrete
 *                  state/transition invariant evaluation
 *
 * When a `reset` or `snapshot`/`restore` hook is supplied, every issue's trace
 * is run again from the start and `reproduced` says whether the issue came
 * back. A `reset` is called before the first state too, so that is where every
 * trace starts. Multi-step traces of errors that came back are then
 * automatically shrunk via delta-debugging (`ddmin`) into
 * minimal reproducers (`bro-ctl batch` + headless JS), with optional annotated
 * failure contact sheets (`sheetPath`) and audio spectrograms
 * (`audioSpectrogramPath`).
 *
 * Also exposed over the agent-control channel as `bro-ctl verify` /
 * `bro.ctl.call(['verify', '--json'])` (see docs/agent-control.md).
 *
 * Main realm only (unavailable in Worker realms).
 *
 * @example
 *   const rep = bro.verify.run({
 *     strategy: 'mcts',
 *     maxSteps: 32,
 *     reset: () => resetApp(),
 *     extractState: () => ({ orderTotal: currentTotal }),
 *     invariants: [
 *       { name: 'non_negative_total', check: (s) => s.orderTotal >= 0 },
 *     ],
 *     formal: [
 *       {
 *         name: 'pricing_invariant',
 *         fn: (qty, discount) => {
 *           const price = qty * 10 - discount * 2;
 *           return price >= 0;
 *         },
 *         bounds: { qty: [1, 50], discount: [0, 100] },
 *         controls: ['#qty', '#discount'],
 *         submit: '#apply',
 *       },
 *     ],
 *     shrink: true,
 *     sheetPath: '/tmp/verify_sheet.png',
 *   });
 *   console.log(rep.ok, rep.score, rep.errorCount, rep.controlCoverage);
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * Per-category verification tally.
 * @typedef {Object} VerifyCategoryStats
 * @property {boolean} ok
 * @property {number} errors
 * @property {number} warnings
 */

/**
 * Symbolic formal invariant / equivalence specification.
 * @typedef {Object} VerifyFormalSpec
 * @property {string} [name='formal_spec']
 * @property {Function|string} fn                  pure JS predicate or function to check
 * @property {Function|string} [equivTo]           optional reference function for equivalence proof
 * @property {Function|string} [roundTripWith]     optional inverse function for round-trip proof
 * @property {number} [domainMin=-10000]
 * @property {number} [domainMax=10000]
 * @property {number} [maxPaths=32]
 * @property {Object<string, [number, number]>} [bounds]  per-parameter [min, max] integer domain
 * @property {string[]} [controls]                 UI control selectors or accessible names mapped 1:1 to params
 * @property {string} [submit]                     optional submit button selector or accessible name
 */

/**
 * Formal SMT / concolic verification result for one spec.
 * @typedef {Object} VerifyFormalProof
 * @property {string} name
 * @property {boolean} proven
 * @property {boolean} safe
 * @property {boolean} smtCertified                true when backed by an independently verified SMT/LRAT certificate
 * @property {string} [certKind]                   certificate kind (e.g. 'lrat', 'constant_false', 'simplex_farkas', 'unverified')
 * @property {number} proofStepsChecked            LRAT/proof steps independently verified (0 when constant-folded)
 * @property {'PROVEN'|'COUNTEREXAMPLE'|'HAZARD'|'UNVERIFIED'|'ERROR'} status
 * @property {string} [error]
 * @property {string[]} paramNames
 * @property {number[]} [witnessArgs]
 * @property {Object<string, number>} [witnessObject]
 * @property {{args: number[], bindings: Object<string, number>, summary: string}} [counterexample]  structured counterexample when status is 'COUNTEREXAMPLE' or 'HAZARD'
 * @property {Array<{kind: string, message: string, witnessArgs: number[]}>} hazards
 * @property {number[][]} synthesizedInputs
 * @property {boolean} injectedIntoUi              true if counterexample was typed into live UI controls
 * @property {boolean} uiConfirmed                 true if live UI confirmed a failure after injection
 * @property {number} elapsedMs
 */

/**
 * One deduplicated defect discovered during verification.
 * @typedef {Object} VerifyIssue
 * @property {string} id
 * @property {'eye'|'a11y'|'themes'|'ear'|'runtime'|'formal'} category
 * @property {string} kind
 * @property {'error'|'warning'} severity
 * @property {string} message
 * @property {string} selector
 * @property {string} handle
 * @property {string} stateHash
 * @property {number} stepIndex
 * @property {string[]} trace
 * @property {string[]} minimalTrace
 * @property {{ctlBatch: string, headlessJs: string}} [reproducer]
 * @property {boolean} [reproduced]                whether running the trace again from the start showed the issue again;
 *                                                 absent when it was not run: no reset or restore hook, or no time left
 * @property {DOMRect} [rect]
 * @property {number} [wcag]
 * @property {number} [apca]
 * @property {string} [fgHex]
 * @property {string} [bgHex]
 * @property {string} [suggestedHex]               Oklch contrast-adjusted color suggestion via bro.themes
 * @property {number} [audioPeakDb]
 * @property {number} [audioLufs]
 * @property {number} [audioSones]
 * @property {number} [audioSharpnessAcum]
 * @property {number} [audioDcOffset]
 * @property {number} [audioLimiterReductionDb]
 * @property {number} [audioClippedFrames]
 * @property {number[]} [witnessArgs]
 */

/**
 * Options for `bro.verify.run` / `bro.verify.state`.
 * @typedef {Object} VerifyRunOptions
 * @property {'mcts'|'bfs'|'coverage'|'random'} [strategy='mcts']
 * @property {number} [maxSteps=32]
 * @property {number} [maxStates=64]
 * @property {number} [mctsIterations=24]
 * @property {number} [rolloutDepth=4]
 * @property {number} [cPuct=1.5]
 * @property {number} [seed=0xC0FFEE]
 * @property {number} [stepMs=32]
 * @property {number} [maxSettleFrames=8]
 * @property {number} [budgetMs=15000]            time for the whole run; with a reset or restore hook, a quarter of it
 *                                                is kept for running the traces again and shrinking them
 * @property {boolean} [stopOnFirstError=false]
 * @property {boolean} [shrink=true]
 * @property {number} [maxShrinkTrials=24]
 * @property {boolean} [restoreInitialOnExit=false]
 * @property {boolean} [eye=true]
 * @property {boolean|Object} [scene=true]         boolean toggle or explicit SceneGraph handle
 * @property {boolean} [a11y=true]
 * @property {boolean} [themes=true]
 * @property {boolean} [ear=true]
 * @property {boolean} [runtime=true]
 * @property {number} [minContrast=4.5]
 * @property {number} [minApca=45]
 * @property {number} [minUiContrast=3.0]
 * @property {number} [minHitTarget=24]
 * @property {number} [maxPeakDb=-0.05]
 * @property {number} [maxLufs=-1.0]
 * @property {number} [maxSones=64]
 * @property {number} [maxSharpnessAcum=4.5]
 * @property {number} [maxDcOffset=0.03]
 * @property {number} [maxLimiterReductionDb=-6.0]
 * @property {number} [maxRingScore=0]
 * @property {boolean} [expectAudio=false]
 * @property {string} [selector]
 * @property {string} [sheetPath]
 * @property {string} [audioSpectrogramPath]
 * @property {number} [maxCapturedFailures=8]
 * @property {() => void} [reset]
 * @property {() => any} [snapshot]
 * @property {(snap: any) => void} [restore]
 * @property {(view: Object) => Object} [extractState]
 * @property {Array<Function|{name: string, check: Function, severity?: 'error'|'warning'}>} [invariants]
 * @property {VerifyFormalSpec|VerifyFormalSpec[]} [formal]
 * @property {Object<string, string[]>} [inputs]
 * @property {Array<{name: string, canRun?: Function, run: Function}>} [actions]
 * @property {Object} [theme]
 * @property {{samples: Float32Array, sampleRate?: number, channels?: number}|Float32Array} [audioClip]
 */

/**
 * Full verification report returned by `bro.verify.run`.
 * @typedef {Object} VerifyReport
 * @property {boolean} ok
 * @property {number} score                        0..100 composite perceptual + formal score
 * @property {string} strategy
 * @property {number} statesVisited
 * @property {number} transitionsRun
 * @property {number} controlsDiscovered
 * @property {number} controlsCovered
 * @property {number} controlCoverage              0..1 fraction of discovered controls exercised
 * @property {number} errorCount
 * @property {number} warningCount
 * @property {number} elapsedMs
 * @property {{eye: VerifyCategoryStats, a11y: VerifyCategoryStats, themes: VerifyCategoryStats, ear: VerifyCategoryStats, runtime: VerifyCategoryStats, formal: VerifyCategoryStats}} categories
 * @property {VerifyFormalProof[]} formalProofs
 * @property {VerifyIssue[]} issues
 * @property {{nodes: Object[], edges: Object[]}} stateGraph
 * @property {string} [sheetPath]
 * @property {string} [audioSpectrogramPath]
 */

// ── API ──────────────────────────────────────────────────────────────────────

/** True when `bro.verify` is available (main realm). */
bro.verify.available = true;

/**
 * Audit the current settled app state across all six pillars (eye, a11y,
 * themes, ear, runtime, formal) without exploring transitions.
 * @param {VerifyRunOptions} [opts]
 * @returns {{ok: boolean, score: number, errorCount: number, warningCount: number, state: Object, view: Object, issues: VerifyIssue[]}}
 */
bro.verify.state = function(opts) {};

/**
 * Alias of `bro.verify.state(opts)`.
 * @param {VerifyRunOptions} [opts]
 * @returns {{ok: boolean, score: number, errorCount: number, warningCount: number, state: Object, view: Object, issues: VerifyIssue[]}}
 */
bro.verify.auditState = function(opts) {};

/**
 * Run bitvector-SMT invariant proofs, equivalence/round-trip proofs, and
 * concolic hazard analysis over one or more pure JS formal specifications.
 * @param {VerifyFormalSpec|VerifyFormalSpec[]|Function|string} specOrSpecs
 * @param {{name?: string, domainMin?: number, domainMax?: number}} [opts]
 * @returns {{ok: boolean, proofs: VerifyFormalProof[], issues: VerifyIssue[]}}
 */
bro.verify.formal = function(specOrSpecs, opts) {};

/**
 * Alias of `bro.verify.formal(specOrSpecs, opts)`.
 * @param {VerifyFormalSpec|VerifyFormalSpec[]|Function|string} specOrSpecs
 * @param {{name?: string, domainMin?: number, domainMax?: number}} [opts]
 * @returns {{ok: boolean, proofs: VerifyFormalProof[], issues: VerifyIssue[]}}
 */
bro.verify.checkFormal = function(specOrSpecs, opts) {};

/**
 * Concolically synthesize path-covering and boundary-triggering integer inputs
 * for a pure JS validator, parser, or reducer function using `bronze::check`.
 * @param {Function|string} fn
 * @param {{domainMin?: number, domainMax?: number, maxPaths?: number}} [opts]
 * @returns {{ok: boolean, error?: string, paramNames: string[], inputs: number[][], hazards: Array<{kind: string, message: string, witnessArgs: number[]}>}}
 */
bro.verify.synthesizeInputs = function(fn, opts) {};

/**
 * Run the full autonomous perceptual + formal app verifier: symbolic SMT pre-
 * analysis, MCTS/BFS/coverage/random state-space exploration over `@view`
 * controls, live UI injection of SMT counterexamples, 6-pillar auditing at
 * every transition, delta-debugging (`ddmin`) counterexample trace shrinking,
 * and optional annotated PNG contact sheet / audio spectrogram export.
 * @param {VerifyRunOptions} [opts]
 * @returns {VerifyReport}
 */
bro.verify.run = function(opts) {};

/**
 * Alias of `bro.verify.run(opts)`.
 * @param {VerifyRunOptions} [opts]
 * @returns {VerifyReport}
 */
bro.verify.app = function(opts) {};

/**
 * Decide layout properties of a flex or grid container for every border-box
 * width W in `widthRange` and font scale F in `fontScaleRange`.
 *
 * Each item's sizes are linear in (W, F), and they come from computed style
 * and from htmlayout's min-/max-content widths. F scales every font: text and
 * lengths in em and rem grow with it, while px sizes, padding, borders and
 * margins stay as they are. Content widths are measured with the fonts at
 * three scales, so an item may hold icons, nested boxes and letter-spacing
 * beside its text; the measurements show the width linear over the range.
 * CSS sizing over those sizes is evaluated exactly:
 * - flex lines resolved per CSS Flexbox 9.7, with the automatic minimum
 *   (`min-width: auto` is the item's min-content);
 * - line breaking under `flex-wrap`;
 * - px / fr / `repeat(n, ...)` grid tracks, with fr tracks no narrower
 *   than their items' minimum contributions.
 * Sizes may be px, em, rem, %, linear `calc(...)` (sums/differences/scalar products and
 * nested `calc(...)`/`(...)` over px, em, rem and %), auto, min-content or max-content;
 * the container's gaps may be too, and its padding but for %;
 * item horizontal padding and margins may be px, em, rem, %, or linear `calc(...)` (on
 * grid items, percentages resolve against fixed px column tracks; percentage
 * widths/margins/paddings inside `fr` grid tracks are reported UNSUPPORTED).
 *
 * Checks:
 * - container overflow (`checkOverflow`);
 * - sibling overlap from negative margins (`checkOverlap`);
 * - items narrower than `minItemWidth`;
 * - an item narrower than its longest unbreakable HarfBuzz-shaped word
 *   (`checkTextOverflow`);
 * - more than `maxWrapLines` lines under `flex-wrap`;
 * - WCAG 2.1 / APCA contrast (`minWcag`, `minApca`).
 *
 * How a check is decided:
 * - A check is PROVEN by bounds that hold over the whole range, found at the
 *   critical points of the piecewise-linear sizes.
 * - It is also PROVEN by exact evaluation, where item widths do not fall as W
 *   grows: no percentages, no flex-wrap, and no font-dependent sizes when F
 *   varies.
 * - Every counterexample is a point where the evaluated layout breaks the
 *   property.
 * - What the model does not cover is not proved; it is listed in
 *   `unsupported` with a reason. Examples:
 *   - non-linear `calc()` (division by non-constant, `min()`/`max()`/`clamp()`),
 *     viewport units (`vw`, `vh`),
 *   - percentage container padding, and percentage item
 *     sizes/margins/paddings inside `fr` grid tracks;
 *   - explicit grid placement, and auto-fill / auto-fit of several tracks;
 *   - vertical writing modes;
 *   - while F varies: an item whose widest word or line is another as the font
 *     grows, or which holds a text field, a table, a box with a `max-width` or
 *     an `aspect-ratio`; lengths in ch, ex and the like; auto-fill / auto-fit
 *     beside gaps or padding in em or rem;
 *   - container queries, and aspect-ratio / orientation media queries;
 *   - more than 64 items, and nesting deeper than 8;
 *   - a container whose current layout the model does not reproduce (it is
 *     checked at the container's present width).
 *
 * Other options:
 * - `recursive` (default true) proves nested containers over the widths
 *   their parent can give them.
 * - `checkMedia` (default true) splits the range where the width `@media`
 *   queries in any of the document's sheets change. That needs the
 *   container's width to follow the
 *   viewport's (in-flow blocks with width auto up to the root); otherwise the
 *   split is reported as unsupported.
 * - `breakpoints` adds splits of its own.
 *
 * `status` is COUNTEREXAMPLE when any violation was found, otherwise
 * UNSUPPORTED when any check was undecided, otherwise PROVEN.
 *
 * @param {Element} container
 * @param {{widthRange?: [number, number], fontScaleRange?: [number, number], minWidth?: number, maxWidth?: number, minFontScale?: number, maxFontScale?: number, minItemWidth?: number, recursive?: boolean, checkOverflow?: boolean, checkOverlap?: boolean, checkTextOverflow?: boolean, checkMedia?: boolean, breakpoints?: number[], maxWrapLines?: number, minWcag?: number, minApca?: number}} [opts]
 * @returns {{proven: boolean, status: 'PROVEN'|'COUNTEREXAMPLE'|'UNSUPPORTED', solver: 'css-piecewise-linear', unsupported: Array<{selector: string, check: string, reason: string}>, display: 'flex'|'grid', checkedItems: number, checkedContainers: number, widthRange: [number, number], fontScaleRange: [number, number], regimes: Array<{widthMin: number, widthMax: number, proven: boolean, violationCount: number}>, violations: Array<{kind: 'overflow'|'overlap'|'min-width'|'text-overflow'|'wrap-lines'|'contrast', selector: string, containerSelector?: string, depth: number, itemIndex: number, peerIndex?: number, counterexampleWidth?: number, counterexampleFontScale?: number, actual: number, required: number, message: string}>}}
 */
bro.verify.proveLayout = function(container, opts) {};

/**
 * Repair what `bro.verify.proveLayout` finds by inline CSS edits, then prove
 * again, until no violation is left or `maxIters` (default 6, at most 16)
 * rounds have run.
 *
 * Modes (`opts.mode`):
 * - `'heuristic'` (default): deterministic discrete inline CSS repairs:
 *   - flex: flex-shrink, min-width, gap and flex-wrap;
 *   - grid: fr track rebalancing;
 *   - `overflow-wrap: break-word` for text overflow;
 *   - margin clearance for overlaps;
 *   - Oklab hue-preserving colour changes for contrast.
 * - `'cegis'` (or `cegis: true`): each round adds the violations' counterexample
 *   (width, font scale) points to those seen before, then moves a container's
 *   column-gap and horizontal padding (down only), its grid tracks (fixed ones
 *   down only), and its flex items' flex-basis, min-width and flex-shrink (or
 *   for `flex-direction: column`, horizontal padding and each item's `width`
 *   and `min-width`), by
 *   Adam on central differences of the same CSS sizing model `proveLayout`
 *   uses, to minimize the squared overflow and shortfall (1 px margin) at every
 *   point seen plus `fidelityWeight` (default 0.05) times the squared, scaled
 *   change from the starting values. Only values that moved are written back.
 *   A container it cannot change (an unsupported model, or nothing to move)
 *   gets that round's heuristic edits instead; contrast is repaired as in
 *   `'heuristic'`. Containers that `proveLayout` reports as `UNSUPPORTED` with
 *   zero violations are never mutated (`edits` is empty, `status === 'UNSUPPORTED'`).
 *
 * Takes the same options as `proveLayout`, plus `maxIters`, `mode` (or `cegis`),
 * and `fidelityWeight`.
 *
 * @param {Element} container
 * @param {{widthRange?: [number, number], fontScaleRange?: [number, number], minItemWidth?: number, recursive?: boolean, checkOverflow?: boolean, checkOverlap?: boolean, checkTextOverflow?: boolean, checkMedia?: boolean, breakpoints?: number[], maxWrapLines?: number, minWcag?: number, minApca?: number, maxIters?: number, mode?: 'heuristic'|'cegis', cegis?: boolean, fidelityWeight?: number}} [opts]
 * @returns {{ok: boolean, proven: boolean, status: 'PROVEN'|'COUNTEREXAMPLE'|'UNSUPPORTED', mode: 'heuristic'|'cegis', iterations: number, initialViolations: number, remainingViolations: number, counterexamplesSeen: number, edits: Array<{selector: string, property: string, before: string, after: string}>, report: Object}}
 */
bro.verify.repairLayout = function(container, opts) {};

/**
 * Certify direct JS-AST -> Bronze IL lowering (`js_ast_to_bronze_il`, when
 * `verifyJsAst: true`), Bronze IL optimization (`bronze_il_pass`), and Bronze IL
 * -> Brass MIR lowering (`bronze_il_to_brass_mir`) equivalence with
 * independently verified LRAT certificates and zero-SAT certificate rechecks.
 *
 * When `opts.typedArrays` is provided, each entry binds a parameter (by exact
 * parameter name or canonical non-negative decimal index without leading zeros)
 * to a disjoint, non-aliasing, non-detached TypedArray backing buffer of fixed
 * `length` in `[1, 32]`; `opts.loopUnrollBound` bounds symbolic loop unrolling
 * in `[1, 64]` (default `8`).
 *
 * Optionally exports an atomic `brass-proof-bundle-v1` directory (`emitBundleDir`)
 * checkable by `bro.verify.verifyBundle()` and the standalone C11 TCB
 * `brass-lrat-check --bundle`. Writing a bundle requires the `files` permission.
 *
 * @param {Function|string} sourceOrFn
 * @param {{fn?: string, verifyJsAst?: boolean, mirOpts?: boolean, rawNoRewrite?: boolean, domainMin?: number, domainMax?: number, loopUnrollBound?: number, typedArrays?: Object<string, {kind: 'Int32Array'|'Uint32Array'|'Float32Array'|'Uint8Array', length: number}>, emitBundleDir?: string, requireLrat?: boolean}} [opts]
 * @returns {{ok: boolean, verifyJsAst: boolean, mirOpts: boolean, rawNoRewrite: boolean, functionsChecked: number, functionsCertified: number, totalProofSteps: number, elapsedMs: number, error?: string, bundleDir?: string, bundleEntries?: number, bundleError?: string, functions: Array<{name: string, ok: boolean, jsToIlStatus?: string, jsToIlCert?: string, jsToIlRechecked?: boolean, jsToIlSteps?: number, ilPassStatus: string, ilPassCert: string, ilPassRechecked: boolean, ilPassSteps: number, ilMirStatus: string, ilMirCert: string, ilMirRechecked: boolean, ilMirSteps: number, diagnostic?: string, counterexample?: {stage: string, summary: string, args?: number[], bindings?: Object<string, number>}}>}}
 */
bro.verify.verifyLowering = function(sourceOrFn, opts) {};

/**
 * Compile and formally certify `.bk` GPU `@compute` kernels: proves Brass MIR
 * memory/bounds/division/barrier-uniformity safety (`gpu_mir_safety`) and, when
 * `verifySpirv` is true (default), MIR <-> SPIR-V binary SHA-256 equivalence
 * (`gpu_mir_to_spirv`) with zero-SAT certificate rechecks.
 *
 * Optionally exports an atomic `brass-proof-bundle-v1` directory (`emitBundleDir`)
 * verifiable by `bro.verify.verifyBundle()` and the standalone C11 TCB
 * `brass-lrat-check --bundle`. Writing a bundle requires the `files` permission.
 *
 * @param {string} bkSource
 * @param {{fn?: string, verifySpirv?: boolean, requireLrat?: boolean, emitBundleDir?: string}} [opts]
 * @returns {{ok: boolean, verifySpirv: boolean, requireLrat: boolean, kernelsChecked: number, kernelsCertified: number, totalProofSteps: number, elapsedMs: number, error?: string, bundleDir?: string, bundleEntries?: number, bundleError?: string, kernels: Array<{name: string, ok: boolean, mirSafetyProven: boolean, spirvEquivProven: boolean, rechecked: boolean, mirVcCount: number, spirvVcCount: number, lratVcCount: number, proofSteps: number, spirvSha256?: string, vcBundleSha256?: string, spirvEquivBundleSha256?: string, diagnostic?: string, violations?: string[]}>}}
 */
bro.verify.verifyKernel = function(bkSource, opts) {};

/**
 * Independently verify a `brass-proof-bundle-v1` proof bundle directory with
 * ZERO SAT search: enforces strict manifest JSON schema, flat filename
 * allowlist (rejecting path traversal and reserved DOS device names), single-read
 * FIPS 180-4 SHA-256 verification of every DIMACS `.cnf`, strict DIMACS/LRAT
 * parsing, linear-time `verify_lrat_proof` hint verification, and optional
 * `requireLrat` rejection of `ConstantFalse` entries. Requires `files` read permission.
 *
 * @param {string} bundleDir
 * @param {{requireLrat?: boolean}} [opts]
 * @returns {{ok: boolean, format: 'brass-proof-bundle-v1', bundleDir: string, requireLrat: boolean, entriesVerified: number, lratEntries: number, constantFalseEntries: number, totalProofSteps: number, totalProofHints: number, elapsedMs: number, error?: string, entries: Array<{stage: string, function: string, vc: string, certKind: string, ok: boolean, proofSteps: number, proofHints: number, vcSmt2Sha256: string, cnfSha256: string, error?: string}>}}
 */
bro.verify.verifyBundle = function(bundleDir, opts) {};

/**
 * Formally verify a Vulkan 3D `SceneFrameGraph` pass schedule without requiring
 * a physical GPU, proving absence of intra-pass image conflicts, HdrScope
 * writable-attachment feedback loops, layout mismatches, uninitialized reads,
 * missing same-layout RAW/WAW barriers, barriers inside dynamic rendering, and
 * async-compute timeline join hazards.
 *
 * @param {Array<{name?: string, uses?: Array<{image: string, access: 'sampled'|'colorTarget'|'depthTarget'|'transferSrc'|'transferDst'|'storage'}>, hdr?: boolean|{gbuffer?: boolean, readOnlyDepth?: boolean}, readsCompute?: boolean, consumesComputeOutput?: boolean}>} passes
 * @param {{msaa?: boolean, asyncComputeActive?: boolean, emitSameLayoutBarriers?: boolean, hdr?: string, hdrMsaa?: string, depth?: string, depthMsaa?: string, gbuffer?: string[], gbufferMsaa?: string[], externallyInitialized?: string[], initialLayouts?: Object<string, 'undefined'|'shaderReadOnly'|'colorAttachment'|'depthAttachment'|'depthReadOnly'|'transferSrc'|'transferDst'|'general'>}} [opts]
 * @returns {{ok: boolean, passesVerified: number, layoutTransitions: number, sameLayoutBarriers: number, scopeOpens: number, scopeCloses: number, elapsedMs: number, hazards: Array<{kind: 'intra-pass-conflict'|'hdr-scope-feedback'|'layout-mismatch'|'uninitialized-read'|'missing-same-layout-barrier'|'barrier-inside-render-pass'|'async-compute-hazard', passIndex: number, passName: string, image?: string, detail: string}>}}
 */
bro.verify.verifyFrameGraph = function(passes, opts) {};
