/**
 * =============================================================================
 * bro.dynamics — rigid bodies, joints, and what goes through a joint
 * =============================================================================
 *
 * Worlds of rigid bodies over Box3D (wlejon/box3d, the fork of Erin Catto's
 * engine; src/dynamics/world.h). A world is stepped by the code that made it:
 * nothing steps it for you, and it is not tied to the scene or to bro.time.
 * It runs on the CPU, the same in bro, bro-headless and bro-server, and in a
 * Worker (a world belongs to the thread that made it). The same calls give
 * the same bodies bit for bit on Windows, Linux and macOS, x64 and arm64, so
 * peers can send inputs and step alike (tests/dynamics/test_same_everywhere.js).
 *
 * Bodies and joints are small integers, reused once removed. Vectors are
 * arrays ([x, y, z]); a rotation is a quaternion [x, y, z, w]. Units are SI.
 *
 * Always built into `bro` (`bro.dynamics.available === true`).
 *
 * `createSolid` (at the end) is a world of another kind: boxes held by joints that bend, stay
 * bent and break, on a solver of its own.
 */

/**
 * @param {{gravity?: number[], workers?: number}} [options]  gravity defaults to [0, -9.81, 0];
 *   `workers` is how many threads a step solves on (World.setWorkers)
 * @returns {World}
 *
 * @example
 * const w = bro.dynamics.createWorld();
 * const ground = w.addBox({ position: [0, -1, 0], half: [50, 1, 50], mass: 0 });
 * const crate = w.addBox({ position: [0, 3, 0], half: [0.5, 0.5, 0.5], mass: 80 });
 * for (let i = 0; i < 120; i++) w.step(1 / 60);
 * w.pose(crate);        // Float32Array [x, y, z, qx, qy, qz, qw]
 */
bro.dynamics.createWorld = function (options) {};

class World {
    /** Frees the world. Its bodies and joints go with it. */
    destroy() {}

    /** @param {number[]} g */
    setGravity(g) {}

    /** The threads a step solves on. @param {number} n */
    setWorkers(n) {}

    /** The fastest a body moves (m/s, 400 unless set). @type {number} write only */
    maxSpeed;

    /** The closing speed past which two bodies meeting is a hit (m/s, 1 unless set). @type {number} write only */
    hitSpeed;

    /**
     * A box. `mass` 0 fixes it in place; otherwise it is the body's mass in kg
     * (default 1), spread evenly through the shape. Every add* takes these:
     *
     *   position, rotation     where it is
     *   mass, friction, restitution
     *   velocity, angular      what it starts with
     *   linearDamping, angularDamping, gravityScale
     *   kinematic   moved by its velocity or by moveTo, pushed by nothing
     *   bullet      swept against what moves, for the small and fast
     *   planar      held to the plane z = its z, turning about z only
     *   layers      bit set of the layers it is on (default 1)
     *   mask        bit set of the layers it touches (default all): two bodies
     *               touch when each one's mask holds a layer of the other
     *   material    optional physical audio material name (e.g. 'concrete', 'steel', 'wood')
     *               used automatically when the world is bound via `bro.audio.bindWorld(w)`
     *
     * @param {{half: number[], position?: number[], rotation?: number[], mass?: number,
     *          friction?: number, restitution?: number, velocity?: number[], angular?: number[],
     *          linearDamping?: number, angularDamping?: number, gravityScale?: number,
     *          kinematic?: boolean, bullet?: boolean, planar?: boolean,
     *          layers?: number, mask?: number, material?: string}} o
     * @returns {number} the body
     */
    addBox(o) {}

    /** A sphere of `radius`. @returns {number} the body */
    addSphere(o) {}

    /** A capsule along the body's y: `radius`, and `halfHeight` of its straight part. */
    addCapsule(o) {}

    /** A cylinder along the body's y: `radius`, `halfHeight`, `segments` (16) round it. */
    addCylinder(o) {}

    /**
     * The convex hull of `points` ([x, y, z, x, y, z, ...], body space, four or
     * more). Throws when they make none (all in one plane).
     */
    addHull(o) {}

    /**
     * Triangles, fixed in place: `positions` (x y z per vertex, body space) and
     * `indices` (three per triangle, counter-clockwise seen from outside). Only
     * bodies that move touch it.
     *
     * @example
     * const floor = w.addMesh({ positions: [-9, 0, -9, 9, 0, -9, 9, 0, 9, -9, 0, 9], indices: [0, 2, 1, 0, 3, 2] });
     */
    addMesh(o) {}

    /**
     * One rigid body made of several boxes: `parts`, each { center, rotation, half, mass }
     * in the body's space. Its mass and inertia are the parts' together; with every part's
     * mass 0 it is fixed in place. Takes the add* options for the body as a whole.
     *
     * @param {{parts: {center?: number[], rotation?: number[], half: number[], mass?: number}[]}} o
     * @returns {number} the body
     *
     * @example
     * const dumbbell = w.addCompound({ position: [0, 2, 0], parts: [
     *     { center: [-1, 0, 0], half: [0.3, 0.3, 0.3], mass: 20 },
     *     { center: [1, 0, 0], half: [0.3, 0.3, 0.3], mass: 20 },
     *     { half: [1, 0.05, 0.05], mass: 2 },
     * ] });
     */
    addCompound(o) {}

    /**
     * Ground from a grid of heights, fixed in place: `heights` (countX × countZ, row by
     * row along x), `countX`, `countZ` (2 or more), `scale` [x, y, z] (metres per cell
     * across, per unit of height), `minHeight` / `maxHeight` (-100, 500).
     * @returns {number} the body
     */
    addHeightField(o) {}

