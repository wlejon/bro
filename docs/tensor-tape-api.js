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
