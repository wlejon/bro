/**
 * =============================================================================
 * bro.dynamics - rigid bodies, joints, and what goes through a joint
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
 */

/**
 * @param {{gravity?: number[], workers?: number|'auto', deterministic?: boolean, warmStarting?: boolean, contactRecycleDistance?: number}} [options]
 *   `gravity` defaults to `[0, -9.81, 0]`;
 *   `workers` is how many threads a step solves on (`'auto'` or `0` selects hardware cores,
 *   deterministic bit-for-bit across worker counts; default 1);
 *   `deterministic: true` is `workers: 1`, `warmStarting: false` and
 *   `contactRecycleDistance: 0` (any of those given as well overrides it), so a step keeps
 *   less from the steps before it. Pose/velocity-only restore (`setPose`/`setVelocity` or
 *   `bro.timeline.trackDynamics(..., { fullWorld: false })`) then gives the same bits for a
 *   single body, while full-world Box3D snapshots (`bro.timeline.trackDynamics` default
 *   `fullWorld: true`) restore contacts, broad-phase state, islands, and warm-start impulses
 *   bit-for-bit across stacked multi-body contacts even with warm-starting enabled;
 *   `warmStarting` toggles Box3D constraint warm-starting;
 *   `contactRecycleDistance` sets the contact manifold recycling threshold (`0` disables
 *   manifold recycling and SAT/simplex contact caches).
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

    // Water, waves, and what floats: docs/dynamics-water-api.js (setWater, waterHeight, setSkin).

    /** The threads a step solves on (`1..16`, or `'auto'` / `0` for hardware cores). @param {number|'auto'} n */
    setWorkers(n) {}

    /** The fastest a body moves (m/s, 400 unless set). @type {number} write only */
    maxSpeed;

    /** The closing speed past which two bodies meeting is a hit (m/s, 1 unless set). @type {number} write only */
    hitSpeed;

    /**
     * How stiff contacts are (Hz, 30 unless set; a step allows up to an eighth
     * of its substep rate). A contact is a spring scaled by the lighter body's
     * mass, so a light body under a heavy one (a paw under an animal) sinks into
     * the ground at 30: raise it toward that limit.
     * @type {number} write only
     */
    contactHertz;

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
     *   sleepThreshold  optional m/s speed threshold (> 0 overrides Box3D's default so debris settles faster)
     *   events      whether contact/hit events are reported for this body (default true; false saves overhead on bulk rubble)
     *   material    optional physical audio material name (e.g. 'concrete', 'steel', 'wood')
     *               used automatically when the world is bound via `bro.audio.bindWorld(w)`
     *
     * @param {{half: number[], position?: number[], rotation?: number[], mass?: number,
     *          friction?: number, restitution?: number, velocity?: number[], angular?: number[],
     *          linearDamping?: number, angularDamping?: number, gravityScale?: number,
     *          kinematic?: boolean, bullet?: boolean, planar?: boolean,
     *          layers?: number, mask?: number, sleepThreshold?: number, events?: boolean, material?: string}} o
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

    /** Replaces an `addHeightField` body's heights in place (from TypedArray or `KernelBuffer`). See `docs/dynamics-bridges-api.js`. @returns {boolean} */
    updateHeightField(body, o) {}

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
     * `hold` (Hz, default 60) is how stiffly the joint keeps its bodies together
     * where they meet, with `holdDamping` (default 2); a step of many substeps
     * allows up to a quarter of its substep rate. A light body carrying a heavy
     * one (a leg under a trunk) comes apart at the default: hold it at 240 with
     * 8 substeps of a 120 Hz step.
     *
     * @param {{kind?: 'weld'|'hinge'|'ball'|'slider'|'wheel'|'distance'|'filter', a: number, b?: number,
     *          anchor?: number[], axis?: number[], anchorB?: number[], axisB?: number[],
     *          lower?: number, upper?: number, motorSpeed?: number, maxMotor?: number,
     *          target?: number, hertz?: number, damping?: number, maxSpring?: number, maxPush?: number,
     *          breakForce?: number, breakTorque?: number, hold?: number, holdDamping?: number,
     *          collide?: boolean}} o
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
    /**
     * Puts a body somewhere at once. It keeps its velocity (`setVelocity`). Moved, it wakes, and so does what lay at
     * rest on it, which falls if that was all that held it.
     */
    setPose(body, pose) {}

    /** @returns {Float32Array} linear 3, angular 3 */
    velocity(body) {}
    setVelocity(body, linear, angular) {}

    /** An impulse (N s) at a point of the world, or at its centre of mass when `at` is left out; wakes the body. */
    applyImpulse(body, impulse, at) {}

    /** A force (N) at a point of the world, or at its centre of mass when `at` is left out, for the next step; wakes the body. */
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

    /**
     * Double-precision `moveTo` (`pose` position in f64 `[x, y, z, qx, qy, qz, qw]`).
     * @param {number} [dt=1/60]
     */
    moveToD(body, pose, dt) {}

    /**
     * Binds this world to a moving/rotating f64 `Frame` (or `null` for inertial world space)
     * with optional non-inertial coupling (`{ linear?, coriolis?, centrifugal?, euler?,
     * linearThreshold?, maxLinearAccel?, maxAngularAccel? }`). Accelerations below the
     * threshold do not wake sleeping bodies inside vessels.
     * @param {Frame|null} frame
     * @param {{linear?: boolean, coriolis?: boolean, centrifugal?: boolean, euler?: boolean,
     *          linearThreshold?: number, maxLinearAccel?: number, maxAngularAccel?: number}} [coupling]
     */
    setFrame(frame, coupling) {}

    /**
     * Adds a spatial gravity zone (`kind`: `'directional' | 'radial' | 'spin' | 'zero'`,
     * `shape`: `'box' | 'sphere' | 'cylinder' | 'global'`, `priority`, `blend`, `exclusive`).
     * @param {{kind?: 'directional'|'radial'|'spin'|'zero', shape?: 'box'|'sphere'|'cylinder'|'global',
     *          center?: number[], rotation?: number[], half?: number[], radius?: number, halfHeight?: number,
     *          gravity?: number[], axis?: number[], mu?: number, minRadius?: number, omega?: number,
     *          priority?: number, blend?: number, exclusive?: boolean}} opts
     * @returns {number} zone id
     */
    addGravityZone(opts) {}

    /** Updates an existing gravity zone in place. @param {number} zone @param {Object} opts */
    updateGravityZone(zone, opts) {}

    /** Removes a gravity zone by id. @param {number} zone */
    removeGravityZone(zone) {}

    /** Evaluates net gravitational acceleration `[gx, gy, gz]` at `point` (m/s^2). @param {number[]} point @returns {Float32Array} */
    sampleGravity(point) {}

    /**
     * Moves a body (geometry, mass, material, filter, pose and velocity) cleanly into
     * `targetWorld`, converting pose and velocity across their bound `Frame`s (or explicit
     * `{ fromFrame, toFrame }`). Returns the new body id in `targetWorld` (or `-1`).
     * @param {number} body
     * @param {World} targetWorld
     * @param {{fromFrame?: Frame, toFrame?: Frame}} [options]
     * @returns {number}
     */
    transferBody(body, targetWorld, options) {}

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
     * What this world was asked that does not work out, so that it is not first seen as something
     * flying off later. Each goes to the log too, once. Each kind is there once a body or Thin, with
     * how many `times`, and `text` tells of the worst of them:
     * - a pose, push or speed for a body that is not there, is not finite, or cannot be moved so
     *   (a force on a kinematic body, anything on a fixed one): `kind` is the method;
     * - 'moveTo turn', 'moveTo far': more than 1 rad in a step, or farther than it is wide;
     * - 'hold far': a held point led faster than 15 m/s;
     * - 'held inside', 'begins inside': a rope's or cloth's point within a body;
     * - 'stretched': one that does not stretch, 1.15 of its length or more: held too far apart, or
     *   round something too wide for it.
     * @returns {Array<{kind: string, text: string, body?: number, thin?: number, times: number}>}
     */
    warnings() {}

    /**
     * What presses on what, as the last step left it: where to look first when something slides,
     * sinks or flies off for no reason one can see. Of a body (its number), of a rope or cloth (its
     * Thin), which is then `a` in each; or left out, of all, each contact once.
     *
     * - `a`, `b`: `{body}`, or `{thin, points}` with the point, edge or triangle of it that
     *   touches. `{body: -1}` is a structure's standing part.
     * - `at`: where. `normal`: from `b` to `a`, the way `a` is pushed.
     * - `press`: N along it. `friction`: N across it, on `a`.
     * - `grip`: the friction as a share of the most there can be: at 1 it slips.
     * - `slide`: m/s, of `a` over `b`. `gap`: m between them, below 0 when one is in the other.
     *
     * What touches without pressing is left out. A rope's or cloth's are none until the step after a
     * snapshot is restored.
     * @param {number|Thin} [of]
     * @returns {Array<{a: {body?: number, thin?: number, points?: number[]}, b: {body?: number, thin?: number, points?: number[]},
     *          at: number[], normal: number[], press: number, friction: number[], grip: number, slide: number, gap: number}>}
     *
     * @example
     * // Why does the cloth creep off the table?
     * for (const c of w.contacts(cloth)) if (c.grip > 0.98) console.log(c.a.points, c.at, c.press, c.slide);
     */
    contacts(of) {}

    /**
     * Draws contacts() in a scene, over all else in it: a spike each along its normal, green where it
     * grips, yellow as that nears its most, red where it slips, and a blue one for the friction. Call it
     * again after each step to keep it up; it is one node, returned, to hide or destroy.
     * @param {Object} scene - `canvas.getContext('scene')`, the world's metres its units.
     * @param {{of?: number|Thin, size?: number}} [options] - `of` as contacts() takes it; `size` the
     *   longest spike (m, 0.1), for what presses hardest; none is under a fifth of it.
     * @returns {SceneNode}
     */
    showContacts(scene, options) {}

    /**
     * The nearest body along a ray, or null. `direction` need not be unit;
     * `mask` is the layers to hit (default all). A structure's standing cells
     * are hit too, though they have no bodies: `structure` is the structure
     * (Structure.id) a hit is of, a standing cell or a body of it, else -1;
     * `cell` the standing cell hit (`body` -1), else -1.
     * @param {number[]} origin
     * @param {number[]} direction
     * @param {number} [maxDistance=1000]
     * @param {number} [mask]
     * @returns {{body: number, instance: number, structure: number, cell: number, point: number[], normal: number[], distance: number}|null}
     */
    raycast(origin, direction, maxDistance, mask) {}

    /**
     * What a body would be in the way of, or in, if it stood at `pose` (left out: where it is): the numbers of
     * the bodies, none if it fits. It is not moved, nor need the world step. Only what it collides with counts
     * (its layers, its group), sleeping or not; -1 is a structure's standing part. Ropes and cloth are not looked at.
     *
     * `gap` is the room to keep about it (m). It is a little below 0, so what it only rests on or stands
     * against is not in its way; 0.3 asks for 30 cm all round, the floor's too. A mesh is its faces: what is wholly inside a
     * closed one meets none. The body itself is of convex shapes; one that is a mesh or a height field throws.
     * @param {number} body
     * @param {number[]|Float32Array} [pose] - [x, y, z, qx, qy, qz, qw]
     * @param {{gap?: number, mask?: number}} [options] - `gap` -0.01; `mask` the layers to look at, all
     * @returns {number[]}
     *
     * @example
     * const there = w.pose(crate);
     * there[0] += 2;
     * if (!w.overlaps(crate, there).length) w.setPose(crate, there);
     */
    overlaps(body, pose, options) {}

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
     * for none). A structure's standing cells are met as well: the members
     * about the capsule's way are given their bodies, as for a body moving
     * there.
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

    // Procedural @cpu kernel fields (plane / sphere / 3D sdf), bulk instance
    // tables (typed arrays / KernelBuffer / InstancedMesh), raycastBatch, and
    // syncInstances are documented in docs/dynamics-bridges-api.js.

    /**
     * Its bodies and joints, the bodies awake, and the last step's wall time
     * (ms), split into its structures' work ahead of the solve (`beforeMs`:
     * holding members that something nears, blows struck), the solve
     * (`solveMs`: Box3D's step and its events) and the structures' work after
     * it (`afterMs`: weighing, breaking); and, outside `stepMs`, the snapshot
     * made after it for the queries that never join a step (`publishMs`).
     * `thinMs` is the ropes' and cloths' part (`addThin`). Cheap:
     * read it every step.
     * @type {{bodies: number, joints: number, awake: number, workers: number, stepMs: number,
     *         beforeMs: number, solveMs: number, afterMs: number, thinMs: number, publishMs: number}}
     */
    get counts() {}

    /**
     * A rope, a cord, a strand of hair, a band or a sheet of cloth (src/dynamics/thin.h), stepped
     * with the world and against its bodies both ways: a load hangs on a rope, a rope drags what
     * it is round, a sheet lies over what is under it and folds on itself. It keeps its length and
     * its thickness, does not go through itself, and grips by friction, so a knot tied in it holds.
     *
     * `points` alone, one after another, make a cord; with `triangles` they make a sheet.
     *   radius     half its thickness (m, 0.005)
     *   mass       of all of it (kg, 0.1)
     *   friction   of its surface (0.5); with a body, the root of the two's product
     *   stretch    how much longer it gets a newton of pull (1/N, 0: not at all); a sheet, a newton
     *              a metre of its width, however fine its mesh. One of 0 goes taut as cloth does:
     *              under its own weight it gives under 1 %, under a great load a few per cent
     *   bend       how it resists bending (0): a cord's E I (N m^2; 4 mm rope about 1e-4), a
     *              sheet's stiffness (N m; cotton about 1e-5)
     *   keepShape  true: it bends back to the shape it was made in, not to straight or flat
     *   closed     true: a cord whose last point is joined to its first
     *   damping    how fast neighbours come to one speed (1/s, 3)
     *   drag       of the air or water it is in, and of the wind on it (1.1; 0: it drags in none)
     *   density    of what it is made of (kg/m^3, 1300), by which it sinks or floats (`setWater`, docs/dynamics-water-api.js): cotton
     *              1500, nylon 1140, polypropylene 910, water weed 900 to 1000
     *   strength   the pull a cord parts at (N), or a sheet tears at (N a metre of its width, across
     *              the pull; 0: none). Cotton is 5000 to 15000, paper 2000, a rotten rag some 100s
     *   touchSelf  false: it does not mind itself (cheaper; for what never folds)
     *   layers, mask  as a body's
     * Points a cord's thickness apart, or nearer, bend and knot best; what is longer between two
     * points still touches along the whole of it. Points must not begin inside a body, or nearer
     * than the thickness to another part of it.
     *
     * A body meets a sheet at its points and edges, not inside its triangles: make those no larger
     * than what is to lie on it.
     *
     * A sheet tears where it is pulled hardest, along its triangles' edges, and goes on tearing at
     * half of what it took to begin, up to some five edges each way a step. Its points part there:
     * `count` grows and `triangles()` changes, told by `torn`, so draw it from those:
     * `if (c.torn !== seen) { seen = c.torn; indices = new Uint32Array(c.triangles()); }`, and
     * take a new point's texture place from the one it was torn from (`sources()`).
     *
     * In wind (`setWind`) a sheet flaps and draws as cloth does: a flag flies from some 5 m/s and
     * flaps the faster the harder it blows, a sail at 20 degrees to the wind is lifted across it
     * more than it is pushed along, and what holds it feels that. No thing is in the lee of another:
     * give what lies behind something less wind, a point at a time.
     *
     * A rope that frays is made of its strands, each a cord: one straight for a core, six laid round
     * it at 2.2 radii, a turn in some 50 radii, all held where the rope is, each of its own
     * `strength`. The core, the shortest, takes the load and goes first, then the weakest of the
     * others, and what has parted springs out of the lay. (Seven of 90 points, about 60 ms a step.)
     * A cord that has parted has a gap between two points farther apart than they were: draw it in
     * pieces.
     *
     * Not in it: a cord does not twist, and the world's rays and queries do
     * not meet thin things. A snapshot (`bro.timeline.trackDynamics`) keeps them, for a world with
     * the same ones.
     *
     * It costs by its points and by what touches: a rope of 160 points over a post about 2 ms a
     * 1/60 s step, a knot in 240 points about 10 ms, 625 points of cloth folded on themselves
     * about 40 ms (`counts.thinMs`; `thinRate` trades that against stiffness). Cloth of 256 points
     * or more is shared among the world's `workers` (up to 8), to the same result: that one takes
     * about 14 ms on 8, a skirt of 1456 points on a walking figure 71 ms on one and 17 on 8, and
     * on a running one 27 on 8.
     *
     * @param {{points: number[]|Float32Array, triangles?: number[]|Int32Array, radius?: number,
     *          mass?: number, friction?: number, stretch?: number, bend?: number, keepShape?: boolean,
     *          closed?: boolean, damping?: number, drag?: number, density?: number, strength?: number,
     *          touchSelf?: boolean, layers?: number, mask?: number}} o
     * @returns {Thin}
     *
     * @example
     * const points = [];
     * for (let i = 0; i <= 40; i++) points.push(0, 3 - i * 0.05, 0);
     * const rope = w.addThin({ points, radius: 0.006, mass: 0.15 });
     * rope.hold(0);                                    // where it is
     * rope.hold(40, { body: crate });                  // where it is, on the crate
     */
    addThin(o) {}

    /**
     * Cords as `InstancedMesh.setTubeSegments` draws them, each a round tube of its own radius that
     * bends without a crack: all the world's cords, or those given. Ask again after each step; it goes
     * with a rope that is hauled or cut.
     *
     * @example
     * const ropes = scene.createInstancedMesh({ color: [0.3, 0.27, 0.22, 1], roughness: 0.8 });
     * w.step(dt);
     * ropes.setTubeSegments(w.cordTubes());
     * @param {Thin[]} [cords]
     * @returns {{segments: Float32Array, tangents: Float32Array}}
     */
    cordTubes(cords) {}

    /** How many times a second thin things are solved (960). Fewer is cheaper and softer. @type {number} write only */
    thinRate;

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
     * wider dent bends each joint less for its depth and bends more of them;
     * but no wider than it can spread, at about 60 m/s, while the blow lasts
     * (its depth over the blow's speed): faster than 48 m/s a blow keeps near
     * the striker, the faster the nearer, so a small fast thing punches a
     * hole where a slow heavy one crumples a breadth. So a heavier blow
     * crumples a building's face deeper and broader, and tears nothing; the thing that struck follows the dent in and rests in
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

    /**
     * Synchronizes static rigid-body trimesh colliders for every enabled
     * non-foliage region of a `VoxelWorld` (`bro.voxeldag.createWorld(scene)`),
     * `VoxelWorldNode`, or all voxel worlds inside a `SceneGraph`.
     *
     * Tracks each `(nodeId, regionId)` by its monotonic `VoxelRegion.generation`:
     * unchanged regions are skipped in O(1), mutated regions re-extract and
     * replace only their own static mesh collider, and deleted/emptied regions
     * have their bodies removed automatically.
     *
     * @param {Object} source - `VoxelWorld`, `VoxelWorldNode`, or `SceneGraph`
     * @param {{maxTrianglesPerRegion?: number, friction?: number, restitution?: number, layers?: number, mask?: number, force?: boolean, includeFoliage?: boolean}} [options]
     * @returns {{updatedRegions: number, removedRegions: number, unchangedRegions: number, activeBodies: number, triangles: number, bodies: Int32Array}}
     */
    syncVoxelWorld(source, options) {}

    /**
     * Removes all static trimesh collider bodies previously created by
     * `syncVoxelWorld` for `source` (or for all synced voxel worlds when
     * `source` is omitted).
     *
     * @param {Object} [source] - optional `VoxelWorld`, `VoxelWorldNode`, or `SceneGraph`
     * @returns {number} number of removed static bodies
     */
    removeVoxelWorld(source) {}
}