    /** Removes a body and the joints on it. */
    removeBody(body) {}

    /** @returns {boolean} */
    hasBody(body) {}

    /**
     * A joint between two bodies, or between one body and the world itself
     * (leave `b` out). `anchor` and `axis` are in the world, at the bodies'
     * poses when the joint is made.
     *
     *   'weld'      nothing moves
     *   'hinge'     turns about `axis` through `anchor`
     *   'ball'      turns any way about `anchor`
     *   'slider'    slides along `axis` through `anchor`, turning not at all
     *   'wheel'     b rolls about `axisB` and rides up and down `axis` (suspension)
     *   'distance'  `anchor` on a and `anchorB` on b kept a length apart (the
     *               length between them when made, or `target`)
     *   'filter'    holds nothing: the two bodies just do not touch
     *
     * A hinge, slider, wheel or distance joint also takes:
     *
     *   lower, upper      its travel (rad or m; a distance joint's shortest and
     *                     longest), on when either is given
     *   motorSpeed        a motor turning it at this speed (rad/s or m/s; a
     *                     wheel's spin) with at most `maxMotor` (N m or N)
     *   target, hertz     a spring toward `target` (angle, travel or length) at
     *   damping, maxSpring  `hertz`, damped by `damping` (1, critical), with at
     *                     most `maxSpring` (N m or N; 0 any): a servo. A wheel's
     *                     spring is its suspension. A distance spring of hertz 0
     *                     pulls nothing until it reaches its `upper`.
     *   maxPush           the most a distance spring pushes (N): 0 makes a rope,
     *                     which pulls as a spring and lies slack shorter
     *
     * `breakForce` (N) and `breakTorque` (N m) are what the joint can take: the
     * step in which more goes through it (the whole of it: what holds it in
     * line, its motor, spring and stops) removes it and names it in broken().
     * Left out, it takes anything. The two bodies of a joint do not touch each
     * other unless `collide` is true.
     *
     * @param {{kind?: 'weld'|'hinge'|'ball'|'slider'|'wheel'|'distance'|'filter', a: number, b?: number,
     *          anchor?: number[], axis?: number[], anchorB?: number[], axisB?: number[],
     *          lower?: number, upper?: number, motorSpeed?: number, maxMotor?: number,
     *          target?: number, hertz?: number, damping?: number, maxSpring?: number, maxPush?: number,
     *          breakForce?: number, breakTorque?: number, collide?: boolean}} o
     * @returns {number} the joint
     *
     * @example
     * // A boom on a geared motor: up to 600 N m, at most 1 rad/s, and stops at ±1.2 rad.
     * const hinge = w.addJoint({ kind: 'hinge', a: base, b: boom, anchor: [0, 1, 0], axis: [0, 0, 1],
     *     lower: -1.2, upper: 1.2, motorSpeed: 0, maxMotor: 600 });
     * w.setJointMotor(hinge, 1, 600);      // raise
     * w.jointState(hinge);                  // { position, speed, motorEffort, extra }
     *
     * // A load on a rope from its tip: pulls like a steel wire, lies slack when set down.
     * w.addJoint({ kind: 'distance', a: boom, b: load, anchor: tip, anchorB: top,
     *     target: 3, lower: 0, upper: 4.5, hertz: 4, damping: 0.3, maxPush: 0 });
     *
     * @example
     * // A beam welded to the world that lets go past 50 kN.
     * const beam = w.addBox({ position: [0, 5, 0], half: [2, 0.2, 0.2], mass: 800 });
     * const weld = w.addJoint({ a: beam, anchor: [-2, 5, 0], breakForce: 50000 });
     * w.step();
     * w.jointLoad(weld).force;   // about [0, 7848, 0]
     */
    addJoint(o) {}

    removeJoint(joint) {}

    /** @returns {boolean} false once removed or broken */
    hasJoint(joint) {}

    /**
     * What went through a joint in the last step, world axes.
     * @returns {{force: number[], torque: number[]}}
     */
    jointLoad(joint) {}

    /** A joint's motor: toward `speed` with at most `maxEffort` (N m or N; 1e6), on unless `enabled` is false. */
    setJointMotor(joint, speed, maxEffort, enabled) {}

    /**
     * A joint's spring: toward `target` at `hertz` (8), `damping` (1), with at
     * most `maxEffort` (0: any). On a wheel it steers: `target` is the steering
     * angle about its suspension axis (its suspension spring is set at addJoint).
     */
    setJointTarget(joint, target, hertz, damping, maxEffort, enabled) {}

    /**
     * A ball joint's spring: toward b turned by `rotation` ([x, y, z, w], in a's
     * frame) from how the two were when the joint was made, at `hertz` (8),
     * `damping` (1), with at most `maxTorque` (N m; 0: any): a servo for a
     * shoulder or a hip, as strong as its actuator.
     *
     * @example
     * // A hip swung 30° forward about a's x, with no more than 400 kN m.
     * const s = Math.sin(0.26), c = Math.cos(0.26);
     * w.setJointRotation(hip, [s, 0, 0, c], 12, 1, 4e5);
     */
    setJointRotation(joint, rotation, hertz, damping, maxTorque, enabled) {}

    /** A joint's travel, `lower` to `upper` (rad or m), on unless `enabled` is false. */
    setJointLimits(joint, lower, upper, enabled) {}

