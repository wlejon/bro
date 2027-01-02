// ── bro.creature ─────────────────────────────────────────────────────────────
//
// Procedural creatures. `scene.createCreature` makes a skinned mesh posed every
// step by an engine rig: it moves the creature over the ground at the speed
// and turn it is told, sets each foot down where its gait steps and keeps it
// there till it lifts, bends each leg to reach its foot (the knee bending the
// way it bends at rest), leans the body with the land, shares the gaze along
// the neck, blends the poses it is told to take (some swinging at their own
// rate: a wing's beat, a breath), and lets the bones that should swing after
// the body (a tail, ears) lag and settle. The app decides what the creature
// does; it never computes a bone.
//
// Conventions
//   Model space: +Z the creature's way, +Y up, +X its left, its feet on y = 0.
//   A bone rests at `at` and turns about there; its angles are radians about
//   x (a nod: + brings +Y toward +Z, the head down), y (a turn to its left)
//   and z (a roll), carried down the hierarchy.
//   The node stands at (x, y, z) and is never rotated: the rig turns the bones.
//
// A typical flow:
//   const ground = new bro.creature.Ground();
//   ground.set('meadow', x0, z0, 0.25, cols, rows, heights);
//   const body = bro.creature.flesh(parts, { cell: 0.0125 });       // a skinned body
//   const deer = scene.createCreature({ mesh, skin, bones, legs, gaits, poses, look, ground, at: [x, z] });
//
//   // per frame, from the app's behaviour
//   deer.going = 0.9; deer.turn = 0.3; deer.pose('graze', 1);
//   deer.lookYaw = 0.4;
//   // (the scene's tick moves and poses it; or step: 'manual' and deer.step(dt))

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * One bone: where it rests and what it hangs from. Also accepted as the array
 * `[name, at, parent]`. Bones must come parent before child.
 * @typedef {Object} CreatureBone
 * @property {string} name
 * @property {Array<number>} at - [x, y, z] where it rests (m).
 * @property {string|number} [parent] - a bone's name or index; none (or -1) at a root.
 */

/**
 * A leg: its bones from where it hangs to its foot, each hanging from the one
 * before. Three bones give two segments (hip, knee, foot); four give three
 * (a hoofed leg's upper, lower and cannon, then its hoof). The last bone is
 * the foot: its rest point is set on the ground at its rest height wherever
 * the leg steps. The first hangs from the body (`pelvis`, `chest`, ...).
 * @typedef {Object} CreatureLeg
 * @property {Array<string|number>} bones
 * @property {number} [lean=0] - three segments: how far the cannon leans with the leg.
 * @property {number} [fold=0] - how far the cannon folds as the foot lifts (radians at the top of a swing; + swings the hoof back).
 * @property {number} [footFold=0.9] - how far the foot follows its fold.
 * @property {number} [footLevel=0.9] - how much of the body's pitch the foot undoes (1: level with the world).
 * @property {number} [slide=0] - m the leg's root slides toward a foot past its reach (a shoulder blade's travel).
 * @property {number} [out=0] - m wider (out from the body's middle, on its own side) it sets its foot down at a fast gait: all of it where its gait has a foot down 40% of the time or less, none at 60% or more (a hind foot landing beside the print the fore on its side has just left, not on its heel).
 *
 * A standing foot still past reach after its slide lets the body down (see
 * `dip`) and, walking, pitches it toward that end until the foot reaches (a fore
 * hoof stepped down a ledge brings the shoulders down after it); one stretched
 * farther steps at once, out of its gait's turn, while enough others stand (a
 * biped never lifts both; one stretched far, as it bolts, while any other
 * stands), and waits down till its gait has it down again. The last 3% of a
 * leg's reach comes softly, the foot a few millimetres short of a straight leg
 * rather than the knee snapping straight.
 *
 * A standing foot points where it was set down to point while the body turns over it, as far
 * as an ankle twists (0.6 rad), and comes round to the body's way in its next swing.
 *
 * A swing goes as its gait's phase has it, but never back, never faster nor
 * sooner up to speed than a swing of its pace, and never through the ground:
 * a gait that changes under it (from one to the next, or setting off) does not
 * throw the foot, and a swing its gait cuts short ends before the foot is set
 * down. `bro.eye.gait` judges how well the feet keep.
 */

