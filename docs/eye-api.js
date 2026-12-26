/**
 * =============================================================================
 * bro.eye - deterministic visual, DOM, and 3D spatial measurement & critic
 * =============================================================================
 *
 * The visual twin of bro.ear: turn rendered frames, DOM layouts, and 3D
 * Vulkan depth/scene snapshots into deterministic perceptual numbers, defect
 * lists, annotated diagnostic pictures, and closed-loop parameter fits -
 * without relying on opaque VLM guesses or neural weights.
 *
 *   bro.eye.measure(frame?, opts?)            Oklab luminance/zones, banding,
 *                                             chroma/hue entropy, dominant palette,
 *                                             sharpness, clutter, whitespace,
 *                                             2D FFT tiling & balance
 *   bro.eye.compose(frame?, opts?)            Composition & taste metrics: saliency
 *                                             scanpath, focal dominance, Notan tonal
 *                                             massing, rest-vs-detail rhythm, Oklab
 *                                             palette tier harmony, & optional DOM
 *                                             layout grammar (rails/drifts/gaps/wraps)
 *   bro.eye.form(meshOrScene, opts?)          3D sculpture & form critic: cotangent H/K
 *                                             curvature, G1 creases, pinches, plumb-
 *                                             line stability, X-symmetry, Y-slices,
 *                                             8-angle silhouettes + kappa(s) + lighting
 *   bro.eye.compare(frame, ref, opts?)        SSIM + Oklab deltaE + exposure EMD
 *                                             + directional & perceptual deltas
 *   bro.eye.audit(opts?)                      live DOM + pixel-grounded contrast
 *                                             (WCAG/APCA), truncation, clip,
 *                                             overlap, offscreen, hit targets
 *   bro.eye.scene(scene, opts?)               3D Vulkan LDR + reversed-Z depth
 *                                             + BVH audit (coverage, silhouette
 *                                             contrast, floating, interpenetration,
 *                                             inverted normals, UV stretch, Z-fighting)
 *   bro.eye.visualize(frameOrFrames, opts?)   annotated contact sheets & heatmaps
 *                                             ('audit', 'diff', 'exposure', 'tiling',
 *                                              'depth', 'normals', 'sheet', 'saliency',
 *                                              'notan', 'rails', 'zebra', 'curvature',
 *                                              'turntable', 'raking', 'motion') -> ImageData/PNG
 *   bro.eye.motion(frames, opts?)             temporal cadence & stability critic: step deltaE,
 *                                             smoothness, stutterCount, popCount, flickerScore,
 *                                             active motionBounds & optional annotated trail PNG
 *   bro.eye.probe(scene, opts?)               3D spatial calipers: sample screen pixels ->
 *                                             BVH hit node, 3D point/normal, Oklab color,
 *                                             and pairwise 3D clearances (+ caliper PNG)
 *   bro.eye.fit(renderFn, opts)               deterministic CMA-ES parameter search
 *                                             against a reference, target metrics,
 *                                             audit counts, or custom scorer
 *   bro.eye.marks(frame?, { marks })         a view's declared marks against the pixels:
 *                                             present, visible against their surround,
 *                                             labels clear of each other
 *   bro.eye.fitGrad(tape, stepFn, opts)       the fit by gradients, through a DiffTape
 *   bro.eye.closeup(scene, opts?)             named subjects close up from several angles,
 *                                             on one sheet
 *   bro.eye.lookdev(scene, opts?)             beauty, albedo, roughness and squint of a
 *                                             subject on one sheet, & its material warnings
 *   bro.eye.sweep(scene, opts)                one view in several states or moods, side by side
 *   bro.eye.why(scene, node), why(element)    why a thing is not seen: hidden, off-screen,
 *                                             covered (by what), too small, blending in ...
 *   bro.eye.watch({ name: ... })              any values over time: which went wrong first,
 *                                             on which frame, and the line that wrote it
 *   bro.eye.style(element, property)          where a CSS value comes from: the rule that won,
 *                                             file and line, and why each other lost
 *   bro.eye.diagnose(scene, opts?)            what looks wrong anywhere in a scene, ranked,
 *                                             by the object it is on
 *   bro.eye.structure(scene, opts?)           how an assembly holds together: parts inside
 *                                             out, floating, through one another
 *   bro.eye.clearance(scene, opts?)           whether meshes meet, still or over poses
 *   bro.eye.conformance(scene, opts)          how closely one surface hugs another: gaps and
 *                                             where it goes through
 *   bro.eye.trace(scene, opts?)               where moving meshes go: loops, jumps, snaps
 *   bro.eye.gait(creature, opts?)             whether a creature's feet stay where they stand
 *   bro.eye.world(scene, opts?)               light, reflections, shimmer and whether sound
 *                                             comes with what is seen
 *
 * SOURCES (`frame` / `reference`). Any of:
 *   - undefined / null   capture the current composited frame (main realm;
 *                        calls engine.flush() automatically)
 *   - string             image file path (png/jpg/webp/ktx2/... via broimage)
 *   - ImageData          or `{ width, height, data: Uint8ClampedArray|Uint8Array }`
 *   - ImageBitmap        decoded/transferred bitmap
 *   - SceneGraph         renders via renderForRead() and reads post-tonemap RGBA
 *   - GpuTensor          `(H*W, 3|4)` FP32 image tensor (square inferred, or
 *                        `{ tensor, width, height, linear?: boolean }`) from
 *                        `DiffTape.splatRender` or `scene.captureTensor`
 *
 * SKINNED MESHES. The scene critics (closeup, lookdev, scene, form, clearance,
 * conformance, trace, probe, structure, visualize) measure a skinned mesh as its
 * bones pose it at that moment, not as it was built. What a vertex hook adds (sway,
 * hair turned to the eye) is on the GPU alone, and is not measured.
 *
 * WORKERS. `measure`, `compare`, `visualize` (over image sources), and `fit`
 * run identically inside Worker realms. `audit` and `scene` require main-realm
 * DOM / Vulkan engine access.
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * @typedef {undefined|null|string|ImageData|ImageBitmap|Object} EyeFrameSource
 */

