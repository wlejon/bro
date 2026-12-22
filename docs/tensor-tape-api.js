// =============================================================================
// bro.tensor.createTape & Zero-Copy Shared Tensor/Engine Buffers
// =============================================================================
//
// Unified reverse-mode differentiable tape bridging `bro.tensor` neural ops and
// `bro.kernel` `.bk` physical simulation VJPs, plus zero-copy VRAM sharing
// between `bro.tensor.GpuTensor` and engine `KernelBuffer`s (`setVertexBuffer`,
// `setInstanceRows`, `bro.dynamics`, `captureGBufferTensors`).

const gpu = bro.tensor;

// -----------------------------------------------------------------------------
// Zero-Copy Shared Tensor <-> Engine KernelBuffer
// -----------------------------------------------------------------------------

/**
 * Allocate a single physical GPU (or CPU) buffer shared zero-copy between a
 * `bro.tensor.GpuTensor` and an engine `KernelBuffer` usable directly by
 * `MeshNode.setVertexBuffer`, `InstancedMeshNode.setInstanceRows`, custom `.bk`
 * shaders, `bro.dynamics` (`syncColliders`, `applyImpulsesBatch`), and
 * `bro.kernel.dispatch`.
 *
 * `zeroCopy` is false when the tensor's device cannot share the engine's
 * memory: the bytes are then copied by `syncToEngine` / `syncToTensor`. For a
 * GPU device asked for, `why` says what stood in the way (the tensor's GPU is
 * not the engine's Vulkan device; the engine cannot export memory; an export
 * or import failed). `table.packToShared` gives the same two fields.
 *
 * Also aliased as `bro.kernel.createSharedTensor(rows, cols?, options?)`.
 * Passing `shared.tensor` to `bro.kernel.fromTensor(shared.tensor)` returns
 * the same engine-backed `KernelBuffer` without copying.
 *
 * @param {number} rows
 * @param {number} [cols=1]
 * @param {{ dtype?: string, device?: string }} [options]
 * @returns {{
 *   buffer: KernelBuffer,
 *   tensor: GpuTensor,
 *   rows: number,
 *   cols: number,
 *   byteLength: number,
 *   zeroCopy: boolean,
 *   why?: string,
 *   syncToEngine(): object,
 *   syncToTensor(): object
 * }}
 */
bro.tensor.createSharedBuffer(rows, cols, options);
bro.kernel.createSharedTensor(rows, cols, options);

// -----------------------------------------------------------------------------
// Unified Neural + Physical `.bk` Differentiable Tape (`bro.tensor.createTape`)
// -----------------------------------------------------------------------------

/**
 * Class for unified reverse-mode differentiable tapes bridging `bro.tensor`
 * neural ops and zero-copy `bro.kernel` `.bk` physical simulation VJPs.
 * Created via `bro.tensor.createTape()`.
 */
class DiffTape {
    /** Register a trainable `GpuTensor` parameter (deduplicated). Returns `tensor`. */
    param(tensor) {}

    /**
     * Register trainable runtime `@knob` names (`f32` or `vec{2,3,4}<f32>`) on a
     * `KernelModule` compiled with `{ runtimeKnobs: true }`.
     * Gradients accumulate via synthesized VJP kernels and `adamStep()`/`sgdStep()`
     * update the module + its derived VJP kernels in place with zero recompilation.
     */
    knobs(mod, knobNames) {}

    /** Start a new forward recording (reuses arena-pooled output tensors). */
    begin() {}

    /** Alias for `begin()`. */
    reset() {}

    /** Zero all registered parameter and `@knob` gradients. */
    zeroGrad() {}

    /** Return the latest accumulated gradient `GpuTensor` (or `null` if untracked). */
    gradOf(tensor) {}

    /**
     * Latest accumulated `dL/d(knob)`: returns a `number` for scalar `f32` knobs
     * or a `number[]` of length 2..4 for `vec{2,3,4}<f32>` knobs.
     */
    knobGrad(mod, knobName) {}

    /**
     * Current runtime `@knob` value: `number` for scalar `f32`, or `number[]`
     * of length 2..4 for `vec{2,3,4}<f32>`.
     */
    knobValue(mod, knobName) {}

    /** Differentiable dense layer: `(B, in) -> (B, out)` or `(in, 1) -> (out, 1)`. `bOrNull` may be `null`. */
    linear(W, bOrNull, X) {}

    relu(X) {}
    tanh(X) {}
    sigmoid(X) {}
    silu(X) {}
    gelu(X) {}
    add(A, B) {}
    sub(A, B) {}
    mul(A, B) {}
    scale(X, alpha) {}

    /**
     * Dispatch a void `@kernel @grid(D)` `.bk` simulation step zero-copy over
     * `GpuTensor` arguments and record its synthesized reverse-mode VJP
     * (supporting dynamic `while`/`for` loops via per-iteration checkpointing
     * and subgroup-reduced `@knob` atomics).
     * Omit a single trailing `write_store<f32, D>` argument to auto-allocate and
     * return an arena output tensor (use `opts.outShape: [rows, cols]` when the
     * output tensor shape differs from `[gridTotal, 1]`).
     *
     * @param {object} mod
     * @param {string} fnName
     * @param {number|number[]} gridShape
     * @param {Array} args
     * @param {{ stores?: string[], knobs?: string[], outShape?: [number, number], maxLoopIters?: number, subgroupReduceKnobs?: boolean }} [opts]
     */
    kernel(mod, fnName, gridShape, args, opts) {}

    /**
     * Evaluate and differentiate a scalar-returning `.bk` grid loss
     * `pub fn fnName(...) -> f32` summed across `gridShape`.
     * @param {object} mod
     * @param {string} fnName
     * @param {number|number[]} gridShape
     * @param {Array} args
     * @param {{ maxLoopIters?: number, subgroupReduceKnobs?: boolean }} [opts]
     * @returns {number}
     */
    kernelLoss(mod, fnName, gridShape, args, opts) {}

    // ---- Neural, Vision, Sequence, Spatial & Spectral Differentiable Ops ----
    matmul(A, B) {}
    conv2d(X, W, biasOrNull, opts) {}
    convTranspose2d(X, W, biasOrNull, opts) {}
    convTranspose1d(X, W, biasOrNull, opts) {}
    layernorm(X, gamma, beta, opts) {}
    rmsnorm(X, gamma, opts) {}
    groupNorm(X, gamma, beta, opts) {}
    batchNorm(X, gamma, beta, runningMean, runningVar, opts) {}
    softmax(logits) {}
    flashAttention(Q, K, V, opts) {}
    rope(X, opts) {}
    swiglu(X) {}
    geglu(X, opts) {}
    gatherRows(table, idxTensor) {}
    embedding(table, idxTensor) {}
    l2Norm(X, opts) {}
    resblock(X, paramsObj, opts) {}