/**
 * A way of going, full at `speed` and blending in from `from` (m/s). Gaits go
 * from the slowest to the fastest; the first is the slowest walk.
 * @typedef {Object} CreatureGait
 * @property {string} [name]
 * @property {number} [speed=0]
 * @property {number} [from=speed]
 * @property {number} [duty=0.6] - the share of a cycle each foot is down (0..1).
 * @property {Array<number>} phases - per leg, where in the cycle (0..1) it lifts.
 * @property {number} [lift=0.08] - m the foot rises at the top of its swing.
 * @property {number} [fold=1] - scales each leg's fold.
 * @property {number} [bob=0] - m the body rises and falls, twice a cycle, walking. Running (a foot
 *   down 50% of the time or less; blending in from 60%) its height is its legs' pushes instead: each
 *   foot pushes as a half sine over its stance, as strong over a cycle as its weight, and between
 *   them it falls at g, highest in its flight, and there `bob` higher than it stands.
 * @property {Array<number>} [stride=[0.8, 0.2]] - a stride's length: a + b * speed (m).
 */

/**
 * The gait settings `Creature.optimizeGait` tunes (`strideA`, `strideB`: `stride`'s a and b).
 * @typedef {{duty: number, lift: number, strideA: number, strideB: number, bob: number, fold: number}} GaitTuning
 */

/**
 * A gait's means over a trial walk, from `Creature.optimizeGait`: `meanStretch` (m past reach, per
 * foot), `meanSlide` (m), `meanDip` (m), `meanPitch` (rad), `forcedFrac` (share of feet stepping out
 * of turn) and the `cost` they make.
 * @typedef {{cost: number, meanStretch: number, meanSlide: number, meanDip: number, meanPitch: number, forcedFrac: number}} GaitMetrics
 */

/**
 * One bone's share of a pose.
 * @typedef {Object} CreaturePoseBone
 * @property {string|number} bone
 * @property {Array<number>} [rot] - [x, y, z] radians it is turned by.
 * @property {Array<number>} [swing] - [x, y, z] radians it swings by at the pose's rate.
 * @property {Array<number>} [phase] - [x, y, z] radians each axis's swing is ahead by.
 * @property {Array<number>} [offset] - [x, y, z] m it is moved by, in its parent's frame.
 * @property {number|Array<number>} [scale] - how it is sized (1 as it is); blended by the pose's weight.
 */

/**
 * A pose: what each of some bones does, taken in by its weight. Weights add:
 * two poses at 0.5 each are half of each, on top of one another.
 * @typedef {Object} CreaturePose
 * @property {string} name
 * @property {Array<CreaturePoseBone>} bones
 * @property {number} [rate=0] - Hz its swings go at (`poseRate` changes it); with `clock: 'cycle'`, swings a gait cycle.
 * @property {number} [ease=3] - 1/s its weight comes to what it is set to (0: at once).
 * @property {number} [weight=0] - its weight to begin with.
 * @property {{gait?: string, speed?: number}} [follow] - its weight follows how much the
 *   named gait is in use, or the speed (speed / `speed`, to 1), or with both, the one times
 *   the other, and `pose()` does not set it: a trot's carriage of the head, the nod of
 *   walking, a gallop's rock growing as it goes faster.
 * @property {'time'|'cycle'} [clock='time'] - its swings keep time, or keep step with the gait.
 */

/**
 * @typedef {Object} CreatureLook
 * @property {Array<string|number>} bones - neck to head.
 * @property {Array<number>} [share] - per bone, its share of the gaze's yaw and pitch (even, by default).
 *   The yaw turns each bone about the body's up, however the neck is bent; the pitch nods it about its own left.
 * @property {number} [maxYaw=1.4]
 * @property {number} [maxPitch=0.8]
 * @property {number} [ease=3] - 1/s the gaze follows lookYaw / lookPitch.
 */

/**
 * A bone that swings after the body: its tip lags where the bone would put it.
 * @typedef {Object} CreatureSpring
 * @property {string|number} bone
 * @property {Array<number>} [tip] - [x, y, z] the rest point it swings by (default its first child's rest point).
 * @property {number} [stiffness=120] - 1/s^2 it is pulled back by.
 * @property {number} [damping=9] - 1/s, of how it moves against where its rest point is carried (not
 *   through the air): going steadily it hangs as it does standing, and swings as its body starts, stops,
 *   turns and bounces. Put far (a few arms' lengths in a step), it starts over there.
 * @property {number} [gravity=0] - m/s^2 it hangs by.
 * @property {number} [drag=0] - 1/s, the air's hold on it: going steadily at v m/s it trails
 *   drag·v/stiffness m behind where it would hang (as hair streams out behind the faster it goes).
 * @property {number} [most=0] - Radians (to π/2) it swings at most from where its bone would put it. 0: no stop.
 * @property {Array<number>} [toward] - [x, y, z] in model space: `most` holds only for swinging this way (a tail
 *   stops at the rump, [0, 0, 1], and flies up behind as it likes).
 */

/**
 * A bone that twitches of itself now and then (an ear's flick, a tail's).
 * @typedef {Object} CreatureTwitch
 * @property {string|number} bone
 * @property {Array<number>} amp - [x, y, z] radians at the height of a twitch.
 * @property {number} [rate=1]
 * @property {number} [seed=0] - sets this one apart from another's.
 */

