// bro.dynamics bridges - @cpu bro.kernel procedural fields (plane, sphere, 3D SDF),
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
     * The kernel's bound data (TypedArrays and KernelBuffers of any residency) and its runtime
     * `@knob`s are copied when the field is made and at each `updateKernelField`, so the physics
     * threads (a `stepAsync` step's included) read nothing the script changes. After writing a
     * buffer the kernel reads, `updateKernelField` with `center`/`radius` copies it again and
     * rebuilds the patches there. A field follows `bro.kernel.reload()` and `setKnobs()` from the
     * world's next use from script (copied again, every patch rebuilt).
     *
     * Two surfaces: bodies and capsule movers collide with the patches (flat triangles between
     * samples `cell` metres apart), while the function itself is what the GPU draws and rays and
     * `sampleField*` evaluate. Between samples they differ by the function's curvature over a cell.
     * `sampleField*` with `{ surface: 'collision' }` answer with the patches' surface instead, for
     * forces that must agree with contacts (wheels, hull points); where patches are built (around
     * awake bodies) they read them, which is cheaper than evaluating the kernel.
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
     * Copies the kernel field's bound data again (or takes a new `kernel` and `args`), shifts its
     * world-space `origin`, and/or invalidates cached patches (globally, or within `radius` metres
     * of `center`), waking nearby dynamic bodies. Without `kernel`, the field's kernel and arguments
     * are copied as they are now: after writing a buffer the kernel reads, update where it changed.
     * Throws a TypeError when a bound buffer has been destroyed.
     * @param {number} body
     * @param {{kernel?: object|Function, args?: any[], origin?: number[], center?: number[], radius?: number}} o
     */
    updateKernelField(body, o) {}

    /**
     * The kernel field at a point (`(body, x, z)` or `(body, [x, y, z])`, a sphere's along the
     * direction): its function, evaluated in C++, or with `{ surface: 'collision' }` the surface its
     * bodies collide with (the patches' triangles: read from the built patch there, with no kernel
     * evaluation, else from the cell's corner samples, the same values). An 'sdf' field answers
     * with its function either way.
     * @param {number} body
     * @param {number|number[]} a
     * @param {number|{surface?: 'function'|'collision'}} [b] z, or the options
     * @param {{surface?: 'function'|'collision'}} [opts]
     * @returns {number}
     */
    sampleField(body, a, b, opts) {}

    /**
     * Outward unit surface normal of a registered kernel field at `at` (`[x, z]` or `[x, y, z]`):
     * the function's (central differences `step` apart; for `'sdf'`, its 3D gradient), or with
     * `{ surface: 'collision' }` the collision surface's triangle's.
     * @param {number} body
     * @param {number[]} at
     * @param {number|{step?: number, surface?: 'function'|'collision'}} [step]
     * @returns {number[]}
     */
    sampleFieldNormal(body, at, step) {}

    /**
     * Evaluates `out.length` coordinates (`2 * N` for `'plane'`, `3 * N` for `'sphere'` or `'sdf'`)
     * in one native C++ batch: the function (SIMD), or with `{ surface: 'collision' }` the collision
     * surface, its normals into `normals` (a Float32Array of `3 * N`) when given.
     *
     * With `coords` null and `grid` (`{ origin: [x0, z0], cell, nx }`, a `'plane'` field), the
     * points are a grid made natively: `out[j * nx + i]` is the field at
     * `(x0 + i * cell, z0 + j * cell)`, `out.length / nx` rows.
     * @param {number} body
     * @param {Float64Array|Float32Array|null} coords
     * @param {Float64Array|Float32Array} out
     * @param {{surface?: 'function'|'collision', normals?: Float32Array,
     *          grid?: {origin: number[], cell: number, nx: number}}} [opts]
     * @returns {Float64Array|Float32Array}
     *
     * @example
     * // The ground 1.5 km about a strike, every 12 m.
     * const h = world.sampleFieldBatch(ground, null, new Float32Array(251 * 251),
     *     { grid: { origin: [x - 1500, z - 1500], cell: 12, nx: 251 } });
     */
    sampleFieldBatch(body, coords, out, opts) {}

    /**
     * Registers bulk static colliders backed by a native double-precision AABB BVH and
     * lazy Box3D body cache (`shape`: `'box'` 10/row, `'yawBox'` 7/row, `'sphere'` 4/row,
     * `'capsule'` 7/row). Raycasts return `{ body, instance, ... }`.
     *
     * `data` may be a `Float64Array`, `Float32Array`, host/shared `KernelBuffer`, or directly a
     * `bro.scene` `InstancedMesh` node - in which case C++ decomposes each instance's 3x4 affine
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
     * Queries active instance indices in an `InstanceTable` overlapping either an AABB
     * (`{ min, max }` or `[minX, minY, minZ, maxX, maxY, maxZ]`) or a sphere (`center`, `radius`).
     * Writes into `out` (`Int32Array`, returning count written) when provided, else returns a new `Int32Array`.
     * @param {number} body
     * @param {{min: number[], max: number[]}|number[]} boundsOrCenter
     * @param {number|Int32Array} [radiusOrOut]
     * @param {Int32Array} [out]
     * @returns {Int32Array|number}
     */
    queryInstanceTable(body, boundsOrCenter, radiusOrOut, out) {}

    /**
     * Finds active instances in `InstanceTable` `body` overlapped by awake dynamic bodies' swept AABBs
     * (Tier-2 -> Tier-1 holographic promotion). Deduplicates per instance (highest-energy striker wins).
     * When `deactivate` is true, marks hit instances inactive in O(1) so the caller can promote them to
     * dynamic bodies on the same step. Writes 8 floats per hit (`[instance, strikerBody, px, py, pz, vx, vy, vz]`)
     * into optional `out` (`Float32Array`, returning hit count) or returns a `Float32Array`.
     * @param {number} body
     * @param {{margin?: number, minEnergy?: number, mask?: number, deactivate?: boolean, out?: Float32Array}} [options]
     * @returns {Float32Array|number}
     */
    awakeInstanceOverlaps(body, options) {}

    /**
     * Batch Tier-1 -> Tier-3 debris demotion harvester: removes settled dynamic bodies (`speed <= sleepSpeed`
     * or asleep) plus lowest-priority excess bodies past `maxActive` (smallest mass / furthest outside `keepRadius`
     * around `eye`), packing 16 floats (`4 x vec4<f32>`) per demoted body:
     *   `[body, px, py, pz, qx, qy, qz, qw, vx, vy, vz, wx, wy, wz, extentSize, mass]`
     * into `options.out` (`Float32Array` or `KernelBuffer`, returning demoted count) or returning a `Float32Array`.
     * Pass `null` for `bodies` to scan all non-structure dynamic bodies matching `options.layers`.
     * @param {Int32Array|number[]|null} bodies
     * @param {{maxActive?: number, sleepSpeed?: number, maxMass?: number, layers?: number,
     *          eye?: number[], keepRadius?: number, out?: Float32Array|object, byteOffset?: number}} [options]
     * @returns {Float32Array|number}
     */
    harvestDebris(bodies, options) {}

    /**
     * Casts `N` rays in a single native C++ call against all Box3D bodies, `InstanceTable` BVHs,
     * and procedural `KernelField`s (`'plane'`, `'sphere'`, `'sdf'`) matching `mask`.
     *
     * Writes 9 numbers per ray:
     *   `[distance (-1 if miss), px, py, pz, nx, ny, nz, body (-1), instance (-1)]`
     * (a structure's standing cell is hit with body -1).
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
     * Lock-free 360 fps snapshot telemetry (never joins `stepAsync`).
     * @type {{stepCount: number, simTime: number, lastDt: number, stepping: boolean,
     *         bodies: number, joints: number, awake: number, workers: number,
     *         stepMs: number, beforeMs: number, solveMs: number, afterMs: number, publishMs: number}}
     */
    get snapshotStats() {}

    /**
     * Reads `body`'s pose interpolated between the last published snapshot's previous and current step
     * poses at `alpha` (`0..1`, default `1`) without joining `stepAsync`. Writes into optional `out`
     * (`Float32Array` or `Float64Array` of length >= 7) or returns a `Float32Array(7)`.
     * @param {number} body
     * @param {number} [alpha=1]
     * @param {Float32Array|Float64Array} [out]
     * @returns {Float32Array|Float64Array}
     */
    poseSnapshot(body, alpha, out) {}

    /**
     * Non-blocking raycast against the latest published snapshot (rigid bodies, `InstanceTable` BVHs,
     * `@cpu` `KernelField`s, and standing `Structure` cells) without joining `stepAsync`.
     * @param {number[]} origin
     * @param {number[]} direction
     * @param {number} [maxDistance=1000]
     * @param {number} [mask]
     * @returns {{body: number, instance: number, structure: number, cell: number, point: number[], normal: number[], distance: number}|null}
     */
    raycastSnapshot(origin, direction, maxDistance, mask) {}

    /**
     * Non-blocking batch version of `raycastSnapshot` (same 9-number row layout as `raycastBatch`,
     * never joins `stepAsync`).
     * @param {Float64Array|Float32Array|number[]} origins
     * @param {Float64Array|Float32Array|number[]} directions
     * @param {number|Float64Array|Float32Array|number[]} maxDistance
     * @param {Float64Array|Float32Array|null} [out]
     * @param {number} [mask]
     * @returns {number|Float64Array}
     */
    raycastBatchSnapshot(origins, directions, maxDistance, out, mask) {}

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
     * Writes `bodies`' poses directly in C++ into scene nodes, one for each body (an array, `null` for
     * a body that has none: `world.syncInstances([crate, ball], [crateNode, ballNode])`), a `bro.scene` `InstancedMesh`, a
     * `KernelBuffer`, or a `Float32Array` (`format`: `'instance16'` | `'pose8'` | `'pose7'` | `'dualPose16'`),
     * subtracting optional double-precision `origin` before float32 conversion.
     *
     * Pass `alpha` (`0..1`) to interpolate between each body's previous and current step pose, and
     * `snapshot: true` (or `alpha` while `world.stepping === true`) to read from the published snapshot
     * without joining `stepAsync`. `'dualPose16'` writes 16 floats/body (`currP(3), awake, prevP(3),
     * extentSize, currQ(4), prevQ(4)`) for GPU vertex-shader interpolation at 360 fps.
     * @param {Int32Array|number[]} bodies
     * @param {object|Float32Array} target
     * @param {{format?: 'instance16'|'pose8'|'pose7'|'dualPose16', origin?: number[], frame?: Frame,
     *          alpha?: number, snapshot?: boolean, scale?: number|number[],
     *          scales?: Float32Array|number[], colors?: Float32Array|number[], byteOffset?: number}} [options]
     * @returns {number} count written
     */
    syncInstances(bodies, target, options) {}

    /**
     * Exports active rigid-body colliders and linear velocities directly into a `KernelBuffer`
     * (any residency: GPU, shared, or host) or `Float32Array` for GPU continuum/fluid/cloth kernels.
     * Pass `null` for `bodies` to export all dynamic/kinematic bodies matching `options.layers`
     * (set `includeStatic: true` to include fixed bodies).
     *
     * Writes 16 floats (`4 x vec4<f32>`, 64 bytes) per collider:
     *   - `[0..3]`: `px, py, pz, shapeKind` (`0 = aabb, 1 = box, 2 = sphere, 3 = capsule`)
     *   - `[4..7]`: `qx, qy, qz, qw`
     *   - `[8..11]`: `hx, hy, hz, mass` (sphere: `r,r,r`; capsule: `r,halfHeight,r`; box: half extents)
     *   - `[12..15]`: `vx, vy, vz, bodyId`
     *
     * @param {Int32Array|number[]|null} bodies
     * @param {object|Float32Array} target
     * @param {{layers?: number, includeStatic?: boolean, origin?: number[], frame?: Frame, byteOffset?: number}} [options]
     * @returns {number} collider rows written
     */
    syncColliders(bodies, target, options) {}

    /**
     * Ingests a batch of linear/angular/world-point impulses generated by a `bro.kernel` continuum
     * simulation (buoyancy, drag, wave impact, soft contact) from a `KernelBuffer` (any residency)
     * or `Float32Array` and applies them to Box3D rigid bodies.
     *
     * Reads 8 floats (`2 x vec4<f32>`, 32 bytes) per row:
     *   `[bodyId, ix, iy, iz, auxX, auxY, auxZ, mode]`
     *   - `mode === 0`: center linear impulse `(ix, iy, iz)` + angular impulse `(auxX, auxY, auxZ)`
     *   - `mode === 1`: linear impulse `(ix, iy, iz)` applied at world point `(auxX, auxY, auxZ)` (+ `origin`)
     * Rows below `minImpulse` (default `1e-6`) are skipped without waking sleeping bodies.
     *
     * @param {object|Float32Array} source
     * @param {{count?: number, origin?: number[], minImpulse?: number, byteOffset?: number}} [options]
     * @returns {number} non-zero impulses applied
     */
    applyImpulsesBatch(source, options) {}

    /**
     * Generation-tracked rigid-body collider sync for one `GaussianSplatNode` or all
     * `GaussianSplatNode`s in a `SceneGraph`. Auto-extracts a watertight Surface Nets /
     * Marching Cubes proxy mesh when needed and installs a static trimesh (`mass: 0`)
     * or dynamic convex hull (`dynamic: true` / `mass > 0`) carrying `material` for
     * `bro.audio.bindWorld(world)` impact/scrape/roll synthesis.
     *
     * @param {SceneNode|SceneGraph} splatNodeOrScene
     * @param {{resolution?: number, isoLevel?: number, minOpacity?: number, method?: 'surfaceNets'|'marchingCubes', friction?: number, restitution?: number, mass?: number, hull?: boolean, dynamic?: boolean, material?: string, layers?: number, mask?: number, force?: boolean}} [options]
     * @returns {{updated: number, unchanged: number, activeBodies: number, triangles: number, bodies: Int32Array}}
     */
    syncGaussianSplat(splatNodeOrScene, options) {}

    /**
     * Remove synced Gaussian splat colliders for a `GaussianSplatNode`, `SceneGraph`,
     * or all synced splat colliders when omitted.
     *
     * @param {SceneNode|SceneGraph|null} [splatNodeOrScene]
     * @returns {number} removed collider count
     */
    removeGaussianSplat(splatNodeOrScene) {}

    /**
     * Replaces the height grid of an existing `addHeightField` body in place (preserving its body id,
     * filter layers/mask, friction, and restitution, and waking overlapping dynamic bodies).
     * `heights` may be a `Float32Array`, `Float64Array`, number array, or `KernelBuffer` (any residency).
     *
     * @param {number} body
     * @param {{heights: Float32Array|Float64Array|number[]|object, countX: number, countZ: number,
     *          scale?: number[], minHeight?: number, maxHeight?: number, byteOffset?: number}} o
     * @returns {boolean}
     */
    updateHeightField(body, o) {}

    /**
     * Bulk-writes rigid body poses (`px,py,pz,qx,qy,qz,qw`), optional linear/angular velocities
     * (`vx,vy,vz,wx,wy,wz`), and `awake` flags directly into a mutable `bro.table.Table`'s raw
     * columnar chunks. When `table` is empty and `options.bodies` is provided, populates rows first.
     * @param {Table} table
     * @param {{bodyCol?: string|number, bodies?: Int32Array|number[]}} [options]
     * @returns {number} Number of bodies synced.
     */
    syncToTable(table, options) {}

    /**
     * Bulk-restores rigid body poses and velocities directly from a `bro.table.Table` or
     * `TableSnapshot` into the Box3D world (optionally waking bodies for immediate continuation).
     * @param {Table|TableSnapshot} tableOrSnapshot
     * @param {{bodyCol?: string|number, wake?: boolean, zeroVelocity?: boolean}} [options]
     * @returns {number} Number of bodies restored.
     */
    syncFromTable(tableOrSnapshot, options) {}

    /**
     * Time-travels the physics world to `tick` of a `bro.table` `Timeline`, restoring every tracked
     * body's exact pose and velocity (and optionally syncing the timeline's live table).
     * @param {Timeline} timeline
     * @param {number} tick
     * @param {{bodyCol?: string|number, wake?: boolean, zeroVelocity?: boolean, syncLiveTable?: boolean}} [options]
     * @returns {number} Number of bodies restored.
     */
    scrubTimeline(timeline, tick, options) {}
}