    exp(X) {}
    log(X) {}
    sin(X) {}
    cos(X) {}
    sqrt(X) {}
    rsqrt(X) {}
    neg(X) {}
    abs(X) {}
    div(A, B) {}
    pow(X, exponent) {}
    geluExact(X) {}
    quickGelu(X) {}
    leakyRelu(X, negativeSlope) {}
    elu(X, alpha) {}
    pixelNorm(X, eps) {}
    snake(X, alpha, betaOrNull, opts) {}

    pad2d(X, opts) {}
    slice2d(X, opts) {}
    interp2d(X, opts) {}
    maxPool2d(X, opts) {}
    adaptiveAvgPool2d(X, opts) {}
    concatRows(tensors) {}
    nchwToSequence(X, opts) {}
    sequenceToNchw(X, opts) {}

    rfft(X) {}
    irfft(X, len) {}
    stft(signal, window, opts) {}
    complexAbs(Z) {}

    /** Differentiable scalar sum `sum(X)` for custom losses. @returns {number} */
    sumLoss(X) {}
    /** Differentiable scalar mean `mean(X)` for custom losses. @returns {number} */
    meanLoss(X) {}

    // ---- Composability, Checkpointing, Implicit Diff, Verified Trace & Graph Capture ----

    /**
     * Record a custom forward+backward operation (`bwdFn(dOut, saved)` returns
     * input gradient `GpuTensor` or `GpuTensor[]`).
     */
    customVjp(inputs, fwdFn, bwdFn) {}

    /**
     * Gradient checkpointing: runs `fn(...inputs)` without storing intermediate
     * tensors on forward, then replays `fn` on backward to compute exact gradients.
     */
    checkpoint(inputs, fn) {}

    /**
     * Implicit differentiation (Implicit Function Theorem): iterates `stepFn(x)`
     * without tape until fixed-point convergence `x* = f(x*, theta)`, then solves
     * the linear adjoint fixed point on backward in constant memory.
     * @param {GpuTensor} init
     * @param {function(GpuTensor): GpuTensor} stepFn
     * @param {{ maxIters?: number, tol?: number, bwdMaxIters?: number, bwdTol?: number }} [opts]
     */
    fixedPoint(init, stepFn, opts) {}

    /**
     * Compile, cache, and execute a formally verified fused forward+backward
     * `TraceDAG` kernel (`mirEquivProven`, `spirvPtxEquivProven`, `nanSafeProven`).
     * Each entry in `ops` is `[opName, ...nodeIndicesOrScalars]`.
     */
    trace(inputs, ops) {}

    /**
     * Formal verification certificate from the most recent `tape.trace(...)` call.
     * @returns {{ mirEquivProven: boolean, spirvPtxEquivProven: boolean, nanSafeProven: boolean, allProven: boolean, forwardNodeCount: number, rawBackwardNodeCount: number, loweredBackwardNodeCount: number, spirvWordCount: number, ptxByteCount: number, diagnostic: string } | null}
     */
    lastTraceVerification() {}

    /**
     * Compute second-order Hessian-vector product `H * v` for `params` along `tangents`.
     * @returns {GpuTensor[]}
     */
    hvp(params, lossFn, tangents, opts) {}

    /** Auto-batch `fn` across rows of `batchedInputs` while preserving gradients. */
    vmap(fn, batchedInputs) {}

    /** Set AMP loss scaling factor (default `1.0`). */
    setLossScale(scale) {}

    /** Divide registered param and `@knob` grads by `lossScale` and check finiteness. */
    unscaleGrads() {}

    /** Global L2 gradient norm across all registered params and `@knob`s. @returns {number} */
    gradNorm() {}

    /** Clip global L2 gradient norm in place across all params and `@knob`s. Returns pre-clip norm. */
    clipGradNorm(maxNorm) {}

    /**
     * Capture a fixed-shape training step into a replayable Vulkan/CUDA GPU graph
     * (falls back to eager replay on CPU or when host syncs are present).
     * @returns {{ launch(): void, reset(): void, isCaptured: boolean, device: string }}
     */
    captureStep(stepFn) {}

    /**
     * Differentiable GPU-resident 3D EWA Gaussian splat renderer returning a
     * `(width * height, 4)` FP32 `GpuTensor` of linear RGBA pixels (row-major
     * top-to-bottom matching `scene.captureTensor({ dtype: 'f32', target: 'hdr' })`).
     *
     * `splats` must be an `(N, 16)` FP32 `GpuTensor` in the canonical 64-byte layout
     * `[center.xyz, opacity, scale.xyz, 0, quat.xyzw, color.rgb, 0]`, directly matching
     * `bro.tensor.createSharedBuffer(N, 16)` and `GaussianSplatNode.prototype.setSplatBuffer`.
     *
     * `cameraOrScene` may be a `SceneGraph` (uses its active camera view & projection)
     * or an object `{ position|eye, target, up?, fov|fovY?, near?, far?, background?, view?, proj? }`.
     *
     * Each pixel is the splats' colours blended front to back over `background`
     * (`[r, g, b]` or `[r, g, b, a]`; a three-number background is opaque, `a = 1`;
     * none is `[0, 0, 0, 0]`). Its alpha is `coverage + (1 - coverage) * a`, so
     * leave `background` out, or give it `a = 0`, to read how much of each pixel
     * the splats cover. Colours are carried as given, negative ones too, so the
     * same splats can be drawn with depth, normals or any per-splat value in
     * place of colour.
     *
     * @param {GpuTensor} splats - `(N, 16)` FP32 splat parameters
     * @param {Object} cameraOrScene - `SceneGraph` or camera descriptor
     * @param {number} width - output width in pixels
     * @param {number} height - output height in pixels
     * @returns {GpuTensor} `(width * height, 4)` FP32 linear RGBA image tensor
     */
    splatRender(splats, cameraOrScene, width, height) {}

    /**
     * Differentiable GPU-resident visual perceptual loss matching `bro.eye`:
     * smooth Oklab DeltaE + local 5x5 windowed SSIM on Oklab luminance L +
     * 10-zone Ansel Adams exposure 1D Wasserstein-1 (CDF EMD) + multi-scale
     * Oklab spatial gradient structure. Exact separate VJPs for `pred` and
     * (when tracked) `target`.
     *
     * @param {GpuTensor} predImg - `(H*W, 3|4)` FP32 image tensor
     * @param {GpuTensor} targetImg - `(H*W, 3|4)` FP32 reference image tensor
     * @param {{width?: number, height?: number, inputSpace?: 'linear'|'srgb', deltaEWeight?: number, ssimWeight?: number, exposureWeight?: number, edgeWeight?: number}} [opts]
     * @returns {number}
     */
    perceptualLoss(predImg, targetImg, opts) {}