/**
 * `scene.createCreature` options: a skinned mesh's (as `createSkinnedMesh`
 * takes them: `mesh` and `skin`, or skinned `geometry` and `lods`, `name`,
 * `castsShadow`, material keys) and its rig. A herd made from one body gives
 * each the same `lods` (skinned geometry at a few levels of detail,
 * `scene.createGeometry(mesh, { skin })`): the body is uploaded once, a far
 * one draws and casts its coarse level, and the ray-traced scene refits every
 * creature's in one build a frame.
 * @typedef {Object} CreatureOptions
 * @property {Mesh|Object} [mesh] - with `skin`, when not `geometry` / `lods`.
 * @property {SkinData} [skin] - its bone indices are `bones` order.
 * @property {SceneGeometry} [geometry] - skinned geometry (SkinnedMeshNodeOptions.geometry).
 * @property {Array<{geometry: SceneGeometry, maxDist?: number}>} [lods] - levels of it (SkinnedMeshNodeOptions.lods).
 * @property {{length?: number, shells?: number, density?: number, maxDist?: number, clump?: number}} [coat] - its hair, drawn
 *   as shells near the camera (SkinnedMeshNodeOptions.coat), over the mesh's uv in metres.
 * @property {Array<CreatureBone|Array>} bones
 * @property {string|number} [root=0]
 * @property {Array<CreatureLeg>} [legs]
 * @property {Array<CreatureGait>} [gaits] - required with legs; each has a phase per leg.
 * @property {Array<CreaturePose>} [poses]
 * @property {CreatureLook} [look]
 * @property {Array<CreatureSpring>} [springs]
 * @property {Array<CreatureTwitch>} [twitches]
 * @property {Ground} [ground] - what it walks on (else y = 0).
 * @property {Array<number>} [at] - [x, z] to stand it at.
 * @property {number} [yaw=0] - radians, its way from +Z toward +X.
 * @property {'scene'|'manual'} [step='scene'] - the scene's tick steps it, or the app's `step(dt)`.
 * @property {number} [accel=3.5] - m/s^2 its speed changes by.
 * @property {number} [pitchFollow=0.9] - how much of the ground's slope it leans with, fore and aft
 *   (the ground as a plane through the ground under its feet's rest points and under its standing feet).
 * @property {number} [rollFollow=0.4] - and side to side.
 * @property {number} [bodyEase=7] - 1/s its height and lean follow the ground.
 * @property {number} [sink=0.012] - m it stands into the ground.
 * @property {number} [dip=0.05] - m at most its body is let down for standing feet past reach.
 * @property {number} [pitchGyration=0] - running, its trunk's radius of gyration as a share of the span of its feet: each foot's push pitches it about its middle by how far ahead or behind it stands (its fores lift its nose, its hinds its hips), turning on steadily in its flight. 0: its pushes do not pitch it.
 * @property {number} [headSteady=0] - how much of its gait's pitch (`gaitPitch`) its neck takes back, shared among its look's bones as its gaze is: its head carried level and steady over its withers as its trunk pitches.
 * @property {number} [headNod=0] - walking, how far (radians) its neck nods down, shared among its look's bones, as its withers sink between its fores' strides, and as far up as they rise over a fore: twice a stride, fading out as it breaks into a run.
 * @property {number} [foreLoad=0.5] - the share of its weight its feet ahead of their middle bear between them (a horse's 0.58): running, they push the harder for it, and it pitches about its weight's middle, that much forward.
 * @property {number} [farDistance=90] - m from the camera past which, standing still, it is posed every `farEvery` steps.
 * @property {number} [farEvery=4]
 */

/**
 * @typedef {Object} CreatureFoot
 * @property {Array<number>} at - [x, y, z] where it stands (on the ground), or is in its swing.
 * @property {Array<number>} to - [x, y, z] where, in its swing, it is to be set down (where it last was, standing).
 * @property {boolean} lifted
 * @property {number} lift - m over the ground in its swing.
 * @property {number} grounded - 1 set on the ground, 0 taken by the poses.
 * @property {number} stretch - m its leg is past its reach (after its root's slide; below 0, slack).
 * @property {number} roll - radians its heel has rolled up over its toe: standing behind its leg's root and past reach, its ankle rises and comes forward about its toe, which stays; rolled near 0.9, as far as it goes, and still past reach, it steps.
 */

/**
 * @typedef {Object} CreatureFootfall
 * @property {number} leg
 * @property {'lift'|'down'} kind
 * @property {Array<number>} at - [x, y, z]
 * @property {number} speed - the creature's speed then (m/s).
 * @property {number} hit - m/s the foot came down at: with a body (`makeBody`), its
 *   footfalls are its feet's contacts, a foot down the step it presses the ground and
 *   lifted once it has not for 0.06 s; without one, they are its gait's, and this is 0.
 */