    /**
     * Where a joint is: `position` (a hinge's angle from where it was made, a
     * slider's travel, a wheel's steering angle, a distance joint's length),
     * `speed`, `motorEffort` (the motor's torque or force in the last step) and
     * `extra` (a wheel's steering torque).
     * @returns {{position: number, speed: number, motorEffort: number, extra: number}}
     */
    jointState(joint) {}

    /**
     * Advances the world. More substeps hold joints and stacks tighter.
     * @param {number} [dt=1/60] seconds
     * @param {number} [substeps=4]
     */
    step(dt, substeps) {}

    /**
     * The same step on a thread of the world's own: returns at once, and the page draws
     * while it runs (its structures' weighing and breaking with it). The world is the step's
     * until it is done: any call into it (a read, an add, the next step) joins first, so
     * nothing races it and what is read is the step's end; a step taken so is the same, bit
     * for bit, as one taken by step(). A host stepping at a fixed rate begins each step where
     * it would have taken it, and reads its results at the next one (a step behind, drawn
     * between that step and the one before).
     * @param {number} [dt=1/60] seconds
     * @param {number} [substeps=4]
     *
     * @example
     * // Each 60 Hz tick: what the last step did, the host's bodies driven, the next begun.
     * readResults(w.moved());        // (joins the step in flight)
     * w.moveTo(mech, pose, 1 / 60);
     * w.stepAsync(1 / 60);
     */
    stepAsync(dt, substeps) {}
    /** Waits for the step in flight (stepAsync), if one is. */
    join() {}
    /** Whether a step is in flight, asked without waiting for it. @type {boolean} */
    get stepping() {}

    /** @returns {Float32Array} [x, y, z, qx, qy, qz, qw] */
    pose(body) {}
    setPose(body, pose) {}

    /** @returns {Float32Array} linear 3, angular 3 */
    velocity(body) {}
    setVelocity(body, linear, angular) {}

    /** An impulse (N s) at a point of the world; wakes the body. */
    applyImpulse(body, impulse, at) {}

    /** A force (N) at a point of the world, for the next step; wakes the body. */
    applyForce(body, force, at) {}

    /** A torque (N m, world axes) for the next step; wakes the body. */
    applyTorque(body, torque) {}

    /** @returns {number} kg; 0 for a fixed body */
    mass(body) {}

    /**
     * The bodies the last step moved, nine numbers each: the body, its position
     * (3) and rotation (4), and 1 if it came to rest in that step. A body at
     * rest is not listed again until something wakes it, so a renderer that
     * applies these rows every step is always current.
     * @returns {Float32Array}
     */
    moved() {}

    /**
     * Sends a kinematic body toward a pose ([x, y, z, qx, qy, qz, qw]): it is
     * given the velocity that has it there after a step of `dt`, so what rests
     * on it or stands in its way is carried and pushed.
     * @param {number} [dt=1/60]
     */
    moveTo(body, pose, dt) {}

    /** Wakes a body at rest. */
    wake(body) {}

    /**
     * The layers a body is on and the layers it touches (as `layers` and `mask`
     * at its making), from now, for every shape of it.
     *
     * @example
     * // A walker up a wall it holds itself off: through the wall's layer while it climbs.
     * w.setFilter(hull, MECH, MECH_MASK & ~WALLS);
     */
    setFilter(body, layers, mask) {}

    /** The joints the last step broke. @returns {Int32Array} */
    broken() {}

    /**
     * The pairs of bodies that began to touch in the last step, two numbers a
     * pair.
     * @returns {Int32Array}
     *
     * @example
     * w.step(dt);
     * const t = w.touched();
     * for (let i = 0; i < t.length; i += 2) onTouch(t[i], t[i + 1]);
     */
    touched() {}

    /**
     * The pairs that met faster than hitSpeed in the last step, nine numbers
     * each: the two bodies, the point (3), the normal from the first to the
     * second (3), and the closing speed. A blow a structure took is one too,
     * the member's body first, though the dent spent it and the thing that
     * struck never pushed on the member.
     * @returns {Float32Array}
     */
    hits() {}

    /**
     * The nearest body along a ray, or null. `direction` need not be unit;
     * `mask` is the layers to hit (default all).
     * @param {number[]} origin
     * @param {number[]} direction
     * @param {number} [maxDistance=1000]
     * @param {number} [mask]
     * @returns {{body: number, instance: number, point: number[], normal: number[], distance: number}|null}
     */
    raycast(origin, direction, maxDistance, mask) {}

    /**
     * A kinematic capsule (a character, a probe) moved by `translation` from
     * `position` among the bodies on `mask`'s layers, which it slides along
     * rather than enters, and out of which it is pushed if it starts inside
     * them (Box3D's mover: collide, solve the planes, cast, a few times over).
     * It is not a body: nothing is changed in the world, and nothing pushes
     * back. The capsule is the segment `a`..`b` relative to `position`, of
     * `radius`, at any tilt, so a character standing on a wall is the same
     * call with its segment turned. `velocity` comes back with what goes into
     * each surface it ends touching taken out, so speed does not build up
     * against a wall. `planes` is what it touches where it ends (within 2 cm):
     * each one's outward normal, the nearest point of it, and the body (-1
     * for none). A structure's standing cells are met only where a member has
     * a body, which a structure gives the members near anything moving: keep
     * a kinematic body with the character (moveTo) so the walls it walks are
     * solid to it.
     *
     *   const cap = { a: [0, 0.4, 0], b: [0, 1.4, 0], radius: 0.4 };
     *   const r = world.moveCapsule(pos, cap, [v[0] * dt, v[1] * dt, v[2] * dt], v);
     *   pos = r.position; v = r.velocity;
     *   const ground = r.planes.find((p) => p.normal[1] > 0.7);
     *
     * @param {number[]} position
     * @param {{a: number[], b: number[], radius: number}} capsule
     * @param {number[]} translation
     * @param {number[]} [velocity]
     * @param {number} [mask]
     * @returns {{position: number[], velocity: number[], planes: {normal: number[], point: number[], body: number}[]}}
     */
    moveCapsule(position, capsule, translation, velocity, mask) {}