    /**
     * Differentiable parallel GPU physical modal impact synthesizer matching
     * `bro.audio`'s modal resonator bank. `modesTensor` is an `(M, 4)` FP32
     * `GpuTensor` where each row is `[freqHz, t60Sec, gain, phase]`.
     *
     * @param {GpuTensor} modesTensor - `(M, 4)` FP32 modal resonator parameters
     * @param {number} numSamples - output length in mono samples
     * @param {{sampleRate?: number, contactSec?: number}} [opts]
     * @returns {GpuTensor} `(numSamples, 1)` FP32 mono waveform tensor
     */
    modalSynth(modesTensor, numSamples, opts) {}

    /**
     * Differentiable GPU-resident acoustic perceptual critic matching `bro.ear`:
     * multi-resolution Hann STFT -> 48-band Bark-warped log-power + Zwicker
     * specific-loudness (`E^0.23`), Long-Term Average Bark Spectrum (LTAS),
     * and frame log-RMS temporal decay envelope loss. Each band's power is that
     * of every DFT bin it overlaps (bands evenly spaced in Bark from ~60 Hz to
     * min(12 kHz, 0.45 sampleRate)), as a share of the signal's power: a noise
     * is measured over all of a band's width, and a tone wherever it falls in it.
     *
     * @param {GpuTensor} predWave - `(N, 1)` or `(1, N)` FP32 waveform tensor
     * @param {GpuTensor} targetWave - `(N, 1)` or `(1, N)` FP32 target waveform tensor
     * @param {{sampleRate?: number, envWeight?: number, barkWeight?: number, ltasWeight?: number}} [opts]
     * @returns {number}
     */
    audioPerceptualLoss(predWave, targetWave, opts) {}

    /**
     * Differentiable GPU-resident tiled triangle + Cook-Torrance GGX PBR mesh
     * rasterizer (SoftRas-class analytic smooth coverage, 16x16 tile binning,
     * bilinear UV texture sampling, and multi-light PBR shading via `.bk` BDA
     * kernels with compiler-synthesized vertex projection VJP).
     *
     * @param {GpuTensor} verts - `(V, 3)` FP32 world-space vertex positions
     * @param {GpuTensor|Int32Array|number[]} indices - `(F, 3)` triangle indices
     * @param {GpuTensor} pbrAttrs - `(V, 6)` FP32 `[albedo.rgb, roughness, metallic, emissive]`
     * @param {GpuTensor} light - `(L, 7)` FP32 `[dir.xyz, color.rgb, ambient]` (1 or more lights)
     * @param {GpuTensor} camera - `(1, 10)` FP32 `[eye.xyz, target.xyz, up.xyz, fovYDeg]`
     * @param {{width: number, height: number, sigma?: number, gamma?: number, zRef?: number, background?: number[], uvs?: GpuTensor, texture?: GpuTensor, texWidth?: number, texHeight?: number}} opts
     * @returns {GpuTensor} `(height * width, 4)` FP32 linear RGBA image tensor
     */
    rasterizeMesh(verts, indices, pbrAttrs, light, camera, opts) {}

    /**
     * Differentiable GPU-resident $O(1)$-memory Path-Replay Backpropagation (PRB)
     * multi-bounce path tracer over spheres (`(S, 4)` `[cx, cy, cz, r]`) and PBR
     * materials (`(S, 6)` `[albedo.rgb, roughness, metallic, emissive]`).
     *
     * @param {GpuTensor} spheres - `(S, 4)` FP32 sphere geometry
     * @param {GpuTensor} materials - `(S, 6)` FP32 material attributes
     * @param {GpuTensor} light - `(1, 6)` FP32 point light `[position.xyz, color.rgb]`
     * @param {GpuTensor} camera - `(1, 10)` FP32 `[eye.xyz, target.xyz, up.xyz, fovYDeg]`
     * @param {{width: number, height: number, spp?: number, maxBounces?: number, seed?: number, shadowSoftness?: number}} opts
     * @returns {GpuTensor} `(height * width, 4)` FP32 linear RGBA image tensor
     */
    traceRays(spheres, materials, light, camera, opts) {}

    /**
     * Differentiable GPU-resident flat-BVH triangle-mesh $O(1)$-memory Path-Replay
     * Backpropagation (PRB) multi-bounce path tracer supporting full arbitrary
     * triangle meshes with per-triangle PBR materials and multi-bounce diffuse/GGX
     * indirect lighting.
     *
     * @param {GpuTensor} verts - `(V, 3)` FP32 world-space vertex positions
     * @param {GpuTensor|Int32Array|number[]} indices - `(F, 3)` triangle indices
     * @param {GpuTensor} materials - `(M, 6)` FP32 `[albedo.rgb, roughness, metallic, emissive]`
     * @param {GpuTensor} light - `(1, 6)` FP32 point light `[position.xyz, color.rgb]`
     * @param {GpuTensor} camera - `(1, 10)` FP32 `[eye.xyz, target.xyz, up.xyz, fovYDeg]`
     * @param {{width: number, height: number, spp?: number, maxBounces?: number, seed?: number, shadowSoftness?: number, triMaterials?: GpuTensor|Int32Array|number[]}} opts - `triMaterials` gives each of the `F` triangles its row of `materials` (default: all row 0)
     * @returns {GpuTensor} `(height * width, 4)` FP32 linear RGBA image tensor
     */
    traceMeshRays(verts, indices, materials, light, camera, opts) {}

    /**
     * Differentiable GPU-resident multi-step parallel Jacobi XPBD soft/cloth/particle
     * physics + smooth SDF-contact/friction rollout with $O(\sqrt{T})$ GPU strided
     * checkpointing and exact reverse-mode VJP through `pos0`, `vel0`, `forces`,
     * `constraints` (`(C, 4)` `[i, j, restLen, compliance]`), and `obstacles`
     * (`(O, 4)` spheres `[cx, cy, cz, radius]`, at most 16 while the tape records).
     *
     * @param {GpuTensor} pos0 - `(N, 3)` FP32 initial positions
     * @param {GpuTensor} vel0 - `(N, 3)` FP32 initial velocities
     * @param {GpuTensor} invMass - `(N, 1)` FP32 inverse masses (0 = pinned)
     * @param {GpuTensor|null} forces - `(N, 3)` or `(steps*N, 3)` FP32 external forces
     * @param {GpuTensor|null} constraints - `(C, 4)` FP32 distance constraints
     * @param {GpuTensor|null} obstacles - `(O, 4)` FP32 sphere SDF obstacles; the ground plane is `opts.groundY`
     * @param {{steps?: number, dt?: number, substeps?: number, damping?: number, gravity?: number[], groundY?: number, contactBeta?: number, friction?: number, xpbdIters?: number, omega?: number, checkpointStride?: number}} [opts] - no ground without `groundY`; a higher `contactBeta` (default 40) is a harder contact
     * @returns {{pos: GpuTensor, vel: GpuTensor, numCheckpoints: number}} final `(N, 3)` position & velocity tensors
     */
    physicsRollout(pos0, vel0, invMass, forces, constraints, obstacles, opts) {}

