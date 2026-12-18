/**
 * =============================================================================
 * bro.chrono - Motion Over Time, Drawn to Be Judged
 * =============================================================================
 *
 * Images of a motion over time, drawn from what the rig did (bone positions,
 * foot contacts, the rig's own read-outs), not from rendered pixels.
 *
 * `see` draws one question per small image, sized for an agent's eye
 * (docs/acuity.md): a take's paths and footfall clock, or its back alone.
 * Prefer it when the reader is an agent.
 *
 * `strobe` is the one to see a motion by. It shows the body itself at true
 * scale with no numbers: where it travelled beside a person, a film strip of
 * evenly timed moments, when each foot is down, and the paths its head,
 * shoulders, hips and feet trace. Its labels say how to read it, so a reader
 * needs nothing else. Have a fresh reader describe it in plain words, and
 * compare that with what you meant the motion to be.
 *
 * `render` is the instrument: lanes of measured curves (cm, g, deg), each
 * scaled to fill its lane, so a 2 cm rise can look as large as an 8 cm one.
 * Use it to find where a fault comes from, not to judge how a motion looks or
 * to set targets. How to read it is in docs/chrono.md.
 *
 * The `render` image, top to bottom:
 * - a side view per take: stick figures spread along the ground as it goes,
 *   each tagged with its time; head / withers / hip trails with a dot every
 *   17 ms; each foot's path, with big dots while it is down; a 1 m bar.
 * - footfalls per take: a bar per leg while its foot is down, how far it slid,
 *   flights (every foot up) shaded.
 * - a lane per curve, takes overlaid on one axis; a curve with a `guide` (the
 *   body's vertical acceleration, guide -1 g) gets a second lane under it: how
 *   far it is from the guide while airborne.
 *
 * A trace is plain data, so anything that moves can be drawn: record a
 * Creature with `recorder`, or build runs yourself.
 *
 * `render` needs a document (a page, or bro-headless). The rest is plain math.
 *
 * @example
 *   // A gallop, recorded from a Creature stepped by hand (step: 'manual').
 *   const rec = bro.chrono.recorder(deer, {
 *     name: 'gallop',
 *     chains: [['pelvis', 'loin', 'chest', 'neck0', 'neck1', 'head']],
 *     legs: [
 *       { name: 'LF', foot: 0, chain: ['chest', 'leg0.0', 'leg0.1', 'leg0.2', 'leg0.3'] },
 *       { name: 'RF', foot: 1, chain: ['chest', 'leg1.0', 'leg1.1', 'leg1.2', 'leg1.3'], far: true },
 *       { name: 'LH', foot: 2, chain: ['pelvis', 'leg2.0', 'leg2.1', 'leg2.2', 'leg2.3'] },
 *       { name: 'RH', foot: 3, chain: ['pelvis', 'leg3.0', 'leg3.1', 'leg3.2', 'leg3.3'], far: true },
 *     ],
 *   });
 *   deer.going = 6;
 *   for (let k = 0; k < 240; k++) { deer.step(1 / 240); rec.sample(k / 240); }
 *   const out = bro.chrono.render({ title: 'deer gallop, 6 m/s', runs: [rec.run()] },
 *                                 { path: '/tmp/gallop.png' });
 *   console.log(out.text);   // airborne %, each stance and its slide, each curve's range
 *
 * @example
 *   // Two takes compared: the same curves overlaid, identical lanes say so.
 *   bro.chrono.render({ title: 'before / after', runs: [before, after] }, { path: 'pair.png' });
 */

// ── Types ────────────────────────────────────────────────────────────────────