/** A rope, band or sheet in a World (`World.addThin`). Its points are numbered as they were given. */
class Thin {
    /** Takes it out of its world. */
    destroy() {}

    /** @type {number} */
    get id() {}

    /** Its points; 0 once destroyed. @type {number} */
    get count() {}

    /** x y z a point, into `out` when given. @param {Float32Array} [out] @returns {Float32Array} */
    positions(out) {}

    /** m/s, x y z a point. @param {Float32Array} [out] @returns {Float32Array} */
    velocities(out) {}

    /**
     * The pull in each edge over the last step (N; below 0 pressed): of a cord, edge i is from
     * point i to the next, and a closed one's last is from its last point to its first.
     * @param {Float32Array} [out] @returns {Float32Array}
     */
    pulls(out) {}

    /** Puts every point somewhere, at rest unless given speeds. @param {number[]|Float32Array} positions @param {number[]|Float32Array} [velocities] */
    place(positions, velocities) {}

    /**
     * Holds a point: in the world, at `[x, y, z]` or where it is; or on a body, `{body, at}`, at a
     * place given in the world (where it is, when left out) that then goes with the body. A point
     * held in the world is carried to a new place over the next step: hold it again each step to
     * lead it by hand. What it is held on a body by does not touch that body near there.
     * Things held on a body at one place (four slings on a hook) do not touch each other near there.
     * A body on joints bears what is held on it with all it is jointed to, so a light hook welded to
     * a ceiling, or a boom on its motor, carries a load many times its own weight.
     * @param {number} point
     * @param {number[]|{body: number, at?: number[]}} [where]
     */
    hold(point, where) {}