    /**
     * Reference-free differentiable image-statistics loss on a `(H*W, 3|4)` FP32 image
     * tensor. Each target given adds a weighted squared distance: mean luma
     * (`targetLuminance`), luma standard deviation (`targetContrast`), mean RGB
     * (`targetColor`), mean mask (`targetCoverage`) and the mask's centroid in [0, 1]
     * image coordinates (`targetCentroid`). The mask is the alpha channel for 4-column
     * images, else luma. `tvWeight` adds total variation. These are simple moments in
     * the spirit of `bro.eye`'s critics; it does not run `bro.eye`'s own analysis.
     *
     * @param {GpuTensor} img - `(H*W, 3|4)` FP32 image tensor
     * @param {{width: number, height: number, targetLuminance?: number, targetContrast?: number, targetColor?: number[], targetCoverage?: number, targetCentroid?: number[], luminanceWeight?: number, contrastWeight?: number, colorWeight?: number, coverageWeight?: number, centroidWeight?: number, tvWeight?: number}} opts
     * @returns {number}
     */
    eyeCriticLoss(img, opts) {}

    /**
     * Reference-free differentiable `bro.ear` acoustic critic loss evaluating
     * target RMS loudness, spectral centroid, spectral flatness, and log-RMS
     * temporal decay slope directly on a mono `(N, 1)` FP32 waveform tensor.
     *
     * @param {GpuTensor} wave - `(N, 1)` or `(1, N)` FP32 mono waveform tensor
     * @param {{sampleRate?: number, targetRms?: number, targetCentroidHz?: number, targetFlatness?: number, targetDecay?: number, maxBins?: number, rmsWeight?: number, centroidWeight?: number, flatnessWeight?: number, decayWeight?: number}} [opts]
     * @returns {number}
     */
    earCriticLoss(wave, opts) {}

    /**
     * Closed-loop gradient-based optimizer (`Adam` or `SGD` with cosine LR decay
     * and gradient clipping) driving `stepFn(tape)` to minimize any differentiable
     * loss built on this tape (`eyeCriticLoss`, `earCriticLoss`, `perceptualLoss`, etc.).
     *
     * @param {function(DiffTape): number} stepFn
     * @param {{steps?: number, lr?: number, minLr?: number, clipGradNorm?: number, optimizer?: 'adam'|'sgd', targetLoss?: number}} [opts] - defaults 30 steps of Adam, lr 0.05
     * @returns {{converged: boolean, steps: number, initialLoss: number, finalLoss: number, bestLoss: number, history: number[]}}
     */
    fitGrad(stepFn, opts) {}

    /**
     * Differentiable 2D vector shape rasterizer with analytic rounded-box,
     * circle, and quadratic-Bezier stroke SDF coverage and alpha compositing.
     * `shapes` is `(S, 8)` FP32 `[type(0=rrect,1=circle,2=qbez), p0..p5, strokeOrRadius]`;
     * `colors` is `(S, 4)` FP32 `[r, g, b, a]`.
     *
     * @param {GpuTensor} shapes - `(S, 8)` FP32 vector primitives
     * @param {GpuTensor} colors - `(S, 4)` FP32 RGBA colors
     * @param {{width: number, height: number, aaWidth?: number, background?: number[]}} opts
     * @returns {GpuTensor} `(height * width, 4)` FP32 RGBA image tensor
     */
    rasterizeVector(shapes, colors, opts) {}

    /**
     * Differentiable smooth CSS Flexbox layout solver.
     * `items` is `(N, 6)` FP32 `[basisW, basisH, grow, shrink, marginX, marginY]`;
     * `container` is `(1, 4)` FP32 `[width, height, gap, padding]`. The boxes are
     * the shapes `rasterizeVector` takes.
     *
     * @param {GpuTensor} items - `(N, 6)` FP32 flex item styles
     * @param {GpuTensor} container - `(1, 4)` FP32 container geometry
     * @param {{direction?: 'row'|'column', align?: 'start'|'center'|'stretch', beta?: number}} [opts]
     * @returns {GpuTensor} `(N, 4)` FP32 resolved `[cx, cy, halfW, halfH]` layout boxes
     */
    layoutSolve(items, container, opts) {}

    // ---- Live Engine Differentiation (`LiveBinding`: SceneGraph, Box3D, DOM) ----

    /** Pull all live-bound engine properties (`SceneNode`, `DynamicsWorld`, DOM) into their tape parameter tensors. */
    syncLive() {}

    /** Push all live-bound parameter tensors back into their live engine objects (also called automatically by `adamStep`/`sgdStep`). */
    pushLive() {}

    /**
     * Bind a live `SceneNode` (`MeshNode`, `SkinnedMeshNode`, `GaussianSplatNode`,
     * `GroupNode`, `LightNode`, `CameraNode`) property as a trainable `GpuTensor`
     * parameter on this tape. Optimizer steps mutate the live node in place.
     *
     * Supported properties:
     * - Transform: `'position'`, `'rotation'`, `'scale'`
     * - PBR material: `'albedo'`, `'roughness'`, `'metallic'`, `'emissive'`, `'albedoMap'` (`(H*W, 3)` FP32 RGB texture synced to `MeshNode.setBaseColorTexture`)
     * - Skeletal skinning: `'skinPalette'` (`(B, 16)` FP32, one 4x4 skinning matrix per bone, on `SkinnedMeshNode`)
     * - Gaussian splats: `'splats'` (`(N, 16)` FP32 splat parameters on `GaussianSplatNode`)
     * - Lights / camera: `'color'`, `'intensity'`, `'direction'`, `'fov'`
     *
     * @param {Object} node
     * @param {string} prop
     * @returns {GpuTensor}
     */
    bindSceneNode(node, prop) {}

    /**
     * Differentiably render a live `bro::scene::SceneGraph` (respecting full parent-child
     * transform hierarchies, bound node/material/light/camera parameters, per-mesh
     * `albedoMap` PBR textures, `SkinnedMeshNode` `skinPalette` linear blend skinning,
     * and alpha-over composited `GaussianSplatNode` layers) through either the GPU tiled
     * SoftRas+PBR rasterizer (`mode: 'raster'`) or GPU flat-BVH PRB path tracer
     * (`mode: 'pathtrace'`).
     *
     * @param {Object} scene - live `SceneGraph`
     * @param {{width: number, height: number, mode?: 'raster'|'pathtrace', sigma?: number, gamma?: number, zRef?: number, ambient?: number, spp?: number, maxBounces?: number, seed?: number, background?: number[]}} opts
     * @returns {GpuTensor} `(height * width, 4)` FP32 linear RGBA image tensor
     */
    renderScene(scene, opts) {}