/**
 * One take. Side view: x forward along the ground, y up, metres; t in seconds.
 * @typedef {Object} ChronoRun
 * @property {string} name
 * @property {number} [standHeight] - m, the withers' height standing (a dashed line).
 * @property {number} [standHip] - m, the hip's height standing.
 * @property {Array<string>} [spine] - the first chain's bones, hip first (the recorder writes it).
 * @property {Array<{t: number, segs: Array<Array<number>>, top?: {spine: Array<Array<number>>, feet: Array<Array<number>>}, back?: {spine: Array<Array<number>>, feet: Array<Array<number>>}}>} frames - a stick figure per sample: segments [x0, y0, x1, y1, far] (far 1: drawn faint); `top` (the recorder writes it) is the same moment seen from above, its first chain's bones and its feet as [along, across] (m: along the way it first faced, across it + to its left); `back` is the same moment from behind, as the side view follows it: [across, height] (m: across the way it faces then, + to its left, from its root).
 * @property {Object<string, Array<Array<number>>>} points - tracked points, [t, x, y] per sample; head, withers and hip have their own colours.
 * @property {Array<{name: string, track: Array<Array<number>>, stance: Array<Array<number>>}>} feet - each foot's [t, x, y] track and its stances [t0, t1] (first and last sample down). LF RF LM RM LH RH L R have their own colours.
 * @property {Object<string, ChronoCurve>} curves
 */

/**
 * @typedef {Object} ChronoCurve
 * @property {string} unit
 * @property {Array<Array<number>>} values - [t, v]; NaN leaves a gap.
 * @property {{value: number, label: string}} [guide] - a level it should sit on while airborne: drawn dashed in flights, with a lane of the offset from it.
 */

/**
 * @typedef {Object} ChronoTrace
 * @property {string} [title]
 * @property {Array<ChronoRun>} runs - one take, or several drawn on the same scales.
 */

/**
 * What `measure` finds in each run.
 * @typedef {Object} ChronoMeasure
 * @property {string} title
 * @property {Array<{name: string, duration: number, samples: number, flights: Array<Array<number>>, airborne: number, feet: Array<{name: string, down: number, stances: Array<{t0: number, t1: number, slide: number}>}>, footfallOrder: ?{order: string, from: number}, pace: ?{speed: number, stride: ?number, strideLength: ?number}, curves: Object<string, {unit: string, min: number, max: number, mean: number}>}>} runs
 *   `airborne` and a foot's `down` are shares of the run (0..1); a stance's
 *   `slide` is cm moved along the ground from touchdown to lift-off.
 *   `footfallOrder.order` is the order feet come down over one stride from the
 *   first touchdown in the window (at `from` s), "RH LH LF RF"; feet down
 *   within a sample of each other are joined, "LF+RH". `pace.speed` is m/s
 *   (the hip's way along the ground over the run), `pace.stride` the mean s
 *   between one foot's touchdowns, `pace.strideLength` m. Each
 *   curve with a guide adds "in the air: how far from falling freely (<guide> <unit>)".
 */

/**
 * @typedef {Object} ChronoRecorder
 * @property {function(number): ChronoRecorder} sample - record the creature as it is posed now, at time t (s).
 * @property {function(): ChronoRun} run - what it has recorded, with the body's vertical acceleration (g, guide -1; the trunk's middle, or the hip without withers) added.
 */

// ── Functions ────────────────────────────────────────────────────────────────

/**
 * Draw a trace. Writes a PNG when `opts.path` is given.
 *
 * @param {ChronoTrace} trace
 * @param {Object} [opts]
 * @param {string} [opts.path] - write the image here as a PNG.
 * @param {number} [opts.width=1600]
 * @param {boolean} [opts.ownSize=false] - draw each side view to its own size (animals of different sizes).
 * @param {number} [opts.dotDt=1/60] - s between the dots on trails and ticks.
 * @param {number} [opts.figureGap=0.75] - a new stick figure once the body has gone this many figure lengths.
 * @returns {{width: number, height: number, data: Uint8ClampedArray, measure: ChronoMeasure, text: string}}
 *   the RGBA pixels, what was measured, and the same as text.
 */
bro.chrono.render = function(trace, opts) {};

