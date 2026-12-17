/**
 * =============================================================================
 * bro.chrono - Motion Over Time, Drawn to Be Judged
 * =============================================================================
 *
 * One image of a motion over time, plus the numbers behind it, for judging how
 * a motion reads (weight, rhythm, contacts) and finding where it breaks. It is
 * drawn from what the rig did (bone positions, foot contacts, the rig's own
 * read-outs), not from rendered pixels. How to read the image is in
 * docs/chrono.md; hand that page to whoever reads one.
 *
 * The image, top to bottom:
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
 * @property {Array<{t: number, segs: Array<Array<number>>}>} frames - a stick figure per sample: segments [x0, y0, x1, y1, far] (far 1: drawn faint).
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
 * The side view looks along the way it faces when the recorder is made; its
 * standing heights are read then too, so make it while the creature stands.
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
 * @param {Array<{name: string, foot: number, chain: Array<string>, far?: boolean}>} [opts.legs] - each leg: its `creature.feet` index, its bones root to foot (the last is the foot), far legs faint.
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