/**
 * @typedef {Object} EyeDominantColor
 * @property {number} r
 * @property {number} g
 * @property {number} b
 * @property {string} hex
 * @property {number} L       Oklab lightness (0..1)
 * @property {number} C       Oklab chroma
 * @property {number} h       hue angle in degrees (0..360)
 * @property {number} share   fraction of pixels (0..1)
 */

/**
 * 2D FFT periodic repetition detector.
 * @typedef {Object} EyeTiling
 * @property {number} score           0..1 (higher = stronger repeating tile artifact)
 * @property {number} peakRatio       strongest isolated off-DC harmonic peak ratio
 * @property {number} periodX         estimated repeat period X in pixels (0 if none)
 * @property {number} periodY         estimated repeat period Y in pixels (0 if none)
 * @property {number} horizontalBias  0..1
 * @property {number} verticalBias    0..1
 */

/**
 * Texture boundary wrap-around seam analysis (detects tile border discontinuities).
 * @typedef {Object} EyeSeam
 * @property {number} score           0..1 (0 = seamless wrap, >0.35 = visible border seam)
 * @property {number} hSeam           top<->bottom wrap seam score (0..1)
 * @property {number} vSeam           left<->right wrap seam score (0..1)
 * @property {number} edgeDeltaE      mean Oklab deltaE across wrapped borders
 * @property {number} interiorDeltaE  baseline adjacent-pixel Oklab deltaE inside image
 */

/**
 * Multi-scale spatial detail energy distribution across frequency bands (sums to 1).
 * @typedef {Object} EyeDetailBands
 * @property {number} low             macro / large-scale form energy share
 * @property {number} mid             medium-scale texture detail share
 * @property {number} high            fine micro-detail energy share
 */

/**
 * @typedef {Object} EyeBalance
 * @property {number} centerOfMassX   0..1 horizontal saliency center
 * @property {number} centerOfMassY   0..1 vertical saliency center
 * @property {number} leftRightDiff   -1..1 (+ = heavier right)
 * @property {number} topBottomDiff   -1..1 (+ = heavier bottom)
 * @property {number} thirdsEnergy    fraction of visual weight near rule-of-thirds points
 */

/**
 * @typedef {Object} EyeMeasurement
 * @property {number} width
 * @property {number} height
 * @property {number} pixels
 * @property {number} aspect
 * @property {number} lumaMean            Oklab L mean (0..1)
 * @property {number} lumaStd             Oklab L std dev
 * @property {number} lumaMin
 * @property {number} lumaMax
 * @property {number} lumaP05
 * @property {number} lumaP50
 * @property {number} lumaP95
 * @property {number} dynamicRange        lumaP95 - lumaP05
 * @property {number} exposureBias        lumaMean - 0.5
 * @property {number} crushedBlackRatio   fraction of nearly black pixels
 * @property {number} blownWhiteRatio     fraction of clipped white pixels
 * @property {number} bandingScore        0..1 staircase gradient banding score
 * @property {number[]} zones             10 luminance zone histogram bins summing to 1
 * @property {number} chromaMean
 * @property {number} chromaStd
 * @property {number} chromaP95
 * @property {number} colorfulRatio       fraction with Oklab C > 0.04
 * @property {number} hueEntropy          0..1 normalized 12-bin hue diversity
 * @property {number} warmCoolBalance     -1 (cool) .. +1 (warm)
 * @property {EyeDominantColor[]} dominantColors
 * @property {number} sharpness           0..1 normalized Laplacian sharpness
 * @property {number} laplacianVariance
 * @property {number} tenengrad
 * @property {number} edgeDensity         fraction of edge pixels
 * @property {number} clutterScore        0..1 visual busyness
 * @property {number} whitespaceRatio     fraction of calm low-gradient surface
 * @property {EyeTiling} tiling
 * @property {EyeSeam} seam
 * @property {EyeDetailBands} detailBands
 * @property {EyeBalance} balance
 * @property {Object[]} grid              rows x cols regional breakdown
 */

/**
 * @typedef {Object} EyeComparison
 * @property {number} score               0 for identical images; higher = farther
 * @property {boolean} sameSize
 * @property {number} ssim                1.0 = identical structure
 * @property {number} ssimDist            1 - clamp(ssim, 0, 1)
 * @property {number} deltaEMean          mean Oklab deltaE * 100
 * @property {number} deltaEP95
 * @property {number} deltaEMax
 * @property {number} changedRatio        fraction differing past threshold
 * @property {number} psnr                dB (+Infinity when equal)
 * @property {number} rms
 * @property {number} exposureDist        1D Earth Mover's Distance over luminance zones
 * @property {number} colorDist
 * @property {number} detailDist
 * @property {number} lumaDiff            frame.lumaMean - reference.lumaMean
 * @property {number} contrastRatio       frame.lumaStd / reference.lumaStd
 * @property {number} chromaRatio         frame.chromaMean / reference.chromaMean
 * @property {number} sharpnessRatio      frame.sharpness / reference.sharpness
 * @property {number} tilingDiff          frame.tiling.score - reference.tiling.score
 * @property {Object[]} cells
 */