/**
 * Creates a hierarchical f64 `Frame` (orbital ship, rotating deck, or local physics volume)
 * that can be bound to a `World` (`world.setFrame(frame)`) and synced to a `bro.scene`
 * `SceneNode` (`frame.syncSceneNode(node)`).
 * @param {{position?: number[], rotation?: number[], velocity?: number[], angular?: number[],
 *          linearAccel?: number[], angularAccel?: number[], extGravity?: number[], parent?: Frame}} [options]
 * @returns {Frame}
 */
bro.dynamics.createFrame = function (options) {};

/**
 * Double-precision (`f64`) nested 6-DOF reference frame for large-scale moving vessels
 * and orbital/planetary coordinates.
 */
class Frame {
    /** Re-parents this frame under `parent` (or `null` for root). Rejects cycles. @param {Frame|null} parent @returns {boolean} */
    setParent(parent) {}

    /**
     * Updates the frame's pose/velocity state in parent space. When `dt > 0` and accelerations
     * are not given explicitly, derives linear/angular accelerations for non-inertial coupling.
     * @param {{position?: number[], rotation?: number[], velocity?: number[], angular?: number[],
     *          linearAccel?: number[], angularAccel?: number[], extGravity?: number[]}} opts
     * @param {number} [dt]
     */
    setMotion(opts, dt) {}

