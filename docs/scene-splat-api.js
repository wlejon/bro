/**
 * GPU-resident zero-copy GaussianSplatNode extensions.
 * Companion to `docs/scene-api.js`.
 *
 * Every splat node is projected, culled and sorted on the GPU, whether its
 * splats are a cloud (`setCloud`, a .ply) or rows in a buffer
 * (`setSplatBuffer`); a cloud's view-dependent colour (spherical harmonics to
 * degree 3, kept as bytes of each splat's largest) is evaluated there too.
 * The order is kept while the view, the node and its splats stay as they were,
 * so a still view costs the draw alone. A splat smaller than a pixel is drawn
 * as faint as the share of the pixel it covers. In clouds of 65536 splats and
 * more, those filling under an eighth of the pixel are thinned, always the
 * same ones first and fading as they go, the rest made up to stop as much
 * light; and those hidden behind opaque surfaces (not `unlit` ones, which are
 * blended) are not sorted or drawn.
 *
 * A node made `opaque` is drawn as a surface instead: see `opaque` below.
 */

/**
 * GPU-resident splat buffer binding extensions on `GaussianSplatNode`.
 */
class GaussianSplatNodeGpuExtensions {
  /**
   * Whether the splats are drawn as a surface: solid discs lit by the scene's
   * lights with the meshes, where the default is a cloud blended in its own
   * colours. `true`, or the surface's `roughness` (0.8) and `metallic` (0);
   * also an option of `createGaussianSplat`. Reads as `false` or all of them.
   * `oriented` says every splat's thinnest axis points out of a closed solid:
   * its back is then not drawn, which is faster and keeps the outline clean.
   *
   * A splat is solid out to where its Gaussian stops half the light (1.18
   * sigma at opacity 1), and one of opacity 0.5 or less is not drawn. It faces
   * along its thinnest axis, towards the eye, so flat splats laid on a surface
   * shade as it does. Its colour is the base colour; spherical harmonics past
   * the first are not used. The nearest splat takes each pixel: nothing is
   * sorted, and splats and meshes hide one another. A cloud's splats far under
   * a pixel are thinned, the rest enlarged to keep the surface closed; a bound
   * buffer's are all drawn. Each splat has one colour and one normal, so a
   * surface seen so near that its splats are many pixels wide shows them as
   * flat discs where a mesh of the same points is smooth, and costs more than
   * it; at a pixel or two each the two look alike and the splats cost less.
   * Space them so each reaches past its neighbours, or gaps show. Their edges
   * flicker as the eye moves unless temporal antialiasing is on. Shadows on
   * other things, and ray tracing, come from `setRaytraceProxy`'s mesh. On a
   * GPU without 64-bit buffer atomics the node stays a blended cloud.
   *
   * @type {boolean|{roughness?: number, metallic?: number, oriented?: boolean}}
   */
  opaque;

  /**
   * Bind an external GPU buffer storing `count` 3D Gaussian splats in canonical
   * 16-float (`64`-byte) `(N, 16)` row layout, drawn from where they are with
   * no copy through the CPU. Writes to it by `bro.kernel` or an upload show in
   * the next frame; a buffer shared with a tensor is taken to change every frame:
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
   * Unbind any external GPU splat buffer and go back to the node's own `cloud`.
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