/**
 * Draw a trace as the body itself, at true scale, with no numbers. Writes a
 * PNG when `opts.path` is given. Needs a document (a page, or bro-headless).
 *
 * At the top, every take side by side at one scale, large: its body at its
 * highest in the stride (blue) and its lowest (red), so how much each rises
 * and falls compares across takes at a glance; beside each, how far a person
 * jogging rises and falls, at the same size, as a reference.
 *
 * Per take, top to bottom:
 * - as it travels: the body where it really was every 1/15 s, over the same
 *   half second for every take (or the whole take), at one scale for all,
 *   beside a person 1.75 m tall; its hips as dots above (spreading = speeding
 *   up); an arrow for how far a brisk walker gets in the same time.
 * - a film strip: evenly timed moments of one stride (or the whole take), the
 *   camera gliding along, the body drawn thick, front legs green and hind
 *   purple (far side pale), a mark under each planted foot, "all feet off the
 *   ground" when none is.
 * - when each foot is down, under the strip's moment numbers, with the spans
 *   where no foot is down shaded. Every take's bars are on one clock, framed
 *   to its length, so a shorter take or a quicker stride ends sooner.
 * - the paths of the head, shoulders, hips and feet, a dot every 1/60 s, over
 *   the body at its highest in the stride (blue) and its lowest (red), so how
 *   far apart the two are is how far it rises and falls; and the back alone,
 *   its tilt taken out, so only its bend shows.
 * - when every run has frames seen from above (`top`, as the recorder writes
 *   them): where its back went over the ground, every quarter second, at one
 *   scale for all takes, with prints where its feet stood, so a turn shows as
 *   the line of backs bending. Beside it, when the frames also hold `back`,
 *   the take from behind at one true scale for all takes: its hips,
 *   shoulders and head every 1/30 s stacked over its feet beside an upright
 *   line, so a lean tilts the stack and a sway spreads it side to side.
 *
 * Each run's first chain must be the spine, hip first with the head at its
 * end, followed by any tail, then one chain per foot in `run.feet` order
 * (feet named with F or H for front or hind, L or R for near or far side).
 * This is the order the menagerie's recorder uses. Each run needs
 * `points.hip` too.
 *
 * @param {ChronoTrace} trace
 * @param {Object} [opts]
 * @param {string} [opts.path] - write the image here as a PNG.
 * @param {boolean} [opts.whole=false] - draw the whole take (a start, a stop, a change of gait), the camera following its smoothed travel, not one stride at a steady glide.
 * @param {number} [opts.frames] - moments in the film strip; default 12, or 16 when `whole`.
 * @returns {{width: number, height: number, data: Uint8ClampedArray}} the RGBA pixels.
 * @throws {TypeError} without runs; {RangeError} for a run with no hip or no frames.
 */
bro.chrono.strobe = function(trace, opts) {};

/**
 * Draw one question about a motion as a small image for an agent's eye
 * (docs/acuity.md): 1400 px wide, at most 4,784 patches of 28 px so it
 * arrives unscaled, every take in the image at one uniform zoom (a vertical
 * is never stretched; many takes shrink the zoom to fit). Writes a PNG when
 * `opts.path` is given. Needs a document (a page, or bro-headless). Take
 * names are drawn as given: name takes so they do not tell a reader which
 * is which.
 *
 * Forms:
 * - `trace` (default), a band per take: the head, withers and hip as bold
 *   paths at true proportion, the hip dotted every 1/15 s (far apart =
 *   fast); the body's outline once at the start; on the ground line, dark
 *   where every foot is up, and under it a streak in a foot's colour where
 *   it slid more than 3 cm while down. Under that, a clock of its own (time
 *   across the width, not distance): a bar per foot while it is down, and an
 *   AIR row. Read for bounce, speed changes, footfall order, flights,
 *   slides and glitches.
 * - `back`, a row per take: the back alone (the spine from the hip up to the
 *   joint before the first bone named neck, head or skull) at 8 equal
 *   moments of one stride, side by side, enlarged, each turned so its
 *   hip-to-shoulder line lies level: what is left is the bend. Read for a
 *   supple back against a stiff one.
 *
 * Feet are coloured front red, hind green (far side lighter). Each run needs
 * `points.hip` and frames; `back` needs a spine of at least two bones
 * (`run.spine`, as the recorder writes it).
 *
 * @param {ChronoTrace} trace
 * @param {Object} [opts]
 * @param {'trace'|'back'} [opts.form='trace']
 * @param {string} [opts.path] - write the image here as a PNG.
 * @param {string} [opts.title] - default the trace's title.
 * @param {number} [opts.strides=2] - trace: strides shown, from the start of the take.
 * @param {boolean} [opts.whole=false] - trace: the whole take (a start, a stop).
 * @returns {{width: number, height: number, data: Uint8ClampedArray, patches: number}} the RGBA pixels and the patches they cost.
 * @throws {TypeError} without runs; {RangeError} for an unknown form, a run with no hip or frames, or (back) no back, or more takes than fit the budget.
 */