/**
 * @typedef {Object} EyeAuditIssue
 * @property {'text-contrast'|'text-truncated'|'overflow-clip'|'overlap'|'covered'|'offscreen'|'small-hit-target'|'blank-frame'|'exposure-clip'|'banding'|'tiling-artifact'|'floating'|'interpenetration'|'inverted-normals'|'uv-stretch'|'low-silhouette-contrast'|'z-fighting'|'frame-clipped'|'under-framed'|'flat-lighting'} kind
 * @property {'error'|'warning'} severity
 * @property {string} selector
 * @property {string} message
 * @property {DOMRect} rect
 * @property {number} [wcag]
 * @property {number} [apca]
 * @property {string} [fg]
 * @property {string} [bg]
 * @property {number} [overflowX]
 * @property {number} [overflowY]
 * @property {string} [otherSelector]
 * @property {number} [overlapRatio]
 * @property {string} [nodeName]
 * @property {string} [otherNodeName]
 * @property {number} [gap]
 * @property {number} [value]
 */

// ── API ──────────────────────────────────────────────────────────────────────

/**
 * Measure an image or live composited frame.
 * @param {EyeFrameSource} [frame]
 * @param {{rows?: number, cols?: number, maxColors?: number, tiling?: boolean}} [opts]
 * @returns {EyeMeasurement}
 */
bro.eye.measure = function(frame, opts) {};

/**
 * Analyze composition, saliency hierarchy, Notan tonal massing, rest-vs-detail rhythm,
 * palette tier harmony, and (on live DOM capture) layout grammar (rails, drifts, wraps, tangents).
 * @param {EyeFrameSource} [frame]
 * @param {{maxAnchors?: number, notanTones?: number, rhythmRows?: number, rhythmCols?: number, layout?: boolean, selector?: string, railTolerancePx?: number, driftMaxPx?: number}} [opts]
 * @returns {Object}
 */
bro.eye.compose = function(frame, opts) {};

/**
 * Analyze 3D sculptural form of a `Mesh` or live `SceneGraph`: intrinsic mean/Gaussian
 * curvature, G1 creases, pinches, divergence CoM & base support stability, X-symmetry,
 * Y-slices, multi-angle turntable silhouettes (negative space & contour curvature), and
 * rendered highlight/halftone/core-shadow/warm-cool turn when given a `SceneGraph`.
 * @param {Object} meshOrScene
 * @param {{focus?: string, azimuths?: number, elevation?: number, creaseAngle?: number, slices?: number, silhouetteRes?: number, render?: boolean}} [opts]
 * @returns {Object}
 */
bro.eye.form = function(meshOrScene, opts) {};

/**
 * Compare `frame` against `reference`.
 * @param {EyeFrameSource} frame
 * @param {EyeFrameSource} reference
 * @param {{rows?: number, cols?: number, threshold?: number, weights?: {ssim?: number, deltaE?: number, exposure?: number, color?: number}}} [opts]
 * @returns {EyeComparison}
 */
bro.eye.compare = function(frame, reference, opts) {};

/**
 * Audit the live document against its actually rendered pixels.
 * Checks rendered text contrast (WCAG 2.1 + APCA against underlying canvas/gradient pixels),
 * text truncation, non-scrollable overflow clipping, element overlap, text a box is painted
 * over (`covered`: `otherSelector` the box, `overlapRatio` how much of the text; what is fixed
 * or sticky is taken to be meant), offscreen content,
 * undersized interactive targets, and frame-level exposure/banding/tiling defects.
 * `frame: false` skips the frame checks and the whole-frame measurement they need;
 * `frame` in the result is then empty.
 * @param {{selector?: string, minContrast?: number, minApca?: number, minHitTarget?: number, minOverlapPx?: number, overlap?: boolean, clip?: boolean, offscreen?: boolean, hitTargets?: boolean, frame?: boolean, maxIssues?: number}} [opts]
 * @returns {{ok: boolean, score: number, errorCount: number, warningCount: number, checkedTextNodes: number, checkedElements: number, issues: EyeAuditIssue[], frame: EyeMeasurement}}
 */
bro.eye.audit = function(opts) {};

/**
 * Audit a live 3D SceneGraph using Vulkan LDR + reversed-Z depth + mesh BVH geometry.
 * Checks sky/depth range, per-mesh screen coverage, figure-ground silhouette contrast,
 * floating meshes, interpenetrating geometry, inverted normals, UV stretch, and optional
 * sub-pixel camera jitter stability (Z-fighting / shimmer).
 * @param {Object} scene
 * @param {{focus?: string, render?: boolean, checkStability?: boolean, checkFraming?: boolean, jitterPx?: number, minSilhouetteContrast?: number, floatMin?: number, floatMax?: number, penetrationEps?: number, uvStretchThreshold?: number, maxIssues?: number}} [opts]
 * @returns {{ok: boolean, score: number, errorCount: number, warningCount: number, width: number, height: number, skyRatio: number, nearDist: number, medianDist: number, farDist: number, exposureEv: number, meteredEv: number, meshDrawn: number, meshCulled: number, nodes: Object[], issues: EyeAuditIssue[], stability: Object, frame: EyeMeasurement}}
 */
