// bro.dynamics bridges — @cpu bro.kernel procedural fields (plane, sphere, 3D SDF),
// bulk static instance tables (TypedArray, KernelBuffer, or bro.scene InstancedMesh),
// zero-allocation batch raycasting, and direct pose sync to scene/kernel buffers.
//
// Core rigid bodies, joints, structures, and Solid live in docs/dynamics-api.js.
// All methods below live on `World` (`bro.dynamics.createWorld()`).

class World {
    /**
     * Registers a procedural `@cpu` `bro.kernel` field collider.
     *
     * Domains:
     * - `'plane'` (2 unbound float coordinates `(x, z)`): heightfield `y = origin[1] + f(x - origin[0], z - origin[2])`.
     * - `'sphere'` (3 unbound float coordinates `(dx, dy, dz)`): planetary radial surface `r = radius + f(dir)`.
     * - `'sdf'` (3 unbound float coordinates `(x, y, z)`): 3D implicit signed distance field
     *   `d = f(x - origin[0], y - origin[1], z - origin[2]) - iso` (`< 0` solid interior, `> 0` open air).
     *   Materializes watertight 3D Surface Nets static meshes lazily in double-precision chunks around
     *   awake bodies and capsule movers, and sphere-traces rays directly in C++.
     *
     * The kernel's bound data: TypedArrays, `'shared'` KernelBuffers and tensor-backed buffers are
     * copied when the field is made (or `updateKernelField` is given a kernel). A `'host'`
     * KernelBuffer and runtime `@knob`s are read live: after changing them, `updateKernelField`
     * with `center`/`radius` rebuilds the patches there (patches already built keep the old
     * values until then). Change them only while no `stepAsync` step is in flight (`join()` first),
     * since that step's thread evaluates the kernel. A field whose module `bro.kernel.reload()`
     * replaces runs the new code from the world's next use from script (its patches are rebuilt).
     *
     * Two surfaces: bodies and capsule movers collide with the patches (triangles, or a heightfield,
     * between samples `cell` metres apart), while `sampleField*` and rays against the field evaluate
     * the function itself. Between samples the two differ by the function's curvature over a cell;
     * a smaller `cell` brings them together.
     *
     * Patches are made around each awake body (its box swept over the step) and each capsule
     * query: at most 16 (27 for `'sdf'`) new ones per box; past `maxPatches`, the least recently
     * used go, never one this step or query uses.
     *
     * @param {{
     *   kernel: object|Function,
     *   args?: any[],
     *   domain?: 'plane'|'sphere'|'sdf',
     *   radius?: number,
     *   origin?: number[],
     *   iso?: number,
     *   bounds?: {min: number[], max: number[]}|number[],
     *   cell?: number,
     *   patchCells?: number,
     *   maxPatches?: number,
     *   minHeight?: number,
     *   maxHeight?: number,
     *   friction?: number,
     *   restitution?: number,
     *   layers?: number,
     *   mask?: number,
     *   material?: string,
     * }} o
     * @returns {number} the field body id
     */
    addKernelField(o) {}

    /**
     * Replaces a kernel field's sampler, shifts its world-space `origin`, and/or invalidates
     * cached patches (globally, or within `radius` metres of `center`), waking nearby dynamic bodies.
     * @param {number} body
     * @param {{kernel?: object|Function, args?: any[], origin?: number[], center?: number[], radius?: number}} o
     */
    updateKernelField(body, o) {}

    /**
     * Evaluates a registered kernel field directly in C++ (`(body, x, z)` or `(body, [x, y, z])`).
     * @param {number} body
     * @param {number|number[]} a
     * @param {number} [b]
     * @returns {number}
     */
    sampleField(body, a, b) {}

    /**
     * Outward unit surface normal of a registered kernel field at `at` (`[x, z]` or `[x, y, z]`).
     * For `'sdf'`, computes the normalized 3D central-difference gradient.
     * @param {number} body
     * @param {number[]} at
     * @param {number} [step]
     * @returns {number[]}
     */
    sampleFieldNormal(body, at, step) {}

    /**
     * Evaluates `out.length` coordinates (`2 * N` for `'plane'`, `3 * N` for `'sphere'` or `'sdf'`)
     * in one native C++ batch.
     * @param {number} body
     * @param {Float64Array|Float32Array} coords
     * @param {Float64Array|Float32Array} out
     * @returns {Float64Array|Float32Array}
     */
    sampleFieldBatch(body, coords, out) {}