    /**
     * What a capsule at `position` touches (within 2 cm), without moving it:
     * moveCapsule's planes.
     * @param {number[]} position
     * @param {{a: number[], b: number[], radius: number}} capsule
     * @param {number} [mask]
     * @returns {{normal: number[], point: number[], body: number}[]}
     */
    collideCapsule(position, capsule, mask) {}

    /**
     * Registers a procedural `@cpu` `bro.kernel` field collider (`domain: 'plane'` for
     * `y = f(x, z)`, or `'sphere'` for `r = radius + f(dx, dy, dz)`). Materializes local
     * static Box3D patches lazily around awake bodies and capsule movers, and marches
     * rays analytically in C++ without JS crossings.
     * @param {{kernel: object|Function, args?: any[], domain?: 'plane'|'sphere', radius?: number,
     *          cell?: number, patchCells?: number, maxPatches?: number, minHeight?: number,
     *          maxHeight?: number, friction?: number, restitution?: number, layers?: number,
     *          mask?: number, material?: string}} o
     * @returns {number} the field body id
     */
    addKernelField(o) {}

    /**
     * Replaces a kernel field's sampler and/or invalidates cached patches (globally, or
     * within `radius` metres of `center`), waking nearby dynamic bodies.
     * @param {number} body
     * @param {{kernel?: object|Function, args?: any[], center?: number[], radius?: number}} o
     */
    updateKernelField(body, o) {}

    /**
     * Evaluates a registered kernel field directly in C++ (`(body, x, z)` or `(body, [x, y, z])`).
     * @returns {number}
     */
    sampleField(body, a, b) {}

    /**
     * Outward unit surface normal of a registered kernel field at `at` (`[x, z]` or `[x, y, z]`).
     * @returns {number[]}
     */
    sampleFieldNormal(body, at, step) {}

    /**
     * Evaluates `out.length` coordinates (`2 * N` for `'plane'`, `3 * N` for `'sphere'`) in one C++ batch.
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
     * @param {{shape?: 'box'|'yawBox'|'sphere'|'capsule', data: Float32Array|Float64Array|object,
     *          count?: number, layers?: number, mask?: number, friction?: number,
     *          restitution?: number, material?: string, maxCached?: number}} o
     * @returns {number} the table body id
     */
    addInstanceTable(o) {}

    /** Replaces an instance table's rows and rebuilds its BVH. */
    updateInstanceTable(body, o) {}

    /** Enables or disables one instance in an instance table in O(1). */
    setInstanceActive(body, index, active) {}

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

    /**
     * Its bodies and joints, the bodies awake, and the last step's wall time
     * (ms), split into its structures' work ahead of the solve (`beforeMs`:
     * holding members that something nears, blows struck), the solve
     * (`solveMs`: Box3D's step and its events) and the structures' work after
     * it (`afterMs`: weighing, breaking). Cheap: read it every step.
     * @type {{bodies: number, joints: number, awake: number, stepMs: number,
     *         beforeMs: number, solveMs: number, afterMs: number}}
     */
    get counts() {}