bro.eye.scene = function(scene, opts) {};

/**
 * Build a labelled diagnostic contact sheet or heatmap image.
 * Modes: 'audit', 'diff', 'exposure', 'tiling', 'tile2x2', 'depth', 'normals', 'motion', 'chrono', 'kymograph', 'sheet'.
 * @param {EyeFrameSource|EyeFrameSource[]} frameOrFrames
 * @param {{mode?: string, layout?: 'side'|'stack'|'grid', labels?: string[], fontScale?: number, maxPanelDim?: number, path?: string}} [opts]
 * @returns {{width: number, height: number, data: Uint8ClampedArray, panels: Object[], path?: string}}
 */
bro.eye.visualize = function(frameOrFrames, opts) {};

/**
 * Deterministically optimize rendering/styling/shader parameters via CMA-ES.
 * `renderFn(paramsObj)` returns a frame source (or undefined to capture live frame).
 * @param {(params: Object) => EyeFrameSource} renderFn
 * @param {{params: {name: string, min: number, max: number, start?: number, scale?: 'linear'|'log'}[], reference?: EyeFrameSource, referenceWeight?: number, measures?: Object, auditErrorWeight?: number, auditWarningWeight?: number, scorer?: (frame: EyeFrameSource) => number, onProgress?: (evalCount: number, bestDist: number, bestParams: Object) => void, maxEvaluations?: number, targetDistance?: number, seed?: number}} opts
 * @returns {{ok: boolean, distance: number, evaluations: number, params: Object, frame: EyeMeasurement, comparison?: EyeComparison, history: number[]}}
 */
bro.eye.fit = function(renderFn, opts) {};

/**
 * Gradient-based closed-loop visual optimization using `DiffTape` + `eyeCriticLoss`
 * / `perceptualLoss` (first-order Adam/SGD instead of derivative-free CMA-ES).
 * `stepFn(tape)` renders using differentiable ops (`rasterizeMesh`, `traceRays`,
 * `splatRender`, `rasterizeVector`, etc.) and returns the scalar loss recorded on `tape`.
 * @param {DiffTape} tape
 * @param {(tape: DiffTape) => number} stepFn
 * @param {{steps?: number, lr?: number, minLr?: number, clipGradNorm?: number, optimizer?: 'adam'|'sgd', targetLoss?: number}} [opts]
 * @returns {{converged: boolean, steps: number, initialLoss: number, finalLoss: number, bestLoss: number, history: number[]}}
 */
bro.eye.fitGrad = function(tape, stepFn, opts) {};

/**
 * @typedef {Object} EyeMark
 * @property {string} [id] - Defaults to the mark's index
 * @property {'mark'|'label'} [kind='mark'] - A mark is found by its colour; a label by
 *   its ink differing from the surround, and labels are also checked against each other
 * @property {number} x - Rect in CSS px (before rotation)
 * @property {number} y
 * @property {number} w
 * @property {number} h
 * @property {string} [color] - '#rrggbb' or '#rgb': a mark's fill (without it, a mark is found like a label)
 * @property {number} [angle=0] - Degrees counter-clockwise on screen, about (originX, originY)
 * @property {number} [originX] - Defaults to x
 * @property {number} [originY] - Defaults to y
 */

/**
 * Check a view's own account of what it drew against the pixels. A view
 * drawing on a canvas (a chart, a map, a diagram) declares its marks; each is
 * judged present (at least minAreaPx frame px of its colour inside it),
 * visible (its pixels differ from the ring just outside it by minDeltaE), and
 * labels clear of each other (no two cover more than minLabelOverlap of the
 * smaller). With no frame the live frame is captured and `scale` defaults to
 * frame px per CSS px; for a given image it defaults to 1.
 * @param {EyeFrameSource} frame
 * @param {{marks: EyeMark[], scale?: number, colorTolerance?: number, minAreaPx?: number, minDeltaE?: number, minExtentPx?: number, ringPx?: number, minLabelOverlap?: number}} opts
 *   colorTolerance (12) and minDeltaE (6) are Oklab deltaE x100; minExtentPx (2) is the thinner side
 *   of the mark's pixels below which it reads as nothing (a 1 px bar); ringPx (3) is the surround's width
 * @returns {{ok: boolean, marks: number, missing: number, invisible: number, labelClashes: number, scale: number, results: {id: string, kind: string, present: boolean, visible: boolean, areaPx: number, coverage: number, deltaE: number, extentPx: number, clipped: boolean, overlaps: string[]}[]}}
 */
bro.eye.marks = function(frame, opts) {};

