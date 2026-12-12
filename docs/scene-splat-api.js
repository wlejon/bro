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

  /**
   * Evaluate the node's anisotropic 3D Gaussian density & RGB field (on GPU via
   * `gaussian_splat_density.bk` when an external GPU buffer is bound, else on CPU)
   * and extract a closed vertex-colored `Mesh` via Surface Nets (default) or
   * Marching Cubes (`method: 'marchingCubes'`). Caches the proxy mesh on the node
   * unless `opts.install === false`.
   *
   * @param {{resolution?: number, isoLevel?: number, minOpacity?: number, paddingCells?: number, method?: 'surfaceNets'|'marchingCubes', install?: boolean}} [opts]
   * @returns {Mesh}
   */
  extractProxyMesh(opts) {}

  /**
   * Enable or disable an invisible solid proxy mesh for hardware RT (`SceneRayWorld`
   * raycast, RT GI with vertex colors, RT reflections, RT shadows), raster shadows,
   * CPU raycasts, and `WorldAcoustics`, while preserving EWA Gaussian splatting as
   * the primary camera visual. Passing `true` or an options object auto-extracts the
   * proxy mesh when needed; passing a `Mesh` installs that mesh directly.
   *
   * @param {boolean|Mesh|{resolution?: number, isoLevel?: number, minOpacity?: number, method?: 'surfaceNets'|'marchingCubes', castsShadow?: boolean, rebuild?: boolean}} enabledOrOpts
   * @returns {this}
   */
  setRaytraceProxy(enabledOrOpts) {}

  /**
   * Clear any cached solid proxy mesh and disable raytrace/shadow proxying.
   * @returns {this}
   */
  clearRaytraceProxy() {}
}