    /**
     * Something built (a tower, a wall, a bridge) that stands in the world and
     * that anything with enough behind it breaks (src/dynamics/structure.h).
     *
     * It is given as `members`, boxes, and `ties`, pairs of members that touch
     * (two tied but apart, such as a column stopped under a floor and on again
     * above it, are joined across the gap by the faces they turn to each
     * other). Each member is cut into cells about `chunk` metres across,
     * joined to their neighbours across the faces they share. While it stands
     * it has no bodies and costs a step nothing: a member is given a fixed
     * body only while something moving is near it.
     *
     * It bends before it breaks. What strikes a standing cell dents it in the
     * step it meets it: the standing cells about the point are pushed the way
     * it goes, most at the point and none at the dent's reach, and every joint
     * across which the push differs is bent by the difference, at what its
     * section resists that way (a wall pushed through its face bends as a
     * hinge; a floor pushed along its own plane buckles, at a twentieth of its
     * section) until it has gone four times its `give`. The dent is as wide as
     * the blow needs to spend itself without tearing anything: from about the
     * striker's size (two cells at the least) it widens, to 20 m, since a
     * wider dent bends each joint less for its depth and bends more of them.
     * So a heavier blow crumples a building's face deeper and broader, and
     * tears nothing; the thing that struck follows the dent in and rests in
     * it, neither thrown back nor through. Only a blow more than even the
     * widest dent takes tears: the dent is bent as far as it goes, and what is
     * left punches through as wide as the striker, the middle going on with
     * it as one plug. A blow that would dent less than half a centimetre is
     * met as a wall. Bent cells move (they do not turn); the dents are kept
     * (`dents()`), so a picture bends the cells' faces by them smoothly.
     *
     * After damage the weight of what stands (and of whatever rests on it) is
     * sent to the ground again, shared between every way down by what each
     * holds that way and how little further round it goes. A joint asked for
     * more than it holds yields: it stretches, faster the more it is over,
     * holds more the further it has gone, and what it held up sinks with it,
     * so a little too much sags and stops, and far too much sags until the
     * joint has gone its give and parts, or, bearing, until the cell under it
     * is crushed (gone; a few per cent of its height). Cells left with no way
     * to the ground fall, each group as one body. A loose body breaks where it
     * is struck; where it lands it comes apart cell by cell at the place and
     * in larger blocks further out, as far as the landing has energy for; and
     * while it is pushed where it touches, a section of it asked to pull,
     * shear or bend more than its joints hold parts, so a tower that loses its
     * footing comes down in pieces, not over in one.
     *
     * A member: { center, half, frame = 0, anchored = false,
     *   mass     kg (default: concrete, 2400 kg/m3)
     *   sigma    Pa its material holds pulled or sheared (3e6)
     *   crush    Pa it bears pressed (3e7)
     *   give     m a joint of it stretches, bent or pulled, before it lets go
     *            (0.02): brittle brick a little, reinforced concrete and steel
     *            far; the energy to part a joint is sigma x shared area x give }
     * `center` and `half` are in the member's frame; `frames` are poses
     * ({position, rotation} or [x, y, z, qx, qy, qz, qw]), one at the origin
     * when left out. An `anchored` member is held by the ground and never
     * breaks.
     *
     * Packed, for many members (a building's thousands, built in a Worker and
     * transferred): `members` a Float32Array of 12 floats each, [frame, center
     * x, y, z, half x, y, z, mass, sigma, crush, give, anchored (0 or 1)], every
     * one given; `ties` an Int32Array of member indices, two to a tie. Read
     * straight from their memory, so a structure of 10 000 members is not
     * 100 000 property reads.
     *
     * Cutting the members into cells and joining them is nearly all a large
     * structure costs to stand up (a city building of a few thousand cells,
     * milliseconds): `o` may be a `StructurePlan` made ahead
     * (`bro.dynamics.planStructure`), which is only adopted (copied in; waited
     * for if it is not made yet), so the thread stepping the world never cuts.
     *
     * @param {{members: Object[]|Float32Array, ties?: number[][]|Int32Array, frames?: Object[], chunk?: number,
     *          safety?: number, friction?: number, restitution?: number,
     *          layers?: number, mask?: number, maxPieces?: number}|StructurePlan} o
     *   `safety` (2): a joint holds this many times what it carried as built,
     *   if that is more than its material does, whichever way the load comes
     *   through it now. `maxPieces`: optional budget
     *   on a fractured structure's loose bodies, kept without taking a cell
     *   out of its place in sight. At it, a blow frees no more cells (they
     *   stand and stop it) and a loose body takes a blow whole; what comes
     *   adrift goes as a member's share, or past that as blocks of the space
     *   it stood in (4 chunks wide, doubling to 64 m), as one body each, which
     *   collide as no more than 48 boxes. Over it, the smallest (to 8 cells)
     *   and slowest pieces that have come a metre or more from where they
     *   stood are taken out each time the structure settles (`crushed()`
     *   reports their cells). It may be passed for a while.
     * @returns {Structure}
     *
     * @example
     * const wall = w.addStructure({
     *     members: [
     *         { center: [0, -0.4, 0], half: [7, 0.4, 0.6], anchored: true },   // footing
     *         { center: [0, 4.8, 0], half: [6, 4.8, 0.15] },                   // 12 x 9.6 m of wall
     *     ],
     *     ties: [[0, 1]],
     * });
     * w.addSphere({ radius: 0.5, position: [2, 5, 10], mass: 5000, velocity: [0, 0, -40] });
     * for (let i = 0; i < 60; i++) { w.step(1 / 60); draw(wall.moved()); }
     */
    addStructure(o) {}
}

/**
 * bro.dynamics.planStructure(desc, { gravity = [0, -9.81, 0] }): a structure
 * (World.addStructure's description, the same in every way) cut into its
 * cells and joined on a thread of its own, the weight each joint carries as
 * built found under `gravity`. Returns at once. It needs no world: make it
 * where the description is made (a Worker), or on the thread that steps the
 * world ahead of when it is needed. Adopted by any number of worlds
 * (`addStructure(plan)`); a world with other gravity weighs it again (only
 * that, not the cutting). A description that is not right throws here.
 *
 * @example
 * const plan = bro.dynamics.planStructure(desc);   // a building seen coming
 * // ... frames later
 * if (plan.ready) structure = world.addStructure(plan);
 */
class StructurePlan {
    /** Whether it is made: adopting it, or reading `cells`, will not wait. @type {boolean} */
    get ready() {}

    /**
     * Its cells as built, as the Structure adopting it will give them
     * (Structure.cells); waits for it to be made.
     * @type {Float32Array}
     */
    get cells() {}
}

class Structure {
    /** Takes it, and every body of it, out of the world. */
    destroy() {}

    /**
     * The cells as built, twelve numbers each: member, position (3), rotation
     * (4), half extents (3), mass. A cell is named by its index here.
     * @type {Float32Array}
     */
    get cells() {}

    /** Per cell: -1 standing, -2 gone (crushed or dropped), else the body it is part of. @returns {Int32Array} */
    state() {}

    /**
     * The cells the last step moved or made, eight numbers each: cell,
     * position (3), rotation (4): loose ones, and standing ones it bent (a
     * dent, or a sag as what holds them yields). A renderer that keeps one box
     * per cell and applies these rows after every step is always current
     * (broworkshop lib/kit/dynamics3d.js structureView).
     * @returns {Float32Array}
     */
    moved() {}

