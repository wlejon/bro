/**
 * Scene tensor raycasting and GPU frame/G-buffer tensor capture extensions on `SceneGraph`.
 * Companion to `docs/scene-api.js`.
 */

/**
 * Tensor-native raycast & GPU capture extensions on `SceneGraph`.
 */
class SceneGraphTensorExtensions {
  /**
   * Trace a batch of rays against the live SceneGraph (hardware GPU `SceneRayWorld` when
   * available, else exact CPU fallback over `MeshNode`, `InstancedMeshNode`, and `VoxelWorldNode`)
   * and return an `(N, 4)` FP32 `GpuTensor` whose rows are:
   * `[hit01, normalizedDist01, transmission01, normalY]`.
   *
   * Misses write `[0, 1, 0, 1]`.
   *
   * `origins` and `directions` accept `Float32Array`, `Float64Array`, JS number arrays (3*N),
   * or `(N, 3)` / `(N, 4)` FP32 `GpuTensor` handles. When `origins` and `directions` are GPU
   * tensors and hardware `SceneRayWorld` is active, ray tracing executes purely GPU-to-GPU
   * directly into `outTensor` (zero-copy when backed by `bro.tensor.createSharedBuffer` or
   * `captureGBufferTensors`) with zero host readback.
   *
   * When `options.maskValidW` is `true` and `origins` has 4 columns (such as `gbuf.position`
   * from `captureGBufferTensors()`), rows with `origins[i, 3] <= 0` skip tracing and write
   * `[0, 1, 0, 1]`.
   *
   * @param {Float32Array|Float64Array|number[]|GpuTensor} origins
   * @param {Float32Array|Float64Array|number[]|GpuTensor} directions
   * @param {number|Float32Array|number[]|GpuTensor} [maxDistance=100]
   * @param {GpuTensor|null} [outTensor] - optional preallocated `(N, 4)` FP32 GpuTensor filled in place
   * @param {{mask?: number, cpu?: boolean, maskValidW?: boolean}} [options]
   * @returns {GpuTensor}
   */
  raycastTensor(origins, directions, maxDistance, outTensor, options) {}

  /**
   * Render and capture the scene's tonemapped LDR (`target: 'ldr'`) or linear HDR
   * (`target: 'hdr'`, requires `dtype: 'f32'`) framebuffer directly into a `GpuTensor`.
   *
   * On Vulkan GPU backends with `dtype: 'f32'` or `target: 'hdr'`, runs a single GPU compute
   * unpack pass straight into a zero-copy shared VRAM buffer (`zeroCopy === true`).
   *
   * @param {{dtype?: 'u8'|'f32', target?: 'ldr'|'hdr', width?: number, height?: number, device?: 'auto'|'vulkan'|'cuda'|'metal'|'cpu'}} [options]
   * @returns {{tensor: GpuTensor, buffer?: Object, width: number, height: number, dtype: 'u8'|'f32', target?: 'ldr'|'hdr', zeroCopy?: boolean}|null}
   */
  captureTensor(options) {}

  /**
   * Render and unpack the scene's live GPU framebuffer and G-buffer targets in a single
   * Vulkan compute pass into six `(W * H, 4)` FP32 `GpuTensor`s backed by zero-copy shared
   * VRAM (ready for `bro.tensor` neural models, `bro.kernel.fromTensor`, and `DiffTape`):
   *
   * - `hdr`: linear HDR radiance `[r, g, b, a]`
   * - `ldr`: tonemapped LDR `[r, g, b, a]` in `[0, 1]`
   * - `position`: world-space surface position `[wx, wy, wz, valid01]` (`w = 0` on sky, `1` on geometry)
   * - `normal`: octahedral-decoded unit world normal `[nx, ny, nz, valid01]`
   * - `albedo`: linear sRGB-decoded base color `[r, g, b, ao]`
   * - `material`: `[roughness, metallic, sunVisibility, reversedZDepth]`
   *
   * @param {{width?: number, height?: number, device?: 'auto'|'vulkan'|'cuda'|'metal'|'cpu'}} [options]
   * @returns {{width: number, height: number, zeroCopy: boolean, hdr: GpuTensor, ldr: GpuTensor, position: GpuTensor, normal: GpuTensor, albedo: GpuTensor, material: GpuTensor}}
   */
  captureGBufferTensors(options) {}
}
