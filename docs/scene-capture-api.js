/**
 * Scene tensor raycasting and GPU frame/G-buffer tensor capture extensions on `SceneGraph`.
 * Companion to `docs/scene-api.js`.
 */

/**
 * Tensor-native raycast & capture extensions on `SceneGraph`.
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
   * or `(N, 3)` / `(N, 4)` FP32 `GpuTensor` handles.
   *
   * @param {Float32Array|Float64Array|number[]|GpuTensor} origins
   * @param {Float32Array|Float64Array|number[]|GpuTensor} directions
   * @param {number|Float32Array|number[]} [maxDistance=100]
   * @param {GpuTensor|null} [outTensor] - optional preallocated `(N, 4)` FP32 GpuTensor filled in place
   * @param {{mask?: number, cpu?: boolean}} [options]
   * @returns {GpuTensor}
   */
  raycastTensor(origins, directions, maxDistance, outTensor, options) {}
}
