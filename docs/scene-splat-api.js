/**
 * GPU-resident zero-copy GaussianSplatNode extensions.
 * Companion to `docs/scene-api.js`.
 */

/**
 * GPU-resident splat buffer binding extensions on `GaussianSplatNode`.
 */
class GaussianSplatNodeGpuExtensions {
  /**
   * Bind an external GPU buffer storing `count` 3D Gaussian splats in canonical
   * 16-float (`64`-byte) `(N, 16)` row layout so `PassGaussianSplatSort` sorts
   * and scatters them directly on the GPU every frame with zero CPU resort or
   * host staging:
   *
   * - `[0..3]`:  `center.x, center.y, center.z, opacity`
   * - `[4..7]`:  `scale.x, scale.y, scale.z, 0`
   * - `[8..11]`: `quat.x, quat.y, quat.z, quat.w`
   * - `[12..15]`: `color.r, color.g, color.b, 0`
   *
   * Accepts either a `KernelBuffer` (`bro.kernel.createBuffer` / `shared.buffer`)
   * or a zero-copy shared `(N, 16)` `GpuTensor` from `bro.tensor.createSharedBuffer(N, 16)`.
   *
   * @param {Object|GpuTensor|null} bufferOrTensor
   * @param {number} [count] - number of splats (inferred from `(N, 16)` tensor rows or buffer byte size when omitted)
   * @param {{min?: number[], max?: number[], maxSigma?: number}} [bounds]
   * @returns {this}
   */
  setSplatBuffer(bufferOrTensor, count, bounds) {}

  /**
   * Unbind any external GPU splat buffer and revert to the node's CPU `cloud`.
   * @returns {this}
   */
  clearSplatBuffer() {}
}