    /**
     * Fit Gaussian splats to several views by device-resident per-attribute Adam
     * (compiled `.bk` `splat_adam_step` kernel) on the photometric MSE of
     * `splatRender` against each view's target. Splats, Adam moments, gradient
     * accumulators, and the MSE gradient stay on-device; host round-trips
     * (`hostSyncs`) occur only every `densifyInterval` steps until `densifyUntil`
     * (for clone/split/prune compaction) and on optional final write-back to a
     * live `GaussianSplatNode`. The loss is read back (a wait on the GPU) only on
     * the first and last steps, for `initialLoss` and `finalLoss`. On densification steps, a splat whose mean
     * positional gradient is over `gradThresh` is cloned when small or split
     * along its largest scale axis when over `splitScale`, and one with opacity
     * under `minOpacity` is pruned, keeping at most `maxSplats`. Each view is
     * `{ camera, target, width, height }` (`camera` as for `splatRender`;
     * `target` a `(width * height, 4)` GpuTensor or a Float32Array of that
     * length). Start from a `(N, 16)` FP32 tensor or a `GaussianSplatNode`; the
     * result is written back to that node, or to `opts.node`. `posLr`, `scaleLr`,
     * `opacityLr`, `rotLr` and `colorLr` default to 0.5, 0.35, 1, 0.4 and 1.2
     * times `lr`.
     *
     * @param {Array<{camera: Object, target: GpuTensor|Float32Array, width?: number, height?: number}>} views - width, height default 32
     * @param {GpuTensor|SceneNode} initSplatsOrNode
     * @param {{steps?: number, lr?: number, posLr?: number, scaleLr?: number, opacityLr?: number, rotLr?: number, colorLr?: number, densifyInterval?: number, densifyUntil?: number, gradThresh?: number, splitScale?: number, minOpacity?: number, maxSplats?: number, node?: SceneNode}} [opts] - defaults 120 steps, lr 0.03, densifyInterval 25, densifyUntil 3/4 of steps, gradThresh 5e-4, splitScale 0.18, minOpacity 0.02, maxSplats 2048
     * @returns {{splats: GpuTensor, initialLoss: number, finalLoss: number, initialCount: number, finalCount: number, cloned: number, split: number, pruned: number, steps: number, gpuResident: boolean, hostSyncs: number}}
     */
    fitSplats(views, initSplatsOrNode, opts) {}

    /**
     * Bind a live `bro.dynamics` body's starting state as trainable (1, 3) parameters on
     * this tape: `'position'` (body origin), `'velocity'` (centre of mass) and `'angular'`
     * (spin). `stepDynamics` writes them into the world before it steps, and optimiser
     * steps commit the updated values back. Binding the same body and prop again returns
     * the existing parameter.
     *
     * @param {Object} world - live `DynamicsWorld`
     * @param {number} bodyHandle - rigid body handle
     * @param {Array<'position'|'velocity'|'angular'>} props
     * @returns {{position?: GpuTensor, velocity?: GpuTensor, angular?: GpuTensor}}
     */
    bindDynamicsBody(world, bodyHandle, props) {}

    /**
     * Step a live `bro.dynamics` world `steps` times with the real Box3D solver and record
     * the steps for the gradient. Forces and torques (rows of 3, one per body) act through
     * every step. The gradient reaches forces, torques and bound starting state.
     *
     * The reverse pass differentiates box3d's ordered block-Gauss-Seidel soft-constraint
     * model across the full multi-step rollout (`b3DiffBackwardRollout`, box3d/diff.h):
     * Box3D's sub-stepped integration (damping, implicit gyroscopic torque), warm-start
     * impulse carry across steps (joints and contacts), soft-constraint Baumgarte position
     * bias (`useBias=true`) followed by position integration and relaxation (`useBias=false`),
     * active contacts with sticking or Coulomb sliding friction (`-mu * sum(lam_n)`), and
     * rigid joints (distance with its spring off, ball, hinge, slider, weld). It holds each
     * step's set of active constraints and start-of-step constraint Jacobians (`dJ/dq`) fixed,
     * and treats bodies not listed as immovable. Against finite differences of the real solver
     * (see tests/tensor/test_diff_dynamics_live.js), free flight and frictionless or sliding
     * contacts agree within ~1%, gyroscopic spin ~5%, forces and torques on joints within ~3%
     * (~10% on a swinging ball joint), and starting positions agree closely for slider, weld,
     * stacked sticking bodies, and single-body resting/sliding contacts (~0.01% to ~9.5%);
     * stacked multi-body sliding friction and swinging ball/hinge starting positions (and
     * out-of-plane ball velocity) remain wider because `dJ/dq`, manifold solve order, and
     * sliding directions are held fixed across a step. Joints with no model here (wheel, motor, parallel, mover,
     * pogo, motion lock, tire, spring-enabled distance) are left out of the gradient and
     * counted in `unmodeledJoints`.
     *
     * @param {Object} world - live `DynamicsWorld`
     * @param {number|number[]} bodyHandles - body handle(s) to trace
     * @param {{steps?: number, dt?: number, substeps?: number, forces?: GpuTensor, torques?: GpuTensor, reg?: number, restoreAfter?: boolean}} [opts] -
     *   `reg` (default 1e-6) is added to the constraint system's diagonal relative to its largest entry;
     *   `restoreAfter` puts the bodies back where they started once the steps are recorded
     * @returns {{positions: GpuTensor, quaternions: GpuTensor, velocities: GpuTensor, angulars: GpuTensor,
     *   activeContacts: number, stickingContacts: number, slidingContacts: number, activeJoints: number,
     *   unmodeledJoints: number}} final state as (B, 3) / (B, 4) tensors; counts are summed over steps
     *   (contacts are points carrying normal impulse, sticking/sliding count manifolds)
     */
    stepDynamics(world, bodyHandles, opts) {}

    /**
     * Bind CSS properties of a live DOM `Element` as trainable parameters on this tape.
     * Props are camelCase or kebab-case: `width`, `height`, `padding` (all sides, which
     * must be equal), `paddingTop|Right|Bottom|Left`, `margin` (all sides, equal),
     * `marginTop|Right|Bottom|Left`, `gap` (row and column, equal), `rowGap`, `columnGap`,
     * `flexGrow`, `flexShrink`, `flexBasis` (must be a px length), `gridTemplateColumns`,
     * `gridTemplateRows`. Any other prop throws a TypeError. So does binding a shorthand
     * together with one of its longhands on the same element.
     *
     * The initial value is the engine's: its resolved style, and for width/height/padding/
     * margin the laid-out px size, measured in the element's `box-sizing` box. Each scalar
     * prop is a `(1, 1)` parameter. A grid template is one `(1, K)` parameter, one entry per
     * track, in that track's unit. Templates must be plain lists of `<n>fr` / `<n>px`
     * tracks, or binding throws a RangeError. `adamStep()` / `sgdStep()` write the values
     * back as inline styles, clamped at 0 except margins (e.g. `'0.55673fr 1.67020fr'`
     * for a template). `syncLive()` re-reads them from the element.
     *
     * @param {Element} element
     * @param {string[]} props
     * @returns {Object<string, GpuTensor>} the parameter for each prop, keyed as passed
     */
    bindDomStyle(element, props) {}