/**
 * `bro.creature.flesh` parts: a cone with round ends from `a` to `b`, anywhere
 * (a muscle sits off its bone). Its section is in its own frame: across it is
 * level and square to it, its up square to that; a part near upright (a leg)
 * has its up forward, so a leg's `up` is its front and `down` its back.
 * @typedef {Object} FleshPart
 * @property {Array<number>} a
 * @property {Array<number>} b
 * @property {number} ra - radius at a (m).
 * @property {number} rb - radius at b.
 * @property {number} [mid] - its radius halfway, swelling to it (a muscle's belly); unset, a straight taper.
 * @property {number} [flat=1] - how wide it is for its height (1 round).
 * @property {number} [flatb] - the same at `b`, running evenly from one to the other; unset, `flat` all along. (A body of many parts end to end steps at each join where its breadth for its height changes, without it.)
 * @property {number} [up=1] - how far its section reaches above its axis, for its radius.
 * @property {number} [down=1] - and below it: a barrel's belly hangs (down 1.3, up 0.8).
 * @property {number} [square=0] - its section from round (0) to a box with rounded corners (1): a head's flat sides and brow, a cannon's flattened shank, a hoof's wall.
 * @property {number} [melt] - how softly it runs into the rest (m): small for a bone's edge, large for a belly; unset, the body's.
 * @property {number} [run] - parts of the same run (any number but 0) laid end to end are one volume, a tail's or a neck's many sections: it does not swell where two of them meet, and runs into the rest by its parts' `melt`.
 * @property {boolean} [cut] - carved out of the rest, as softly as its melt (an eye's socket, a flank's hollow), not added.
 * @property {number} bone - the bone that carries it (unused by a cut).
 */

/**
 * @typedef {Object} FleshBody
 * @property {Float32Array} positions
 * @property {Float32Array} normals
 * @property {Uint32Array} indices
 * @property {Float32Array} weights - 4 per vertex.
 * @property {Uint32Array} bones - 4 per vertex.
 */

// ── Creature ─────────────────────────────────────────────────────────────────

/**
 * What `scene.createCreature` returns: the handle that drives the rig.
 */
class Creature {

  /** @readonly @type {SceneNode} the skinned mesh it poses. */
  node;

  /** @readonly @type {number} */
  x;
  /** @readonly @type {number} the height it stands at. */
  y;
  /** @readonly @type {number} */
  z;
  /** @readonly @type {number} radians, its way from +Z toward +X. */
  yaw;
  /** @readonly @type {number} m/s, as it is going (it comes to `going` at `accel`). */
  speed;
  /** @readonly @type {number} radians it leans fore and aft with the ground (+: nose down). */
  pitch;
  /** @readonly @type {number} 0..1 through its gait's cycle. */
  cycle;
  /** @readonly @type {number} m its body is carried above (+) or below its standing height by its gait's rise and fall (`bob`). */
  bob;
  /** @readonly @type {number} radians its gait's pushes pitch it by, nose down + (`pitchGyration`). */
  gaitPitch;
  /** @readonly @type {number} m it is let down by so its standing feet reach (at most its `dip`). */
  dipped;
  /** @readonly @type {number} which gait it is in: 0 the first, 1 the second, 1.5 halfway from the second to the third. */
  gait;

  /** @type {number} m/s it should go at. */
  going;
  /** @type {number} rad/s it turns at (+: to its left). */
  turn;
  /** @type {number} radians to its left it looks (clamped to the look's maxYaw). */
  lookYaw;
  /** @type {number} radians up it looks. */
  lookPitch;
  /** @type {number} radians it pitches by on top of the ground's lean (+: nose down). */
  tilt;
  /** @type {number} radians it rolls by (+: its left side up). */
  roll;
  /** @type {number} m it stands over where its feet would put it. */
  height;
  /**
   * @type {Array<number>} [x, z] m (world) each foot in its swing is set down
   * past where its gait aims it: a body that keeps its own balance (a physical
   * one) steps where it catches itself. [0, 0] unless set.
   */
  stepBias;
  /**
   * @type {'walk'|'free'} 'walk' moves it over the ground by `going` and
   * `turn`; 'free' leaves where it is to `setFree` (a flight, a leap): its feet
   * hang under it, and as it comes back to 'walk' they are set down there.
   */
  drive;

  /** @readonly @type {Array<CreatureFoot>} */
  feet;