    /**
     * moved(), written straight into a picture's rows (instance data) with no
     * per-cell work in script: cell c's row starts at float
     * `(first + c) * stride`; its position (3 floats) goes at `position`, and
     * at `rotation` (4) its turn from how it was built, q * conj(q0) (q0 its
     * frame's rotation, so a cell drawn by its frame's box shape is turned by
     * it). With `previous`, a row's position and rotation are first copied to
     * previous.position / previous.rotation, for the cells written now and for
     * those written by the last call that have stopped since. A picture drawn
     * between the last two steps then has both. Call it once after each step.
     * A row that does not fit in `rows` is skipped.
     *
     * Returns `count` (cells written), `lo`..`hi` (the rows touched, hi past
     * the last; 0..0 for none), `bounds` (the moved cells' min xyz, max xyz;
     * empty for none) and, with `bins` (metres), `bins`: six numbers for each
     * grid square of that size, on x and z, that moved cells lie in: its x and
     * z index, the sums of their x, y and z, and their count.
     *
     * @param {Float32Array} rows
     * @param {{stride: number, first?: number, position?: number, rotation?: number,
     *          previous?: {position?: number, rotation?: number}, bins?: number}} layout
     * @returns {{count: number, lo: number, hi: number, bounds: Float32Array, bins?: Float32Array}|null}
     *   null once the structure is gone
     * @example
     *   // 20 floats a row: position at 4, rotation at 12, the last step's at 8 and 16
     *   w.step(1 / 60);
     *   const r = wall.writeMoved(rows, { stride: 20, position: 4, rotation: 12,
     *                                     previous: { position: 8, rotation: 16 } });
     *   if (r.hi > r.lo) upload(rows, r.lo, r.hi);
     */
    writeMoved(rows, layout) {}

    /**
     * The dents it has taken, in the order it took them, from the `from`th
     * (default 0), eight numbers each: the point as built (3), the reach R,
     * the way in (3, unit), the depth D. A dent moves a point x as built by
     * the way in times D (1 - r²/R²)², r = |x - point|: the cells' centres
     * move by the sum, and a picture that moves each point of a cell's faces
     * by it, less what it moved the centre, bends them smoothly (broworkshop
     * lib/city destruction.bk). A thing pushing on through the same place
     * deepens the dent it made there rather than taking another, so a dent
     * already given may grow: `counts.dentEdits` changes whenever any does.
     * @param {number} [from]
     * @returns {Float32Array}
     */
    dents(from) {}

    /**
     * Cuts a box out of member `member` (a window's pane broken, a doorway):
     * `center` from the member's centre as built and `half` along its axes,
     * both in the frame the member was given in. What is in it is gone: what
     * meets the member passes through there, raycast() sees through it, and a
     * piece of the member torn loose keeps the hole. The member holds what it
     * held. Past the member's faces it cuts nothing more, so a box a little
     * thicker than a wall goes clean through it.
     * @example
     * // A 1.4 x 1.6 m window through a 0.3 m wall, member 1, 1 m right of and
     * // 1.5 m below its middle.
     * wall.open(1, [1, -1.5, 0], [0.7, 0.8, 0.3]);
     * @param {number} member
     * @param {number[]} center
     * @param {number[]} half
     * @returns {boolean} false for no such member, or a box that misses it
     */
    open(member, center, half) {}

    /**
     * The openings cut (open()), in the order cut, from the `from`th (default
     * 0), seven numbers each: the member, the centre (3) and half (3) as given.
     * @param {number} [from]
     * @returns {Float32Array}
     */
    openings(from) {}

    /** The cells the last step crushed. @returns {Int32Array} */
    crushed() {}

    /**
     * The cells, standing or loose, a neighbour parted from in the last step,
     * two numbers each: cell, and all of its faces that are bare now (bit
     * 2 * axis + 1 for the + face, 2 * axis for the - face, in the cell's own
     * frame): what a picture of them draws broken.
     * @returns {Int32Array}
     */
    bared() {}

    /**
     * The nearest standing cell along a ray, or null. A standing structure has
     * no bodies, so World.raycast passes through it; loose cells are bodies,
     * which World.raycast finds. The hit is on the cell's box where it stands
     * now; `center` is the cell's centre as built and `bent` how far it has
     * moved from there (dents, sag), so a picture that bends faces by the dents
     * (`dents()`) can say where the hit point is drawn: built at
     * `point - bent`, moved by the dents there less what they moved `center`.
     * @returns {{cell: number, point: number[], normal: number[], distance: number, center: number[], bent: number[]}|null}
     */
    raycast(origin, direction, maxDistance) {}

    /**
     * Something with no body of its own (a walker's foot, a wheel on a spring)
     * rests on it at `point` with `force` (N) for `dt` s (1/60), called between
     * steps, each step it rests there. The part of the force down is weight on
     * the standing cell there, sent to the ground with the structure's own (and
     * a resting body's): a little too much sags it and stops, far too much
     * crushes or parts it, and what it stood on sinks or falls.
     * @returns {number} the cell pressed, or -1 where none stands
     *
     * @example
     * // A 20 t walker's two planted feet on a roof, each carrying half.
     * for (const f of planted) roof.press(f, [0, -20000 * 9.81 / 2, 0]);
     */
    press(point, force, dt) {}