    /**
     * Leads every point: each is held in the world and carried to its place in `positions` (x y z a
     * point) over the next step. A sheet led each step is a surface that goes and changes its shape
     * as it is told, whatever it meets: an animated body's skin, for clothes to be worn on. It costs
     * only where something thin is near it. Bodies that can move feel it; give it a `mask` of the
     * clothes' layer alone if none should. `letGo` its points and it is cloth again.
     *
     * Lead the skin as finely as it is drawn: what is drawn finer than what the cloth lies on shows
     * through it by the difference (2 mm for a figure led by 3 cm triangles, none by 1.8 cm). A
     * figure of 7500 points running in a sleeve and a cape (2840 points) takes about 42 ms a
     * step on 8 threads.
     *
     * @example
     * const skin = w.addThin({ points: body.positions, triangles: body.indices, radius: 0.003, touchSelf: false });
     * // each frame, before w.step:
     * const now = body.clone();
     * now.applySkinning(weights, clip.evaluate(skeleton, t).computeSkinningMatrices(skeleton));
     * skin.lead(now.positions);
     * @param {number[]|Float32Array} positions
     */
    lead(positions) {}

    /** @param {number} point */
    letGo(point) {}

    /** The wind on it (m/s; it flaps in it, and a sail is lifted by it as well as pushed): one `[x, y, z]` for all, or x y z a point; `[]` for none. @param {number[]|Float32Array} wind */
    setWind(wind) {}