  /**
   * Go on dt seconds and pose it. Only for `step: 'manual'`; otherwise the
   * scene's tick does this. Far from the camera and standing still it is posed
   * every `farEvery` steps.
   *
   * With `glide` its bones go there from the pose shown now over so many seconds of the
   * scene's time (SceneNode.setSkinningMatrices): stepped a few times a second it still moves
   * every frame. Its node's position is taken at once.
   * @param {number} dt
   * @param {number} [glide=0] seconds
   * @returns {Creature}
   */
  step(dt, glide) {}

  /**
   * Stand it at (x, z) facing yaw, at once, its feet under it and still.
   * @param {number} x @param {number} z @param {number} [yaw]
   * @returns {Creature}
   */
  place(x, z, yaw) {}

  /**
   * Move it by (dx, dz) at once, its feet staying where they stand (it goes
   * by a trunk, never through it).
   * @param {number} dx @param {number} dz
   * @returns {Creature}
   */
  shift(dx, dz) {}

  /**
   * Put it at (x, y, z) facing yaw and drive it freely (`drive = 'free'`).
   * @param {number} x @param {number} y @param {number} z @param {number} [yaw]
   * @returns {Creature}
   */
  setFree(x, y, z, yaw) {}

  /**
   * Give it weight: a body in `world` (bro.dynamics), a capsule a bone, sized
   * and weighed from its flesh (`parts`, as `bro.creature.flesh` takes them),
   * jointed where its bones hang (past a leg's root they bend about its side
   * only). Built at its pose now; made again if it has one. From then on its
   * rig is what it means to do and the body does it:
   *
   *   each joint is a soft servo toward the rig's turn of its bone, as stiff as
   *     `stiffness` N m a radian per kg of a creature 0.30 m high (legs; its
   *     trunk 6x, neck and tail 0.3x), carrying its load: what hangs below it,
   *     and the ground's push at the feet that stand;
   *   its swinging feet are set down where it would come to rest (`stepBias`,
   *     by `stepGain`);
   *   its motor blocks (their options in `motor`) stand it and draw it on, with
   *     no hand holding it up.
   *
   * A walk it can do keeps a foot down on each side. Each standing leg is a
   * spring from its hip to its foot,
   * carrying its share of the weight toward the length its rig's shape gives it
   * now (`legStiffness`, of its weight over its length; `legDamping`, of
   * critical; running, from trot on, `runStiffness` instead: struts it vaults
   * over walking, springs it bounces on running); its feet's pushes are the nearest to the springs' that also draw
   * its weight back over its feet and turn its trunk back (its posture and its
   * righting, through the ground only, so it can be knocked over; `righting`
   * times 9 rad/s, damped 0.78: asked hard through its feet, it threw it about). Its paws
   * have pads, flat on the ground, `pad` of their thickness long each way fore
   * and aft; a paw is pushed at its middle, a foot lying long along the ground
   * (each way more than twice as long as it is thick, as a hare's hind foot) at
   * its heel and its toe, so its weight can stand anywhere along it. A swinging foot is drawn across the ground to where its rig sets it
   * down by its leg's own pull (`swingHz`; at most `swingMost` times its leg's
   * weight, running `runSwingMost`; the trunk takes it back at the hip). Its rig follows its body across
   * `follow` times its pace (v^2 / (g h), h its height) of the way each step, so
   * it steps from where it is. Stopped, its feet stay down out of their turn
   * (it holds a shove itself; on feet 8 cm apart, a step lifted to fix its
   * stance rolled a fox over). On one or two feet it cannot hold itself on
   * them, so standing too its rig follows its body and it catches itself by
   * stepping. Its feet stand `stance` of its height further out
   * to each side than its bones have them. Walking, a standing leg's hip is held
   * `stanceHip` as hard as its joints are (its feet's pushes stand it, not its
   * hip's pull toward its rig's angle); trotting on, as hard. Walking, its neck
   * and head are held `steadyHead` of the way in the world as its rig has them,
   * not as its trunk carries them, so its head stays steady while its shoulders
   * roll under it (a fox's head turned 1.8 rad/s rms where 2.35, its loin 1.0);
   * eased out from walk to trot. (Wholly so, each joint's aim taken from where
   * its parent is now, a long neck chased its own joints: a six-legged hexa's
   * head shook at 9 rad/s; at 0.8 a cow's heavy low head threw her; at 0.6
   * the hexa's turns 0.83 rad/s and the cow walks.) Down (its trunk over 1 rad from upright as its
   * rig has it), it is limp: its legs push nothing, its joints carry nothing
   * and hold a fifth as hard. Then it gets up (Recover; `getUp` 0: it stays
   * down): still, or down 2.5 s, its legs folded under it, it rolls itself onto
   * its belly by the shortest way, turned by at most `getUp` of half its weight
   * times its height (`body.getUp` reports it); its rig is set again where it
   * lies, its feet drawn out from under it to where its rig stands them, and it
   * rises on them as its tone comes back, held so till it stands level and
   * still (or 6 s), no leg pushing more than twice its whole weight while it
   * gets up. Its rig neither goes, turns nor steps from the blow till it is up,
   * then goes on as it is told. Turned round by a blow without falling (more
   * than some 70 degrees), it faces the way it now faces: its rig is set again
   * under it, heading as its trunk heads. Foxes hit 5-8 N s from the side, standing or
   * walking 0.4 m/s, all of 8 up again in 2.6-4 s; shoved about 2 m/s, standing
   * or walking 0.5 m/s, deer, leopards, bears, horses, cows and six-legged
   * hexas get up 6 to 8 of 8 (a cow in up to 19 s). `hand` puts in an upright
   * hand, at most that much of its weight times its height, as a measure only:
   * the least that holds it up says how far its blocks fall short. The defaults were fitted together on foxes
   * walking with no hand over rough land, turning and on the flat: a 6 kg fox
   * stands and takes 0.9 N s shoves sideways every 5 s; of 24 walking 30 s,
   * on flat ground 19 to 24 stay up from 0.2 to 0.7 m/s; turning 0.3 rad/s at
   * 0.3 m/s, 23; over land rising 12% with 3 cm bumps, 21 at 0.5 m/s and 22 at
   * 0.3; stopping and starting off again every 4 s, 24. With a trot of its own
   * (from 0.65 m/s, whole by 0.85, feet down 0.4 of its cycle), of 24 for 20 s:
   * 23 at 1 m/s, 22 at 1.5, 16 at 2; galloping (2.6), none; slowing from trot
   * back to walk, a few.
   * When its feet lift and land is still its rig's gait. Its gains go by its
   * size (the height its weight stands at), as fitted on that fox 0.30 m high: its joints as stiff again
   * as it is tall again (per kg), its servos at most 22 times its weight times
   * its height, and its rates (its righting, its swing's pull, its weight
   * drawn to its rig's) as sqrt(g / h). So a 450 kg horse 1.2 m high stands on
   * the defaults, and of 24 walking 1.1 m/s, 13 stay up 10 s; a 60 kg deer at
   * 0.9 m/s, all. With weight, it walks slower than its rig asks (its rig
   * follows it along its way each step, so its standing legs drive nothing
   * on): a fox 0.38 m/s of 0.5, a deer 0.71 of 0.9, a hexa 0.79 m high 0.16
   * of 0.5. `pace` (off unless asked; ~0.5) asks its rig for its shortfall,
   * summed at that much of it a second (at most as much again), and it strides
   * on, its gait still by what it is told: a hexa then walks 0.48 of 0.5 and a
   * deer 0.94 of 0.9, all of 8 standing; a horse asked 1.1 and a fox do not
   * take it (2 of 8 horses stand; of 24 foxes at 0.5 on the flat, 7).
   *
   * With no legs (`legs: []`, a snake: a chain of bones along it, its front
   * the most forward, rooted at its head, since each bone's body runs from it
   * toward one child and a root partway along leaves a gap), it lies on the
   * ground along its length, which holds it up, and its size for its gains is
   * its length. Its motor's Wave bends it
   * from side to side at each joint (`wave` radians each way, its front a third
   * as far), `waves` waves along it at once, running tailward as quickly as
   * its speed asks of a wave that slips back 0.4 of its speed; its Scales grip
   * each part of it on the ground across it, at most `scales` times that
   * part's weight, while it slides along it on its friction, so the bends drive
   * it on. Its head is held toward its rig's heading, so it turns as its rig
   * turns. A 1 kg snake 1.2 m long lies still stopped, and asked 0.3 m/s goes
   * 1.5 m in 8 s (0.18 m/s once under way), on its line and on the ground.
   *
   * Each step, for every creature in the world: `move(dt)`, then the world's
   * step (8 substeps), then `follow()`. Its bodies are on `layers` and touch
   * `mask` (2 and 1: not each other, nor other creatures'). Bones in `ride` (and
   * any with no flesh) have no body: they go with their parent's. Set the
   * world's `contactHertz` to 120 for feet as light as a fox's.
   * @param {World} world
   * @param {{parts: Array<FleshPart>, mass?: number, stiffness?: number, hold?: number,
   *          stepGain?: number, friction?: number, layers?: number, mask?: number,
   *          ride?: Array<string|number>, motor?: {legStiffness?: number, legDamping?: number, pad?: number,
   *          swingHz?: number, swingMost?: number, follow?: number, stance?: number, runStiffness?: number,
   *          runSwingMost?: number, righting?: number, stanceHip?: number, steadyHead?: number,
   *          hand?: number, getUp?: number, pace?: number, wave?: number, waves?: number, scales?: number}}} opts  defaults: mass 6 kg,
   *          stiffness 9.8, hold 240 Hz, stepGain 0.82, friction 1; motor (its blocks' options):
   *          legStiffness 40, legDamping 0.4, pad 2.82, swingHz 57, swingMost 3.26, follow 0.985, stance 0.141,
   *          runStiffness 8, runSwingMost 5.5, righting 0.54, stanceHip 0.42, steadyHead 0.6, hand 0, getUp 1, pace 0,
   *          wave 0.5, waves 1.5, scales 3
   * @returns {Creature}
   *
   * @example
   * const w = bro.dynamics.createWorld({ workers: 8 });
   * w.contactHertz = 120;
   * fox.makeBody(w, { parts, mass: 6, ride: ['ear+', 'ear-'] });
   * // each frame, at 120 Hz:
   * fox.move(1 / 120); w.step(1 / 120, 8); fox.follow();
   */
  makeBody(world, opts) {}