    /**
     * Registers bulk static colliders backed by a native double-precision AABB BVH and
     * lazy Box3D body cache (`shape`: `'box'` 10/row, `'yawBox'` 7/row, `'sphere'` 4/row,
     * `'capsule'` 7/row). Raycasts return `{ body, instance, ... }`.
     *
     * `data` may be a `Float64Array`, `Float32Array`, host/shared `KernelBuffer`, or directly a
     * `bro.scene` `InstancedMesh` node — in which case C++ decomposes each instance's 3x4 affine
     * transform and `localBounds()` (or optional `half`/`center`/`radius` + `origin`) directly
     * without JS repacking.
     *
     * @param {{
     *   shape?: 'box'|'yawBox'|'sphere'|'capsule',
     *   data: Float32Array|Float64Array|object,
     *   count?: number,
     *   origin?: number[],
     *   half?: number[],
     *   center?: number[],
     *   radius?: number,
     *   layers?: number,
     *   mask?: number,
     *   friction?: number,
     *   restitution?: number,
     *   material?: string,
     *   maxCached?: number,
     * }} o
     * @returns {number} the table body id
     */
    addInstanceTable(o) {}

    /**
     * Replaces an instance table's rows (from TypedArray, host/shared `KernelBuffer`, or
     * `bro.scene` `InstancedMesh`) and rebuilds its BVH.
     * @param {number} body
     * @param {{shape?: 'box'|'yawBox'|'sphere'|'capsule', data: Float32Array|Float64Array|object,
     *          count?: number, origin?: number[], half?: number[], center?: number[], radius?: number}} o
     */
    updateInstanceTable(body, o) {}

    /**
     * Enables or disables one instance in an instance table in O(1), evicting any cached Box3D body.
     * @param {number} body
     * @param {number} index
     * @param {boolean} active
     */
    setInstanceActive(body, index, active) {}

    /**
     * Casts `N` rays in a single native C++ call against all Box3D bodies, `InstanceTable` BVHs,
     * and procedural `KernelField`s (`'plane'`, `'sphere'`, `'sdf'`) matching `mask`.
     *
     * Writes 9 numbers per ray:
     *   `[distance (-1 if miss), px, py, pz, nx, ny, nz, body (-1), instance (-1)]`.
     *
     * When `out` (`Float64Array` or `Float32Array` of length `>= 9 * N`) is provided, writes in-place
     * with zero heap allocation and returns the number of hitting rays. When `out` is omitted or null,
     * allocates and returns a `Float64Array(9 * N)`.
     *
     * @param {Float64Array|Float32Array|number[]} origins     `3 * N` ray origins
     * @param {Float64Array|Float32Array|number[]} directions  `3 * N` ray directions (need not be unit)
     * @param {number|Float64Array|Float32Array|number[]} maxDistance  shared max distance or `N` distances
     * @param {Float64Array|Float32Array|null} [out]
     * @param {number} [mask]
     * @returns {number|Float64Array}
     */
    raycastBatch(origins, directions, maxDistance, out, mask) {}

    /**
     * Reads `body`'s pose at full double precision (`[x, y, z, qx, qy, qz, qw]`) into a
     * `Float64Array(7)` (or writes in-place into caller-supplied `out` `Float64Array`).
     * Preserves sub-millimetre precision at planetary coordinates where `pose()` (Float32) quantizes.
     * @param {number} body
     * @param {Float64Array} [out]
     * @returns {Float64Array}
     */
    poseD(body, out) {}

    /**
     * Writes `bodies`' poses directly in C++ into a `bro.scene` `InstancedMesh`, a
     * `KernelBuffer`, or a `Float32Array` (`format`: `'instance16'` | `'pose8'` | `'pose7'`),
     * subtracting optional double-precision `origin` before float32 conversion.
     * @param {Int32Array|number[]} bodies
     * @param {object|Float32Array} target
     * @param {{format?: 'instance16'|'pose8'|'pose7', origin?: number[], scale?: number|number[],
     *          scales?: Float32Array|number[], colors?: Float32Array|number[], byteOffset?: number}} [options]
     * @returns {number} count written
     */
    syncInstances(bodies, target, options) {}
}