/**
 * Analyze temporal motion continuity across an ordered sequence of frames.
 * Computes per-step Oklab deltaE, staticPairCount, smoothness (0..1),
 * stutterCount, popCount, hiccupCount, global flickerScore, full-res 16x16
 * tile flicker (`tileFlickerMax`, `tileFlickerP95`, `hotTileCount`, `worstTileRect`),
 * motionBounds, and writes a 4-panel visual motion board.
 * @param {EyeFrameSource[]} frames
 * @param {{threshold?: number, labels?: string[], timestampsMs?: number[], maxPanelDim?: number, layout?: 'side'|'grid', visualStyle?: 'board'|'chrono'|'kymograph'|'sheet', slitX?: number, slitY?: number, buildVisual?: boolean, path?: string}} [opts]
 * @returns {{width: number, height: number, frameCount: number, staticPairCount: number, stutterCount: number, popCount: number, hiccupCount: number, meanDeltaE: number, deltaEStd: number, smoothness: number, lumaMin: number, lumaMax: number, lumaRange: number, flickerScore: number, tileFlickerMax: number, tileFlickerP95: number, hotTileCount: number, worstTileRect: Object, motionCoverage: number, dtMedianMs: number, dtP95Ms: number, dtMaxMs: number, fpsMean: number, autoSlitX: number, autoSlitY: number, motionBounds: Object, steps: Object[], path?: string}}
 */
bro.eye.motion = function(frames, opts) {};

/**
 * Spatial 3D calipers over a live SceneGraph: cast rays at specified screen points (or a uniform grid)
 * and return BVH hit nodes, exact 3D points/normals, Oklab pixel colors, pairwise distances, and optional annotated PNG.
 * @param {Object} scene
 * @param {{points?: {x: number, y: number, normalized?: boolean, label?: string}[], gridCols?: number, gridRows?: number, render?: boolean, pairs?: [string, string][], path?: string, maxPanelDim?: number}} [opts]
 * @returns {{width: number, height: number, samples: Object[], distances: Object[], path?: string}}
 */
bro.eye.probe = function(scene, opts) {};

/**
 * Exact 3D triangle-triangle clearance sweep across one or more kinematic poses (`stepFn(poseIdx, totalSteps)`).
 * Detects both static and moving mesh interpenetrations and optionally writes an annotated blueprint X-ray PNG.
 * @param {Object} scene
 * @param {{eps?: number, steps?: number, stepFn?: (poseIdx: number, totalSteps: number) => void, ignoreStatic?: boolean, ignoreSameParent?: boolean, ignorePairs?: [string, string][], path?: string, maxPanelDim?: number}} [opts]
 * @returns {{ok: boolean, posesChecked: number, totalMeshPairs: number, staticCollisionCount: number, dynamicCollisionCount: number, worstPoseIndex: number, collisions: {nodeA: string, nodeB: string, hitTriangles: number, poseIndex: number, centroid: number[], overlapDepth: number, dynamic: boolean}[], path?: string}}
 */
bro.eye.clearance = function(scene, opts) {};

/**
 * Structural 3D assembly audit over a live SceneGraph: evaluates MeshNode (CPU and GPU
 * externalVertexBuffer), active non-degenerate InstancedMeshNode instances (CPU and GPU
 * instanceRowsBuffer + instanceCountBuffer), and carved VoxelWorldNode SVDAG regions
 * (supporting spatial `bounds`/`near` filtering and `maxInstances`), detects inside-out
 * winding (whole-node and per-island), disconnected floating nodes/sub-parts, overhanging
 * support footings, unmeshed watch-pair gaps, multi-floor slab separation & per-floor
 * footings (`floors`, `autoDetectFloors`, `minFloorSeparation`), and triangle-accurate
 * interior walkability (`interiorWalk` for doorways, corridors, stairs, and floor-to-floor
 * headroom).
 * Optionally writes an auto-zoomed macro defect contact sheet PNG (`path`).
 * @param {Object} scene
 * @param {{contactTol?: number, overhangTol?: number, groundY?: number, checkIslands?: boolean, ignoreFloating?: string[], watchPairs?: [string, string][], bounds?: {min: number[], max: number[]}|number[], near?: {center?: number[], position?: number[], radius: number}|number[], maxInstances?: number, floors?: 'auto'|number[]|{y: number, tolerance?: number, name?: string}[], autoDetectFloors?: boolean, minFloorSeparation?: number, interiorWalk?: boolean|{enabled?: boolean, agentRadius?: number, agentHeight?: number, stepUp?: number, minHeadroom?: number, maxFloorGap?: number, sampleStep?: number, ignoreNodes?: string[], doorways?: Object[], corridors?: Object[], stairs?: Object[]}, path?: string, maxPanelDim?: number, maxZoomPanels?: number}} [opts]
 * @returns {{ok: boolean, meshCount: number, instancedMeshCount: number, invertedCount: number, floatingCount: number, invertedIslandCount: number, floatingIslandCount: number, overhangCount: number, gapCount: number, floorDefectCount: number, issues: Object[], watchedGaps: Object[], floors: Object[], interiorWalk: Object, path?: string}}
 */
bro.eye.structure = function(scene, opts) {};

/**
 * Multi-angle macro close-up contact sheet over named or auto-discovered (`mode: 'inventory'`)
 * 3D SceneGraph subjects (`threeQuarter`, `front`, `side`, `grazing`, `underside`, `top`, `rear`).
 * Optionally isolates each subject (`isolate: true`), overlays metric scale (`showScale`), and projects
 * local `+X` (cyan) and `+Z` (amber) axes (`showHeading`). Outputs an exact native-tile PNG (`sheetWidth x sheetHeight`).
 * @param {Object} scene
 * @param {{mode?: 'targets'|'inventory', target?: string, targets?: string[], angles?: string[], margin?: number, maxPanelDim?: number, maxPanels?: number, sheetWidth?: number, sheetHeight?: number, isolate?: boolean, showScale?: boolean, showHeading?: boolean, path?: string}} [opts]
 * @returns {{ok: boolean, width: number, height: number, panelCount: number, targets: {query: string, matchedNodes: number, center: number[], extent: number[], minY: number, maxY: number}[], path?: string}}
 */