    /**
     * Child border boxes `[x, y, w, h]` of a `display: flex|inline-flex|grid|inline-grid`
     * container, relative to the container's border box, i.e. what
     * `getBoundingClientRect()` gives relative to the container's. The result is
     * differentiable with respect to every bound parameter on the container and its
     * children.
     *
     * The boxes come from replaying the engine's own layout steps on the resolved
     * styles. Flex: base and hypothetical sizes, min/max clamps, the grow/shrink freeze
     * loop, `justify-content`, and `align-items`/`align-self` (stretch, start, center,
     * end). Grid: `fr` and `px` tracks with their min-content floors, gaps,
     * `justify-content`/`align-content`, and `justify-self`/`align-self`, with
     * row-major auto-placement. Both include per-side padding, border, margins and
     * `box-sizing`. Bound parameters take their tensor values; everything else is
     * read from the engine. Gradients are the exact derivative of this piecewise
     * replay.
     *
     * Each axis is modelled when its layout is something the replay covers. If it is
     * not, the boxes on that axis are the engine's real ones, held as constants:
     * for example rows without a `grid-template-rows`, content-sized items, or an
     * auto-height container whose items size to their content. If a bound parameter
     * affects such an axis, the call throws a RangeError instead. It always throws
     * for `flex-wrap`, reverse directions, `direction: rtl`, `order`, explicit grid
     * placement, `grid-template-areas`, non-row `grid-auto-flow`, out-of-flow or
     * offset children, transforms, and text directly in the container. It also
     * throws for a binding on the container or a child that the layout does not
     * read, such as `flexGrow` on a grid item.
     *
     * @param {Element} containerEl
     * @returns {{boxes: GpuTensor, mode: 'flex'|'grid', modeled: {x: boolean, y: boolean}}}
     *   `boxes` is `(N, 4)` FP32. `modeled` says which axes were replayed rather than
     *   read from the engine.
     */
    solveDomLayout(containerEl) {}

    /**
     * Differentiable `bro.audio.SynthGraph` compiler: renders a compiled
     * `SynthGraph` to a `(numSamples, 1)` FP32 waveform tensor while backpropagating
     * analytical gradients through `brass::build_vjp` (compiled to a native C-ABI
     * thunk cached per graph plan) for oscillators, FM, SVF filters, envelopes,
     * shapers, modal resonators, exciters, stateful comb delay rings, and
     * multilayer gains.
     *
     * @param {Object} graph - compiled `bro.audio.SynthGraph` handle
     * @param {string[]} paramNames - parameter names in `graph` matching rows of `paramValues`
     * @param {GpuTensor} paramValues - `(P, 1)` FP32 parameter vector
     * @param {{numSamples?: number, sampleRate?: number, chunkFrames?: number, seed?: number, jitter?: boolean, excitations?: Array<{time: number, channel: number, mode: string, amplitude: number}>}} [opts]
     * @returns {GpuTensor} `(numSamples, 1)` FP32 mono waveform tensor
     */
    synthGraph(graph, paramNames, paramValues, opts) {}

    /**
     * Diagnostics from the most recent `tape.synthGraph(...)` call (whether Brass
     * MIR VJP compiled natively for every layer, parameter count, and sample count).
     * @returns {{usedMirVjp: boolean, paramCount: number, numSamples: number, sampleRate: number} | null}
     */
    lastSynthGraphInfo() {}

    /**
     * Differentiable 3D spatial audio propagation, executed on the tensor device
     * via compiled `.bk` GPU/CPU kernels directly over `GpuTensor` buffers (zero
     * host copies of the O(N) audio waveforms; only the 3-element pose vectors
     * are read to compute scalar acoustic parameters): gain `refDist / (refDist + d)`,
     * a level difference panning each ear by `sqrt((1 ∓ ildStrength·sinθ) / 2)`,
     * a fractional (linearly interpolated) delay of `d / speedOfSound` per ear
     * plus a sine-law time difference of `±(headRadius / speedOfSound)·sinθ / 2`,
     * and a one-pole lowpass whose pole is `1 - exp(-airAbsorp·d)` (at most 0.92),
     * where `d` is the distance and `θ` the source's angle off straight ahead
     * toward `listenerRight`. The gradient flows into `monoWave`, `sourcePos`,
     * `listenerPos` and `listenerRight`.
     *
     * @param {GpuTensor} monoWave - `(N, 1)` FP32 mono source waveform
     * @param {GpuTensor} sourcePos - `(1, 3)` FP32 3D world source position
     * @param {GpuTensor} listenerPos - `(1, 3)` FP32 3D world listener position
     * @param {GpuTensor|Object} [listenerRightOrOpts] - optional `(1, 3)` FP32 listener right vector (default `[1, 0, 0]`) or `opts`
     * @param {{sampleRate?: number, speedOfSound?: number, headRadius?: number, refDist?: number, airAbsorp?: number, ildStrength?: number}} [opts]
     * @returns {{stereo: GpuTensor, left: GpuTensor, right: GpuTensor}} `(N, 2)` interleaved stereo and `(N, 1)` per-ear FP32 waveforms
     */
    spatializeAudio(monoWave, sourcePos, listenerPos, listenerRightOrOpts, opts) {}

    /**
     * Differentiable hierarchical skeleton Forward Kinematics (FK): traverses a
     * topologically ordered bone tree (`-1 <= parents[b] < b`) with exact
     * analytical reverse-mode VJPs into `restLocalPos`, `restLocalQuat`,
     * `jointRot` (Euler XYZ `(B, 3)` radians or delta quaternion `(B, 4)`), and
     * optional `rootPos`. Outputs `(bonePos, boneQuat)` feed directly into
     * `tape.skinMesh(...)`, and optional `pushToNode` updates a live
     * `SkinnedMeshNode` via `setSkinningMatrices`.
     *
     * @param {number[]} parents - length-`B` topological parent indices (`-1` for root)
     * @param {GpuTensor} restLocalPos - `(B, 3)` FP32 local bone offsets
     * @param {GpuTensor} restLocalQuat - `(B, 4)` FP32 rest local orientations `[x, y, z, w]`
     * @param {GpuTensor} jointRot - `(B, 3)` Euler XYZ radians or `(B, 4)` delta quaternions
     * @param {{rootPos?: GpuTensor, bindPositions?: GpuTensor, pushToNode?: Object}} [opts]
     * @returns {{bonePos: GpuTensor, boneQuat: GpuTensor}}
     */
    skeletonFk(parents, restLocalPos, restLocalQuat, jointRot, opts) {}