  /**
   * Step its rig by dt and set its body's servos, load and balance for the
   * world's coming step. Only with a body (makeBody); in place of `step`.
   * @param {number} dt
   * @returns {Creature}
   */
  move(dt) {}

  /**
   * After the world's step: its rig follows its body along where it heads, and
   * its skin (and `boneWorld`) is posed from where its bodies are.
   * @returns {Creature}
   */
  follow() {}

  /**
   * Its body, or null: each bone's body in the world (-1: it rides its
   * parent's), its mass, the upright hand (`hand`, a measure) last step and on
   * the mean (N m), how far its trunk is turned from where its rig has it
   * (world axis x radians), and the largest push it asked of the ground at one
   * foot last step (N; its weight is mass x 9.81); per leg its spring's force (N, 0
   * lifted) and how much longer than it wants it is (m, - when it gives), and
   * the moment its righting asked of its feet last step and on the mean (N m),
   * whether it is down, and what its feet were asked for last step against what
   * the ground gave them (force N and moment about its centre N m, world).
   * `stumbles`: how many times a swinging foot has struck the ground before
   * half its swing was done (of 8 foxes walking 20 s over rough land, 3).
   * `falls`, `getUps`: how many times it has gone down and got up;
   * `recovering`: 0 up, 1 down, 2 rolling onto its belly, 3 rising; `getUp`:
   * N m it rolled or held itself with last step.
   * `height`: m its weight stands over its feet at rest, the size its gains go by.
   * `pace`: m/s it goes along its heading (over 1 s; with `pace` asked), and
   * `paceAdded`: how much more than it is told its rig is asked.
   * @readonly @type {{bodies: Array<number>, mass: number, assist: number, assistMean: number, trunkError: Array<number>, pushMost: number,
   *   stumbles: number, falls: number, getUps: number, recovering: number, getUp: number,
   *   height: number, pace: number, paceAdded: number,
   *   legForce: Array<number>, legStretch: Array<number>, righting: number, rightingMean: number, fallen: boolean,
   *   askedForce: Array<number>, askedMoment: Array<number>, groundForce: Array<number>, groundMoment: Array<number>}|null}
   */
  body;