    /** Copies pose, velocity, and sampled external gravity from a rigid body in `world`. @param {World} world @param {number} body @param {number} [dt] */
    syncFromBody(world, body, dt) {}

    /** Drives a kinematic body in `world` to this frame's pose via `moveToD`. @param {World} world @param {number} body @param {number} [dt=1/60] */
    syncToBody(world, body, dt) {}

    /**
     * Syncs this frame's root-space f64 pose onto a `bro.scene` `SceneNode`. Without
     * `cameraOrigin`, writes `node.origin` in f64 (keeping shadow pages warm when the
     * camera origin shifts); with `cameraOrigin`, writes relative `node.position`.
     * @param {SceneNode} node
     * @param {number[]|Float64Array|null} [cameraOrigin]
     */
    syncSceneNode(node, cameraOrigin) {}

    /** Local pose in parent space as f64 `[x, y, z, qx, qy, qz, qw]`. @param {Float64Array} [out] @returns {Float64Array} */
    poseD(out) {}

    /** Composed pose in root space as f64 `[x, y, z, qx, qy, qz, qw]`. @param {Float64Array} [out] @returns {Float64Array} */
    rootPoseD(out) {}

    /** Local `{ linear: Float32Array, angular: Float32Array }`. @returns {{linear: Float32Array, angular: Float32Array}} */
    velocity() {}