    /**
     * Something with no body of its own meets it at `point` going at `velocity`
     * (into it), `mass` kg and `size` m across (1): a blow as a body's is (the
     * dent as wide as it needs to spend it, torn only past the widest; slower
     * than 1 m/s or too little to dent half a centimetre, met as a wall).
     * `widest` (m across) holds the dent to a breadth, as a ram's or a fist's
     * is: what it cannot spend denting that much tears through, as wide as the
     * striker (a small one breaks out just the cell it meets), and what tore
     * goes on with what the dent left of the blow, no faster than it came: a
     * window broken out flies into the room rather than standing in its hole.
     * Left out, it widens as far as a body's blow does (40 m across).
     * Between steps; the dent is in the next step's moved() and dents().
     * @param {number} [widest]
     * @returns {number} the dent's depth (m; 0: met as a wall)
     *
     * @example
     * // A foot landing from a jump, carrying the walker's 20 t at 7 m/s.
     * const depth = roof.strike(foot, [0, -7, 0], 20000, 1.2);
     * // A walker ramming a wall open: its 12 t at 30 m/s, held to 9 m.
     * wall.strike(hit, [-30, 0, 0], 12000, 2.5, 9);
     */
    strike(point, velocity, mass, size, widest) {}

    /**
     * The loose bodies, four numbers each: body, cells, mass, and how far (m)
     * its cells' centre has come from where they stood (under a metre: still
     * in its place, part of the structure's face).
     * @returns {Float32Array}
     */
    pieces() {}

    /** The cells of a loose body. @returns {Int32Array} */
    pieceCells(body) {}

    /** Takes a loose body out of the world; its cells are gone (rubble handed to something cheaper to draw). */
    drop(body) {}

    /**
     * `held` is the members with a fixed body now, `joints` the joints that
     * still hold, `bent` the standing cells moved from where they were built,
     * `deepest` (m) the furthest one has been, `dented` (m) the deepest dent
     * one blow made, `sunk` (m) the furthest a cell has sunk as what held it
     * yielded, `yielding` the joints stretching now, `dents` the dents kept,
     * `dentEdits` how many times one was taken or deepened, `solveMs` the
     * last sending of the weight.
     * @type {{cells: number, standing: number, pieces: number, held: number, joints: number,
     *         bent: number, deepest: number, dented: number, sunk: number, yielding: number,
     *         dents: number, dentEdits: number, solveMs: number}}
     */
    get counts() {}
}

/**
 * A Solid: a world of boxes and the joints that hold them, stepped by its own solver (XPBD in
 * small steps; src/dynamics/solid.h), not Box3D. It is made for structures struck hard: a
 * joint holds two boxes as they were up to its strengths, gives past them and stays given, so
 * a building struck is left bent where it was hit, and breaks once it has given `give` metres
 * or turned `bend` radians. Within 3 mm (or 3 mrad) of its rest it is only held apart, not
 * given: a structure standing, solved in one pass a substep, keeps its joints that close to
 * their rest without any of them being loaded past its strengths.
 *
 * A joint's axis runs from `a`'s centre through the joint, along whichever of `a`'s own axes
 * is nearest (the face of `a` it is on). Along it the two are pushed together (`compression`)
 * or pulled apart (`tension`); across it they are sheared (`shear`); and they turn against
 * `torque`. Each is a strength of its own, so a column carries the storeys on it and still
 * shears off when struck from the side.
 *
 * A body asleep holds still and is held as fixed by what touches it or is joined to it: a
 * standing building costs nothing until something comes at it. It wakes when a body moving
 * faster than 0.5 m/s comes into it, or when a joint to it gives 2 mm (or 0.002 rad) in a step
 * or what it is joined to moves faster than 1 m/s; awake, it sleeps once it and every awake
 * body joined to it have stayed within 5 mm (and 5 mrad) of where they were for 0.4 s (by
 * where they are, not their speed: a standing tower's members, solved in one pass a substep,
 * keep a speed that moves them nowhere). Bodies are kept where they are in doubles, so this
 * holds as well at a city's coordinates as at the origin. Bodies no longer joined to
 * anything fixed, through joints, wake and fall.
 *
 * A step finds the contacts, then the islands of awake bodies (joined by joints that hold, or
 * touching); each island is solved through the step's substeps on its own, the islands at once
 * on `workers` threads. What is asleep or fixed is only read, so separate buildings struck,
 * and the pieces of one apart from each other, are solved side by side. An island of 128
 * bodies or more that is also more than an eighth of all that is awake (a building coming down
 * whole, with little else moving) is solved on all the workers itself: its
 * joints and contacts coloured so that none of a colour moves the same body, each colour in
 * runs at once. The colours do not depend on the workers, so a step comes out the same for any
 * number of them.
 *
 * Body 0 (`ground`) is fixed: a plane at `ground` m up, with patches of heights laid over it
 * (`addGround`: a city's graded land), that every box rests on, and what a
 * building's lowest boxes are joined to. Two boxes joined by a joint that holds do not
 * collide; two boxes each still held by a joint meet 5 cm inside their faces (so a struck
 * box's neighbours across an edge do not shove it back out).
 *
 * @param {{gravity?: number[], ground?: number, substeps?: number, workers?: number}} [options]
 *   gravity [0, -9.81, 0]; the ground plane's height, 0; substeps a step, 12; workers, the
 *   threads (the caller's among them), 0: one fewer than the machine's, at most 8
 * @returns {Solid}
 *
 * @example
 * const s = bro.dynamics.createSolid();
 * const below = s.addBox({ position: [0, 2, 0], half: [2, 2, 2], mass: 19000, asleep: true });
 * const above = s.addBox({ position: [0, 6, 0], half: [2, 2, 2], mass: 19000, asleep: true });
 * s.addJoint({ a: s.ground, b: below, at: [0, 0, 0], compression: 2e6, shear: 4e5, tension: 4e5, torque: 8e5 });
 * s.addJoint({ a: below, b: above, at: [0, 4, 0], compression: 1e6, shear: 4e5, tension: 4e5, torque: 8e5 });
 * const ram = s.addBox({ position: [0, 6, 8], half: [1, 1, 1], mass: 20000, velocity: [0, 0, -30] });
 * for (let i = 0; i < 60; i++) s.step(1 / 60);
 * s.joint(1);        // { broken, slip, turn, force, moment }
 */