  /**
   * Take a pose by `weight`, eased there at its `ease` (or this one, 1/s).
   * Throws a RangeError for a pose it has not.
   * @param {string} name @param {number} [weight=1] @param {number} [ease]
   * @returns {Creature}
   *
   * @example
   *   deer.pose('graze', 1);   // its head down in the grass
   *   deer.pose('graze', 0);   // and up again, at the pose's own ease
   */
  pose(name, weight, ease) {}

  /** Set a pose's swing rate (Hz). @param {string} name @param {number} hz @returns {Creature} */
  poseRate(name, hz) {}

  /** @param {string} name @returns {number} its weight as it is now */
  poseWeight(name) {}

  /**
   * How far a leg (or every leg) is set on the ground (1) rather than taken by
   * the poses (0), eased over a quarter second unless `now`.
   * @param {number} weight @param {number} [leg] - every leg when omitted.
   * @param {boolean} [now=false]
   * @returns {Creature}
   *
   * @example
   *   heron.grounded(0, 1);   // it draws one foot up as it sleeps (a pose bends it)
   */
  grounded(weight, leg, now) {}

  /** Hold a foot this far (m) over where it would stand. @param {number} leg @param {number} m @returns {Creature} */
  footRaise(leg, m) {}

  /**
   * The feet lifted and set down since the last call: for hoof sounds, a
   * splash where a foot leaves the water.
   * @returns {Array<CreatureFootfall>}
   */
  footfalls() {}

  /**
   * A bone's world matrix (column-major, scaled) as last posed, or null.
   * @param {string|number} bone
   * @returns {Float32Array|null}
   */
  boneWorld(bone) {}