    /** Composed root-space `{ linear: Float32Array, angular: Float32Array }`. @returns {{linear: Float32Array, angular: Float32Array}} */
    rootVelocity() {}

    /** @param {number[]} pt @param {Float64Array} [out] @returns {Float64Array} */
    localToParentPoint(pt, out) {}
    /** @param {number[]} pt @param {Float64Array} [out] @returns {Float64Array} */
    parentToLocalPoint(pt, out) {}
    /** @param {number[]} pt @param {Float64Array} [out] @returns {Float64Array} */
    localToRootPoint(pt, out) {}
    /** @param {number[]} pt @param {Float64Array} [out] @returns {Float64Array} */
    rootToLocalPoint(pt, out) {}
    /** @param {number[]} pose @param {Float64Array} [out] @returns {Float64Array} */
    localToParentPose(pose, out) {}
    /** @param {number[]} pose @param {Float64Array} [out] @returns {Float64Array} */
    parentToLocalPose(pose, out) {}
    /** @param {{linear: number[], angular: number[]}} vel @param {number[]} [atLocal] @returns {{linear: Float32Array, angular: Float32Array}} */
    localToParentVelocity(vel, atLocal) {}
    /** @param {{linear: number[], angular: number[]}} vel @param {number[]} [atParent] @returns {{linear: Float32Array, angular: Float32Array}} */
    parentToLocalVelocity(vel, atParent) {}
    /** @param {number[]} origin @param {number[]} dir @returns {{origin: Float64Array, dir: Float64Array}} */
    parentToLocalRay(origin, dir) {}
    /** @param {number[]} origin @param {number[]} dir @returns {{origin: Float64Array, dir: Float64Array}} */
    localToParentRay(origin, dir) {}
    /** @param {Frame} other @param {number[]} pose @param {Float64Array} [out] @returns {Float64Array} */
    transformPoseTo(other, pose, out) {}
    /** @param {Frame} other @param {{linear: number[], angular: number[]}} vel @param {number[]} [atLocal] @returns {{linear: Float32Array, angular: Float32Array}} */
    transformVelocityTo(other, vel, atLocal) {}
}