    /**
     * GPU-resident differentiable skeletal mesh skinning (`.bk` kernels on
     * Vulkan/Metal/CPU) transforming rest-pose vertices via Linear Blend Skinning
     * (`mode: 'lbs'`) or Dual-Quaternion Skinning (`mode: 'dqs'`) with exact
     * reverse-mode VJPs into `restVerts`, `bonePos`, `boneQuat`, and `jointWeights`.
     *
     * @param {GpuTensor} restVerts - `(V, 3)` FP32 rest-pose vertex positions
     * @param {GpuTensor} bonePos - `(B, 3)` FP32 bone world translations
     * @param {GpuTensor} boneQuat - `(B, 4)` FP32 bone world quaternions `[x, y, z, w]`
     * @param {GpuTensor} jointIndices - `(V, 4)` FP32 per-vertex bone indices
     * @param {GpuTensor} jointWeights - `(V, 4)` FP32 per-vertex blend weights
     * @param {{mode?: 'lbs'|'dqs', bindPositions?: GpuTensor}} [opts]
     * @returns {GpuTensor} `(V, 3)` FP32 deformed vertex positions
     */
    skinMesh(restVerts, bonePos, boneQuat, jointIndices, jointWeights, opts) {}

    /**
     * Allocate a trainable FP32 LoRA adapter (`A`: `(rank, inDim)` Kaiming-uniform,
     * `B`: `(outDim, rank)` exact zeros so initial perturbation is 0) on the default
     * device and register both as tape parameters (unless `register: false`).
     * `mergeInto(Wbase)` / `unmergeFrom(Wbase)` fold/unfold `scale * (B @ A)` in place
     * on FP32/FP16/BF16 base weights directly on GPU.
     *
     * @param {number} inDim
     * @param {number} outDim
     * @param {number} rank
     * @param {{alpha?: number, initScale?: number, seed?: number, register?: boolean}} [opts]
     * @returns {{A: GpuTensor, B: GpuTensor, inDim: number, outDim: number, rank: number, alpha: number, scale: number, mergeInto(Wbase: GpuTensor): GpuTensor, unmergeFrom(Wbase: GpuTensor): GpuTensor}}
     */
    createLoraAdapter(inDim, outDim, rank, opts) {}

    /**
     * Differentiable LoRA / QLoRA linear layer:
     * `Y = X @ Wbase^T + bias + scale * ((X @ loraA^T) @ loraB^T)`.
     * Supports frozen FP32, FP16, BF16, and GGUF quantized (`Q4_K`/`Q8_0`/etc.)
     * `Wbase` with zero `dWbase` allocation unless `Wbase` is explicitly registered
     * as a trainable parameter.
     *
     * @param {GpuTensor} Wbase - `(outDim, inDim)` base weight matrix
     * @param {GpuTensor|null} biasOrNull - optional `(outDim, 1)` bias
     * @param {GpuTensor} loraA - `(rank, inDim)` FP32 low-rank projection A
     * @param {GpuTensor} loraB - `(outDim, rank)` FP32 low-rank projection B
     * @param {GpuTensor} X - `(B, inDim)` FP32 batched input
     * @param {{alpha?: number, scale?: number}} [opts]
     * @returns {GpuTensor} `(B, outDim)` FP32 output
     */
    loraLinear(Wbase, biasOrNull, loraA, loraB, X, opts) {}

    /**
     * Differentiable LoRA 2D convolution: frozen base `conv2d` plus a trainable
     * 1x1 low-rank channel adapter (`loraA`: `(rank, C_in)`, `loraB`: `(C_out, rank)`).
     * Requires spatial-preserving base stride/pad (`H_out == H && W_out == W`).
     *
     * @param {GpuTensor} X - `(N * C_in, H * W)` FP32 input feature map
     * @param {GpuTensor} Wbase - `(C_out, C_in * kH * kW)` base conv kernel
     * @param {GpuTensor|null} biasOrNull - optional `(C_out, 1)` bias
     * @param {GpuTensor} loraA - `(rank, C_in)` FP32 1x1 LoRA A weight
     * @param {GpuTensor} loraB - `(C_out, rank)` FP32 1x1 LoRA B weight
     * @param {{N?: number, C_in: number, C_out: number, H: number, W: number, kH?: number, kW?: number, stride?: number, pad?: number, dilation?: number, groups?: number, alpha?: number, scale?: number}} opts
     * @returns {GpuTensor} `(N * C_out, H * W)` FP32 output feature map
     */
    loraConv2d(X, Wbase, biasOrNull, loraA, loraB, opts) {}

    /**
     * Differentiable Pre-RMSNorm + RoPE + FlashAttention + SwiGLU Transformer block
     * with per-projection LoRA adapters and optional activation checkpointing
     * (`checkpoint: true` default: discards intermediate activations on forward and
     * recomputes on backward for O(1) activation VRAM across layers).
     *
     * Each projection in `params` (`q`, `k`, `v`, `o`, `gateUp`, `down`) accepts
     * `{ W, b?, loraA?, loraB?, adapter?, alpha?, scale? }` or a raw `GpuTensor`.
     *
     * @param {GpuTensor} X - `(L, D)` FP32 sequence hidden states
     * @param {{norm1: GpuTensor, norm2: GpuTensor, q: Object|GpuTensor, k: Object|GpuTensor, v: Object|GpuTensor, o: Object|GpuTensor, gateUp: Object|GpuTensor, down: Object|GpuTensor}} params
     * @param {{numHeads?: number, headDim?: number, causal?: boolean, rope?: boolean, checkpoint?: boolean, thetaBase?: number, eps?: number}} [opts]
     * @returns {GpuTensor} `(L, D)` FP32 output hidden states
     */
    loraTransformerBlock(X, params, opts) {}

    /** Mean squared error loss `mean((pred - target)^2)`. @returns {number} */
    mseLoss(pred, target) {}

    /**
     * Masked mean squared error over valid entries (`mask` may match `pred` shape,
     * be `(N, 1)` broadcast across columns, or `(N, 4)` with `{ maskChannel: 3 }`
     * such as `gbuffer.position.w` surface validity).
     * @returns {number}
     */
    maskedMseLoss(pred, target, mask, opts) {}

    /** Robust Charbonnier loss `mean(sqrt((pred - target)^2 + eps^2))`. @returns {number} */
    charbonnierLoss(pred, target, eps) {}