  /** Walk on this ground (null: y = 0). @param {Ground|null} ground @returns {Creature} */
  setGround(ground) {}

  /**
   * Tune one gait's `duty`, `lift`, `stride` (as `strideA`, `strideB`), `bob`
   * and `fold` by Adam on central differences. Each cost is a fresh rig with this
   * creature's definition and the trial gait, placed at the origin and walked at
   * `targetSpeed` on this creature's ground for 15 steps and then `simSteps` more of `dt`. The cost is the mean
   * over those steps of feet stretched past reach, hips slid, heels rolled
   * past 0.35 rad, steps forced out of turn, how far the body dips and the
   * gait's pitch, plus a term on `bob`. The search keeps inside fixed bounds
   * (duty 0.25–0.85, lift 0.02–0.35 m, strideA 0.15–2.5, strideB 0.02–1,
   * bob 0–0.18 m, fold 0.1–2). The best gait found replaces the creature's
   * own only when `apply` is true and it costs less than the gait as given
   * (`applied`); otherwise the creature is left as it was. `initialParams`
   * and `metricsBefore` are the gait as given.
   *
   * @param {{gaitIndex?: number, targetSpeed?: number, steps?: number, simSteps?: number, dt?: number, lr?: number, apply?: boolean}} [opts] - defaults gait 0, the gait's speed (at least 0.6), 30 steps, 45 simSteps, dt 1/30, lr 0.08, apply true
   * @returns {{gaitIndex: number, steps: number, applied: boolean, initialCost: number, finalCost: number, initialParams: GaitTuning, params: GaitTuning, metricsBefore: GaitMetrics, metricsAfter: GaitMetrics}}
   */
  optimizeGait(opts) {}
}

// ── Ground ───────────────────────────────────────────────────────────────────

/**
 * Where the ground is, for what walks on it: height grids laid by name where
 * the app's creatures go. A query takes the most recently laid grid that holds
 * the point, read bilinearly; past every grid, the nearest grid's edge.
 * Many creatures may share one.
 */
class Ground {

  constructor() {}

  /** @readonly @type {number} how many grids it has */
  patches;

  /**
   * Lay (or replace) the grid named `key`: `cols` x `rows` heights (row by
   * row along x) from (x0, z0), `cell` m apart.
   * @param {string} key @param {number} x0 @param {number} z0 @param {number} cell
   * @param {number} cols @param {number} rows @param {Float32Array|Array<number>} heights
   * @returns {Ground}
   *
   * @example
   *   const n = 129, cell = 0.5, h = new Float32Array(n * n);
   *   for (let j = 0; j < n; j++) for (let i = 0; i < n; i++) h[j * n + i] = landAt(x0 + i * cell, z0 + j * cell);
   *   ground.set('herd', x0, z0, cell, n, n, h);
   */
  set(key, x0, z0, cell, cols, rows, heights) {}

  /** @param {string} key @returns {boolean} whether there was one */
  remove(key) {}

  /** @returns {Ground} */
  clear() {}

  /** @param {number} x @param {number} z @returns {number|null} null with no grid at all */
  heightAt(x, z) {}
}

// ── Namespaces ───────────────────────────────────────────────────────────────

/**
 * A body from tapered parts run together where they meet, surfaced as one
 * mesh and skinned (four bones a vertex) to the parts' bones nearest each
 * vertex. `cell` is the surface's grain, `melt` how softly parts run together
 * and `share` how far from a bone's own flesh it still has a hold (m).
 * `parents` (each bone's parent, -1 for a root), when given, keeps a vertex to
 * the bone that holds it most and that bone's own line, its ancestors within
 * two links and its children: a limb never takes a hold across the gap to
 * another, so a left paw's skin is not carried off by the right paw. No part
 * is drawn thinner than 0.6 `cell` in radius (a coarser grid could not hold it
 * whole), so a coarse level of detail's legs are a little thicker, not broken
 * into beads. Throws a RangeError when the grid would be too fine for the
 * parts' extent. It needs no scene: a Worker has it too, a confined one
 * included (and of `bro.creature` nothing else).
 *
 * @param {Array<FleshPart>} parts
 * @param {{cell?: number, melt?: number, share?: number, parents?: number[]}} [opts] - defaults 0.0125, 0.011, 0.026, none.
 * @returns {FleshBody}
 */
bro.creature.flesh = function(parts, opts) {};

/**
 * Make a creature: a skinned mesh in the scene, and the rig that poses it.
 * Throws a TypeError naming what does not hold together (a leg whose bones do
 * not hang one from the next, a gait without a phase for every leg, ...).
 *
 * @param {CreatureOptions} opts
 * @returns {Creature}
 */
SceneGraph.prototype.createCreature = function(opts) {};