bro.eye.closeup = function(scene, opts) {};

/**
 * Render an exact 2x2 PBR lookdev sheet (Beauty, Albedo, Roughness, Squint/Value) for a named target
 * or the active camera view, reporting surface roughness, value contrast, saturation, edge density,
 * HDR bloom hotspot clusters, and material/texture audit warnings.
 * @param {Object} scene
 * @param {{target?: string, angle?: string, isolate?: boolean, margin?: number, sheetWidth?: number, sheetHeight?: number, path?: string}} [opts]
 * @returns {{ok: boolean, width: number, height: number, matchedNodes: number, roughnessMean: number, roughnessStd: number, glossyFrac: number, valueMean: number, valueStd: number, valueContrast: number, albedoSaturationMean: number, silhouetteEdgeDensity: number, clippedWhiteFrac: number, bloomHotspotCount: number, checkedMeshes: number, untexturedCount: number, noNormalMapCount: number, noShadowSolidCount: number, materialWarnings: Object[], path?: string}}
 */
bro.eye.lookdev = function(scene, opts) {};

/**
 * Capture a multi-state/mood comparison sheet in one native-tile image with HDR spike stats.
 * @param {Object} scene
 * @param {{states: {label: string, apply: () => void}[], sheetWidth?: number, sheetHeight?: number, path?: string}} opts
 * @returns {{ok: boolean, width: number, height: number, stateCount: number, states: {label: string, valueMean: number, valueContrast: number, clippedWhiteFrac: number, hotspotCount: number}[], path?: string}}
 */
bro.eye.sweep = function(scene, opts) {};

/**
 * Record 3D world trajectories of moving meshes across `stepFn(k, steps)` poses, detecting closed
 * mid-air loops, teleports, C0/C1 velocity/rotation snaps, water touchdowns, and nearest start static meshes.
 * @param {Object} scene
 * @param {{steps?: number, waterY?: number, minTravel?: number, filter?: string, stepFn?: (k: number, steps: number) => void, sheetWidth?: number, sheetHeight?: number, path?: string}} [opts]
 * @returns {{ok: boolean, steps: number, trackCount: number, width: number, height: number, tracks: {name: string, startPos: number[], endPos: number[], minY: number, maxY: number, pathLength: number, maxStepJump: number, maxVelJump: number, maxRotSnapDeg: number, teleportCount: number, snapCount: number, closedLoop: boolean, touchesWater: boolean, nearestStartStatic: string, nearestStartDist: number}[], path?: string}}
 */
bro.eye.trace = function(scene, opts) {};

/**
 * Zero-image peripheral anomaly scanner over a live SceneGraph using opaque (`id`) and
 * translucent (`id_translucent`, triggered when `node.color[3] < 0.99` per `SceneMeshDrawer`)
 * GPU object-ID attribution across both `MeshNode` and `InstancedMeshNode` (per-instance
 * `rec[15]` encodes the atlas cell index and does not drive translucency). Reports ranked
 * bright outliers, texture-vs-albedo tint mismatches, flat/plastic surfaces, axis-grid
 * repetition, shadow gaps (`no_shadow_caster`), translucent facet striations
 * (`translucent_striation`), and HDR bloom hotspot clusters.
 * Writes an auto-cropped sheet to `path` only when anomalies exist (or `alwaysRender: true`).
 * @param {Object} scene
 * @param {{minPixels?: number, alwaysRender?: boolean, sheetWidth?: number, sheetHeight?: number, path?: string}} [opts]
 * @returns {{ok: boolean, width: number, height: number, visibleMeshes: number, anomalyCount: number, bloomHotspotCount: number, anomalies: Object[], meshes: {name: string, nodeId: number, instanced: boolean, instanceCount: number, screenPx: number, screenFrac: number, translucent: boolean, striationScore: number}[], path?: string}}
 */
bro.eye.diagnose = function(scene, opts) {};

/**
 * @typedef {Object} EyeWhy
 * @property {boolean} seen  It changes the picture by enough to notice.
 * @property {number} pixels  How many pixels of the picture it changes.
 * @property {number} contrast  How far it changes them: the mean Oklab deltaE * 100 (2 is just noticeable).
 * @property {number[]} box  [x, y, width, height] of those pixels: the scene's own pixels, or CSS px for an element.
 * @property {number} width  The picture's (an element's: the window's, in CSS px).
 * @property {number} height
 * @property {{kind: string, message: string, node: string}[]} reasons  Most to blame first; empty when it is seen.
 *   `message` says what is so with its numbers; `node` names the other thing it is about (a hidden parent, what
 *   covers it), or is "". Kinds of both: `detached`, `hidden`, `transparent`, `off-screen`, `covered`,
 *   `blends-in`, `draws-nothing`. A node's: `flat` (a scale of 0), `not-a-number`, `out-of-range` (its
 *   visibility range), `nothing-to-draw`, `no-geometry`, `no-instances`, `behind-camera`, `too-near`, `too-far`
 *   (the camera's planes), `too-small`, `faces-away` (its triangles are wound the other way, or the camera is inside
 *   it), `no-picture`. An element's: `no-size`, `clipped`.
 */