    /**
     * Fused softmax cross-entropy loss. For 2D `(B, V)` logits with `B > 1 && V > 1`,
     * computes per-row softmax cross-entropy averaged across the `B` rows; for 1D
     * `(1, N)` or `(N, 1)` tensors, computes flat softmax cross-entropy.
     * @returns {number}
     */
    softmaxXentLoss(logits, target) {}

    /** Run reverse-mode sweep across all recorded tensor ops and `.bk` VJP kernels. */
    backward() {}

    /** Joint bias-corrected Adam step over registered `GpuTensor` params and `.bk` `@knob`s. */
    adamStep(opts) {}

    /** Joint SGD-with-momentum step over registered `GpuTensor` params and `.bk` `@knob`s. */
    sgdStep(opts) {}

    /**
     * Record one call of `stepFn(tape, ...opts.exampleInputs)` and compile it
     * into a reusable training step that replays forward, backward and the
     * optimizer in C++ without calling back into JS.
     *
     * Compilable ops are `linear`, `rmsnorm`, `layernorm`, `loraLinear`, `relu`,
     * `tanh`, `sigmoid`, `silu`, `gelu`, `add`, `sub`, `mul`, `scale`, `mseLoss`,
     * `softmaxXentLoss`, `charbonnierLoss`, `maskedMseLoss`, `kernel` (`.bk`
     * compute kernels with compiler-synthesized VJP and `@knob` gradients), and
     * `kernelLoss` (`.bk` scalar loss kernels); recording any other tape op makes
     * `compile` throw. Runs of two or more contiguous elementwise ops with the
     * same shape, whose intermediate results are used only inside the run, are
     * fused into one forward + backward trace built by
     * `brotensor::trace_and_verify_backward`, which reports per-subgraph proofs
     * (see `CompiledTapeStep.report()`); a run the backend refuses falls back to
     * per-op steps and is counted in `fusionFallbacks`. Per-slot value/gradient
     * tensors and step scratch buffers (including fused trace outputs, `.bk`
     * kernel outputs/gradients, and reduction buffers) are pre-allocated at
     * compile time and reused across steps (`report().bufferReallocs === 0` when
     * shapes stay fixed). Multiple losses are summed; loss gradients are
     * multiplied by the tape's loss scale, as in eager `backward()`.
     *
     * `stepFn` must only record forward ops and losses: `begin`, `zeroGrad`,
     * `backward`, `adamStep`, `sgdStep` and a nested `compile` throw while it
     * runs. Only recorded tape ops are replayed; anything else `stepFn` does
     * (plain `bro.tensor` math, JS arithmetic) runs once at compile time and its
     * result is treated as a captured tensor. Tensors the trace reads that are
     * neither example inputs, params nor op outputs (e.g. a target captured by
     * the closure) are read live on every step, so refilling them in place
     * changes later steps; their shape must not change. Using the output of a
     * tape op that skipped recording (no gradient path) throws.
     *
     * The tape's own recording (ops, slots, recording flag) is set aside while
     * `stepFn` runs and restored afterwards, so a later eager `backward()` sees
     * what was recorded before `compile`.
     *
     * @param {(tape: DiffTape, ...inputs: GpuTensor[]) => number} stepFn
     * @param {{
     *   exampleInputs?: GpuTensor[],
     *   optimizer?: 'adam'|'sgd'|'none',
     *   lr?: number,
     *   beta1?: number,
     *   beta2?: number,
     *   eps?: number,
     *   momentum?: number,
     *   fuse?: boolean,
     * }} [opts] - `exampleInputs` are passed to `stepFn` and fix the shape,
     *   device and dtype of each per-step input (default `[]`). `optimizer`
     *   defaults to `'adam'`; `lr` 1e-3, `beta1` 0.9, `beta2` 0.999, `eps` 1e-8
     *   (Adam), `momentum` 0 (SGD). `fuse` (default true) enables elementwise
     *   fusion.
     * @returns {CompiledTapeStep}
     */
    compile(stepFn, opts) {}
}

/**
 * Compiled training step returned by `tape.compile(...)`. Not exposed as a
 * global or on `bro.tensor`; obtain one from `compile`.
 */
class CompiledTapeStep {
    /**
     * Run one forward + backward pass and the compiled optimizer step. Inputs
     * are passed positionally in `exampleInputs` order and must match the
     * examples' rows, cols, device and dtype (a mismatch throws a RangeError).
     *
     * Gradients and updates match eager `backward()` followed by
     * `adamStep()` / `sgdStep()`: every param's and registered `.bk` `@knob`'s
     * gradient is zeroed, the ones this step reaches are written, then every
     * tape param and registered `.bk` `@knob` is stepped (Adam shares the tape's
     * step count and moments). `'none'` leaves params and `@knob`s untouched but
     * still writes gradients readable via `tape.gradOf(param)` / `tape.knobGrad(mod, name)`.
     * @param {...GpuTensor} inputs
     * @returns {number} the summed loss of this step (before the update)
     */
    step(...inputs) {}

    /**
     * Run `numSteps` (clamped to 1..100000) consecutive `step(...inputs)` calls
     * in C++ on the same inputs.
     * @param {number} numSteps
     * @param {...GpuTensor} inputs
     * @returns {{initialLoss: number, finalLoss: number, steps: number, totalMs: number}}
     */
    runSteps(numSteps, ...inputs) {}

    /**
     * Compilation and verification summary. `fusedSubgraphs` counts fused
     * runs, `provenSubgraphs` those whose trace proved all three properties;
     * each proof flag is true only when `fusedSubgraphs > 0` and every fused
     * subgraph carries it, so a plan with nothing fused (`fuse: false`, no
     * eligible runs, or every run fell back) reports all flags false.
     * `fusionFallbacks` counts fusion attempts the backend refused (a refused
     * run is retried from its next op), with distinct error messages in
     * `fusionFallbackReasons`.
     * @returns {{
     *   rawOps: number,
     *   planSteps: number,
     *   fusedSubgraphs: number,
     *   provenSubgraphs: number,
     *   opsFused: number,
     *   launchesSaved: number,
     *   mirEquivProven: boolean,
     *   spirvPtxEquivProven: boolean,
     *   nanSafeProven: boolean,
     *   allProven: boolean,
     *   fusionFallbacks: number,
     *   fusionFallbackReasons: string[],
     *   totalSpirvWords: number,
     *   bufferReallocs: number,
     *   optimizer: 'adam'|'sgd'|'none',
     *   paramCount: number,
     * }}
     */
    report() {}
}

gpu.DiffTape = DiffTape;

/**
 * Create a unified reverse-mode differentiable tape bridging `bro.tensor` neural
 * ops and zero-copy `bro.kernel` `.bk` simulation VJPs.
 * @returns {DiffTape}
 */
bro.tensor.createTape();