bro.dynamics.createSolid = function (options) {};

class Solid {
    /** Frees the solid. */
    destroy() {}

    /** Body 0: the ground. @type {number} */
    get ground() {}

    /**
     * A box. `mass` 0 is fixed. `asleep`: made asleep (a building's boxes, until struck).
     * @param {{position?: number[], rotation?: number[], half?: number[], mass?: number,
     *          velocity?: number[], angular?: number[], friction?: number, asleep?: boolean}} o
     *   half [0.5, 0.5, 0.5], mass 1, friction 0.6
     * @returns {number} the body
     */
    addBox(o) {}

    /**
     * A joint holding `a` and `b` as they are, at `at` (world). `strength` (N) sets
     * compression, tension and shear at once; each named one is over it. Unset, a strength
     * is unlimited. `give` (m, 0.5) and `bend` (rad, 0.5): how far it gives before it breaks.
     * @param {{a: number, b: number, at: number[], strength?: number, compression?: number,
     *          tension?: number, shear?: number, torque?: number, give?: number, bend?: number}} o
     * @returns {number} the joint
     */
    addJoint(o) {}

    /**
     * Many boxes at once (a building's members): a row of 11 floats a box, position 3,
     * rotation 4 (x, y, z, w), half 3, mass; each `asleep` and of `friction` as given.
     * @param {Float32Array} rows
     * @param {{asleep?: boolean, friction?: number}} [o]
     * @returns {number} the first box's body; the rest follow it, one apart
     * @example
     * const first = s.addBoxes(new Float32Array([0, 2, 0, 0, 0, 0, 1, 2, 2, 2, 19000,
     *                                            0, 6, 0, 0, 0, 0, 1, 2, 2, 2, 19000]), { asleep: true });
     */
    addBoxes(rows, o) {}

    /**
     * Many joints at once: `pairs` the bodies, `stride` ints a joint (2; a and b first, each
     * plus `base`), and `params` 9 floats a joint: at 3, compression, tension, shear, torque,
     * give, bend (none left unset).
     * @param {Int32Array} pairs
     * @param {Float32Array} params
     * @param {{stride?: number, base?: number}} [o]
     * @returns {number} the first joint; the rest follow it, one apart
     * @example
     * s.addJoints(new Int32Array([0, 1]), new Float32Array([0, 4, 0, 1e7, 1e6, 1e6, 2e6, 0.5, 0.25]), { base: first });
     */
    addJoints(pairs, params, o) {}

    /** `dt` s on. */
    step(dt) {}

    /**
     * The poses of bodies `first` to `first + count` (all from `first` when `count` is left
     * out; every body from 0 when both are), 7 floats a body ([x, y, z, qx, qy, qz, qw], body 0
     * the ground), into `out` when given (a Float32Array of 7 * count at the least), else a
     * new one.
     * @param {Float32Array} [out]
     * @param {number} [first]
     * @param {number} [count]
     * @returns {Float32Array}
     */
    poses(out, first, count) {}

    /** The bodies awake now, in no order (what a reader of poses need look at). @returns {Int32Array} */
    awakeBodies() {}

    /**
     * Lays a patch of ground heights over the plane (and over patches laid before, where they
     * overlap): `heights[k * nx + i]` the height at (x0 + i * cell, z0 + k * cell), taken
     * bilinearly between. Boxes rest on it and slide down it along its normal.
     * @param {{origin: number[], dim: number[], cell: number, heights: Float32Array}} o
     *   origin [x0, z0], dim [nx, nz] (2 or more each)
     */
    addGround(o) {}

    /** The ground's height at (x, z) and its normal. @returns {Float32Array} [height, nx, ny, nz] */
    groundAt(x, z) {}

    /** @returns {Float32Array} [x, y, z, qx, qy, qz, qw] */
    pose(body) {}

    /** @returns {Float32Array} [vx, vy, vz, wx, wy, wz] */
    velocity(body) {}

    /** Sets a body's velocity (and spin), waking it. */
    setVelocity(body, velocity, angular) {}

    /** @returns {boolean} */
    awake(body) {}

    /** Wakes a body. */
    wake(body) {}

    /**
     * A joint: broken, how far it has given (`slip`, m) and turned (`turn`, rad), and the
     * force (N) and moment (N m) it bore in the last step.
     * @returns {{broken: boolean, slip: number, turn: number, force: number, moment: number}}
     */
    joint(j) {}

    /** The joints the last step broke. @returns {Int32Array} */
    broken() {}

    /**
     * `stepMs` the last step, and its parts: `collideMs` finding the contacts, `islandsMs`
     * the islands, `solveMs` solving them, `afterMs` what broke, woke and slept; `islands`
     * the last step's, `largest` the most bodies in one, `workers` the threads.
     * @type {{bodies: number, awake: number, joints: number, broken: number, contacts: number,
     *         islands: number, largest: number, workers: number, stepMs: number,
     *         collideMs: number, islandsMs: number, solveMs: number, afterMs: number}}
     */
    get counts() {}
}