/**
 * Why a node of a scene, or an element of the page, is not seen, or how plainly
 * it is. Looks at its state and its parents', at where it falls in the
 * picture, and then draws the picture with it, without it and (a node) with it
 * alone and from both sides, and puts everything back. A node counts with all
 * that is under it; a string names one.
 *
 * @example
 *   const w = bro.eye.why(scene, 'lantern');
 *   if (!w.seen) console.log(w.reasons[0].message);
 *   // alone it covers 5120 pixels; in the scene, 0. In front of it: wall
 *   bro.eye.why(document.querySelector('#save')).reasons;
 *   // [{ kind: 'clipped', message: 'it is outside div.panel, which scrolls: ...', node: 'div.panel' }]
 * @param {SceneGraph|Element} sceneOrElement
 * @param {SceneNode|string} [node]
 * @returns {EyeWhy}
 */
bro.eye.why = function(sceneOrElement, node) {};

/**
 * One thing that went wrong with a watched value.
 * @typedef {Object} EyeWatchFinding
 * @property {'not-finite'|'jump'|'wraps'|'chatter'|'runaway'|'stops'|'type'} kind
 *   `not-finite`: became NaN or infinite. `jump`: something that moves went over
 *   ten times as far in one frame as in those around it. `wraps`: such jumps,
 *   all alike, over its whole range (an angle past a full turn). `chatter`: back
 *   and forth every frame, twelve frames or more. `runaway`: a thousandfold
 *   growth, larger every frame. `stops`: changed every frame, and then not at
 *   all for thirty or more. `type`: became another type.
 * @property {string} channel
 * @property {number} frame       the first frame it shows; frames count from 0, the first after `watch`
 * @property {number} time        `performance.now()` at that frame
 * @property {string} message
 * @property {*} from             the value before
 * @property {*} to               the value then
 * @property {number[]} frames    every jump's frame, or where a stretch starts and ends
 * @property {string} [by]        the line that wrote it, of an `[object, 'property']`
 * @property {string[]} alongside what else went wrong or took a step on that frame or the one before
 */

/**
 * @typedef {Object} EyeWatchReport
 * @property {number} frames
 * @property {number} seconds
 * @property {EyeWatchFinding[]} findings   in the order they came: the first is where to start
 * @property {{name: string, kind: string, first: *, last: *, min?: number, max?: number, changes: number, spark?: string, steps?: {frame: number, from: *, to: *, by?: string}[], writers?: {at: string, count: number}[]}[]} channels
 *   `steps` lists every change of one that changed at most 20 times;
 *   `writers` the lines that changed an `[object, 'property']`, the busiest first
 * @property {string} text        all of it, to print
 */

/**
 * Looks at values at the end of every frame, and says which went wrong, on
 * which frame, what else happened then and which line of code did it. For a
 * thing that jumps, shakes, flies off, sticks or turns to NaN, in place of
 * printing numbers and reading them.
 *
 * Each name has a function that reads the value, or `[object, 'property']`,
 * which also notes every line that changes the property (until `stop()`, which
 * puts the property back as it was). A value is a number, a flag or a string; of
 * a vector, an array (64 at most) or a record, each such entry is watched, as
 * `name.x`. Up to 256 values and 36000 frames.
 *
 * @example
 *   const w = bro.eye.watch({ car: () => car.position, speed: [car, 'speed'], gear: [car, 'gear'] });
 *   for (let i = 0; i < 300; i++) advanceTime(16);
 *   console.log(w.stop().text);
 *   // 300 frames, 4.78 s; 1 thing to look at, in the order they came
 *   //   frame 141  car.y  jump: goes from 0.52 to 3.1 in one frame, 84 times the steps around it
 *   //       with it: gear 2 → 3
 *   //   ...
 * @param {Object<string, function(): *|[Object, string]>} what
 * @returns {{report: function(): EyeWatchReport, stop: function(): EyeWatchReport}}
 */
bro.eye.watch = function(what) {};

/**
 * @typedef {Object} EyeStyleDeclaration
 * @property {string} property  As written: the property asked of, or a shorthand of it.
 * @property {string} value  As written.
 * @property {string} gives  What it says of the property asked of (a shorthand's part of it).
 * @property {boolean} important
 * @property {string|null} selector  Null for a style attribute's and an SVG attribute's.
 * @property {number[]|null} specificity  [ids, classes, types].
 * @property {string|null} layer  The `@layer` it is in.
 * @property {string} origin  `page`, `viewer` (the user's own sheet), `bro` (its default sheet), `style attribute`,
 *   or `attribute` (SVG's `fill="red"`).
 * @property {string|null} file  A `<style>` of the page is in the page's file; one a script made is `<style>` or `<style#id>`.
 * @property {number|null} line
 * @property {string} [lost]  Of one that was beaten, by what: `importance`, `origin`, `layer`, `inline` (the winner is
 *   in the style attribute), `specificity`, `order` (the winner comes later), or `invalid`: the property cannot take
 *   that value.
 */

/**
 * @typedef {Object} EyeStyle
 * @property {string} property  The CSS name of what was asked of.
 * @property {string} computed  Its value now, as getComputedStyle gives it (a running animation's included).
 * @property {string} from  `declared` on the element, `inherited`, or `initial`: nothing says anything of it.
 * @property {Element} element  The one it is declared on: when inherited, one further up.
 * @property {EyeStyleDeclaration|null} winner
 * @property {EyeStyleDeclaration[]} beaten  The strongest first.
 */