    /**
     * A sheet's triangles as they are now, three points each: in the order it was made with, and
     * with the same corners but where it has torn, where they are new points. @returns {Int32Array}
     */
    triangles() {}

    /** Of each of a sheet's points, the one of those it was made with that it is, or was torn from. @returns {Int32Array} */
    sources() {}

    /** Goes up each time a sheet's `triangles` change. @type {number} */
    get torn() {}

    /** Parts a cord between point `edge` and the next. False when there is no such edge, or it is a sheet's. @param {number} edge @returns {boolean} */
    cut(edge) {}

    /**
     * Winds a cord in at its last point at `speed` m/s, or pays it out (less than 0), until told
     * otherwise; 0 stops it. A crane's hoist, a winch, an anchor line, a reel, a lift. Hold that point
     * where the drum or the sheave is, and what hangs at the other end goes as far as the rope does,
     * and pulls with what it weighs.
     *
     * Points come and go before the last: `count` changes, so draw the rope from `positions()` each
     * frame, and the drum's end is `count - 1`; every other point keeps its number. It stops by itself
     * when all but two edges are in, or where the cord has parted. It comes to `speed` evenly over the
     * next step. Set a heavy load going over some tenths
     * of a second, as a winch does: at once, it takes many times its weight.
     *
     * Throws for a sheet, a `closed` cord and one that keeps its shape.
     *
     * @example
     * const n = 60, points = [];
     * for (let i = 0; i <= n; i++) points.push(0, 10 + i * 0.5, 0);      // from the load up
     * const rope = w.addThin({ points, radius: 0.015, mass: 150 });
     * rope.hold(0, { body: load });
     * rope.hold(n, { body: boom });      // at the boom's tip, and goes with it
     * // each step, the lever's speed eased in:
     * speed += Math.max(-a * dt, Math.min(a * dt, lever * 1.5 - speed));
     * rope.haul(speed);
     * w.step(dt);
     * rope.length;                       // m of it out
     * rope.pulls()[0];                   // N on the hook
     * @param {number} speed
     */
    haul(speed) {}

    /** How long a cord is, unstretched: as made, and as wound in or paid out since (m); 0 for a sheet. @type {number} */
    get length() {}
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

    /** Its number in its world: what World.raycast gives as a hit's `structure`. @type {number} */
    get id() {}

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
     * The nearest standing cell along a ray, or null (World.raycast finds
     * these too, with every other structure and body). The hit is on the cell's box where it stands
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