bro.chrono.see = function(trace, opts) {};

/**
 * What a trace's runs did: flights, stances and slides, each curve's range.
 * @param {ChronoTrace} trace
 * @returns {ChronoMeasure}
 */
bro.chrono.measure = function(trace) {};

/**
 * A measure as text, a line per fact.
 * @param {ChronoMeasure} measure
 * @returns {string}
 */
bro.chrono.describe = function(measure) {};

/**
 * Records a Creature (docs/creature-api.js) as it is posed, sample by sample.
 * The side view follows it, as a camera tracking alongside would: each sample
 * looks along the way it faces then, with its travel laid out as the distance
 * its root has gone over the ground, so a turn neither foreshortens it nor
 * slows it there (a straight run is the same either way). Each frame also
 * holds the moment seen from above (`top`), where turns show. Its standing
 * heights are read when the recorder is made, so make it while the creature
 * stands.
 * Records the heights above standing of the withers and hip, the head above
 * the withers, the body's pitch, the back's bend from standing (when it has
 * the spine's bones), and the rig's `bob` and `dipped`.
 *
 * @param {Creature} creature
 * @param {Object} [opts]
 * @param {string} [opts.name='take']
 * @param {{head?: string, withers?: string, hip?: string}} [opts.points] - bones; default head, chest, pelvis.
 * @param {?Array<string>} [opts.spine] - three bones, hip to middle to shoulders, whose bend at the middle is "back bend from standing, arched up" (deg); default pelvis, loin, chest, skipped when the creature lacks one; null for none.
 * @param {Array<Array<string>>} [opts.chains] - bone chains drawn in the figure (spine, tail).
 * @param {Array<{name: string, foot: number, chain: Array<string>, far?: boolean, toe?: Array<number>}>} [opts.legs] - each leg: its `creature.feet` index, its bones root to foot (the last is the foot), far legs faint; `toe`, where its toe is from its foot's bone as built (m): its slides are measured there, turning with the foot, not at the bone itself.
 * @returns {ChronoRecorder}
 * @throws {TypeError} without a Creature; {RangeError} for a bone it has not.
 */
bro.chrono.recorder = function(creature, opts) {};

/**
 * A point's vertical acceleration (g) by central differences of its height.
 * "body", when the run has no point of that name, is the trunk's middle,
 * halfway from hip to withers: what the legs push shows there, not at either
 * end of a turning trunk.
 * @param {ChronoRun} run
 * @param {string} [point] - default "body" when the run has hip and withers, else "hip".
 * @returns {Array<Array<number>>} [t, g]
 */
bro.chrono.accelerationOf = function(run, point) {};

/**
 * Add "<point> vertical acceleration" (g, guide -1 g) to a run's curves.
 * @param {ChronoRun} run
 * @param {string} [point] - as accelerationOf.
 * @returns {ChronoRun} the run
 */
bro.chrono.addAcceleration = function(run, point) {};

/**
 * A run's flights: the spans where no foot is down, [t0, t1].
 * @param {ChronoRun} run
 * @returns {Array<Array<number>>}
 */
bro.chrono.flightsOf = function(run) {};
