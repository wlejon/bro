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
     * `GpuTensor` arguments and record its synthesized reverse-mode VJP.
     * Omit a single trailing `write_store<f32, D>` argument to auto-allocate and
     * return an arena output tensor (use `opts.outShape: [rows, cols]` when the
     * output tensor shape differs from `[gridTotal, 1]`).
     *
     * @param {object} mod
     * @param {string} fnName
     * @param {number|number[]} gridShape
     * @param {Array} args
     * @param {{ stores?: string[], knobs?: string[], outShape?: [number, number] }} [opts]
     */
    kernel(mod, fnName, gridShape, args, opts) {}

    /**
     * Evaluate and differentiate a scalar-returning `.bk` grid loss
     * `pub fn fnName(...) -> f32` summed across `gridShape`.
     * @returns {number}
     */
    kernelLoss(mod, fnName, gridShape, args) {}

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
     * and frame log-RMS temporal decay envelope loss.
     *
     * @param {GpuTensor} predWave - `(N, 1)` or `(1, N)` FP32 waveform tensor
     * @param {GpuTensor} targetWave - `(N, 1)` or `(1, N)` FP32 target waveform tensor
     * @param {{sampleRate?: number, envWeight?: number, barkWeight?: number, ltasWeight?: number}} [opts]
     * @returns {number}
     */
    audioPerceptualLoss(predWave, targetWave, opts) {}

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

    /** Fused softmax cross-entropy loss. @returns {number} */
    softmaxXentLoss(logits, target) {}

    /** Run reverse-mode sweep across all recorded tensor ops and `.bk` VJP kernels. */
    backward() {}

    /** Joint bias-corrected Adam step over registered `GpuTensor` params and `.bk` `@knob`s. */
    adamStep(opts) {}

    /** Joint SGD-with-momentum step over registered `GpuTensor` params and `.bk` `@knob`s. */
    sgdStep(opts) {}
}

gpu.DiffTape = DiffTape;

/**
 * Create a unified reverse-mode differentiable tape bridging `bro.tensor` neural
 * ops and zero-copy `bro.kernel` `.bk` simulation VJPs.
 * @returns {DiffTape}
 */
bro.tensor.createTape();