/**
 * Where an element's value of a CSS property comes from: the declaration that
 * won, with its file and line, and each it beat and why.
 *
 * @example
 *   const s = bro.eye.style(document.querySelector('#save'), 'color');
 *   `${s.winner.selector} at ${s.winner.file}:${s.winner.line}`;  // 'button.primary at .../app.css:41'
 *   s.beaten.map((d) => `${d.value}: ${d.lost}`);                 // ['gray: specificity', 'black: origin']
 * @param {Element} element
 * @param {string} property  `margin-left`, `marginLeft` or `--gap`. A shorthand throws, naming what it is made of.
 * @returns {EyeStyle}
 */
bro.eye.style = function(element, property) {};

/**
 * Pure-geometry surface-hugging audit: measures signed closest distance from `subject` mesh vertices
 * to `surface` mesh BVHs in world space (`p95Gap`, `airGapFrac`, `penetratingFrac`, `worstPoint`).
 * @param {Object} scene
 * @param {{pairs: {subject: string, surface: string|string[], maxGap?: number, minGap?: number, maxSamples?: number}[], sheetWidth?: number, sheetHeight?: number, path?: string}} opts
 * @returns {{ok: boolean, width: number, height: number, pairs: {subject: string, surfaceCount: number, sampleCount: number, minGap: number, p50Gap: number, p95Gap: number, maxGap: number, airGapFrac: number, penetratingFrac: number, worstPoint: number[], ok: boolean}[], path?: string}}
 */
bro.eye.conformance = function(scene, opts) {};

/**
 * Unified 4D physical-world perceptual critic over a live SceneGraph: evaluates
 * GPU-grounded radiometry (fireflies, enclosed light leaks), 3D reflected-ray
 * reflection plausibility & screen-edge smear, 3D surface-anchored temporal
 * stability (`ViewInspector` shimmer + full-res 16x16 tile flicker), and
 * cross-modal audio-visual coherence (`WorldAcoustics` enclosure/wall occlusion +
 * `bro.ear.spatial` binaural azimuth & AV-sync offset).
 * @param {Object} scene
 * @param {{frames?: number, dtMs?: number, radiometry?: boolean, reflections?: boolean, audio?: boolean, step?: (frameIndex: number, dtMs: number) => void, expectedAudioPosition?: number[], audioClip?: {samples: Float32Array, sampleRate: number, channels?: number}}} [opts]
 * @returns {{ok: boolean, score: number, errorCount: number, warningCount: number, width: number, height: number, radiometry: Object, reflections: Object, temporal: Object, audiovisual: Object, issues: Object[]}}
 */
bro.eye.world = function(scene, opts) {};

/**
 * @typedef {Object} EyeGaitLeg
 * @property {number} leg
 * @property {number} stances - stances begun and ended while watched
 * @property {number} slipMax - m, the most its foot slid over one stance
 * @property {number} slipMean - m, the mean over its stances
 * @property {number} sinkMax - m, the deepest its sole went into the ground
 * @property {number} floatMax - m, the farthest its sole stood off the ground while it stood
 * @property {number} scuffMin - m, the lowest its sole went while it swung (below 0: through the ground)
 * @property {number} stretchedFrac - the share of steps it stood stretched past its reach
 */

/**
 * @typedef {Object} EyeGaitIssue
 * @property {'slip'|'sink'|'float'|'scuff'|'stretch'|'pop'} kind - the worst of each kind, per leg or bone
 * @property {number} [leg]
 * @property {string} [bone] - for a pop
 * @property {number} step - the step it was worst at
 * @property {number} value - m
 * @property {number[]} at - where (world)
 */

/**
 * How well a creature's rig keeps its feet, over `steps` steps of `dt` s: each step `step(k, dt)`
 * moves it on (set its going, turn, poses; step it if it steps manually), or with no `step` the
 * rig steps itself. It judges the pose as made, not as meant: each leg's foot bone (its sole its
 * rest height below it) against the creature's Ground. A standing foot that slides more than
 * `slipTol` over a stance (default 0.01 m), a sole that sinks past `sinkTol` (0.01) or, standing,
 * stands off the ground past `floatTol` (0.015), a swinging one that scuffs through it mid-swing,
 * a leg left standing stretched past its reach (reported, not a fault), and every bone that leaves
 * the path its last two steps set by more than `popTol` (0.006 m) and turns straight back (jitter),
 * or by three times it (a jump). `ok` is no fault but stretch.
 * @param {Creature} creature
 * @param {{steps?: number, dt?: number, step?: (k: number, dt: number) => void, slipTol?: number, sinkTol?: number, floatTol?: number, popTol?: number}} [opts]
 * @returns {{ok: boolean, steps: number, legs: EyeGaitLeg[], popCount: number, worstPop: number, worstBone: string|null, issues: EyeGaitIssue[]}}
 *
 * @example
 *   const r = bro.eye.gait(deer, { steps: 600, step: (k, dt) => { deer.going = k < 300 ? 1.2 : 4; deer.step(dt); } });
 *   assert(r.ok, JSON.stringify(r.issues));
 */
bro.eye.gait = function(creature, opts) {};
