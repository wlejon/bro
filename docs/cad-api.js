/**
 * =============================================================================
 * bro.cad - real parts: sketches, exact solids, checks, files and drawings
 * =============================================================================
 *
 * Designs parts to be made: outlines held by constraints, exact solids from them,
 * fillets, holes and threads, faces and edges picked by what they are, a part as
 * named steps over parameters, measures and checks, assemblies with joints, and the
 * files a workshop, a laser cutter or a 3D printer takes.
 *
 * Lengths are millimetres, angles degrees, densities kg/m3 and masses grams. z is
 * up: a printed or milled part stands on z = 0. Solids do not change; every call
 * gives a new one.
 *
 * How exact a solid is:
 *  - Its faces are planes, cylinders, cones, spheres, tori, threads' helices and
 *    NURBS, and its edges lines, circles, ellipses and curves on both of their
 *    faces. Measures, STEP and drawings come from these.
 *  - Which faces meet where is decided on a watertight mesh of facets (72 to a
 *    turn), so a boolean does not come apart where faces touch or coincide.
 *    Surfaces nearer than 0.000001 are taken as one.
 *  - Where a boolean's exact edges cannot be found (surfaces that graze each other,
 *    or a feature smaller than the facets' sag), the outcome is the watertight mesh:
 *    `exact` is false and `why` says where. Such a solid is measured, sliced and
 *    written as STL or 3MF, and refused by STEP, `shell`, `draft` and `offsetFaces`.
 *  - Lofts of three sections or more, sweeps along a spline, and a thread's faces in
 *    a STEP file are splines through points close together. So is a fillet or chamfer
 *    of an edge that is neither straight between planes and cylinders along it, nor
 *    round between faces about one axis: a ball rolled along it, place by place. So
 *    is a spline face that `shell` or `offsetFaces` moves. `tolerance` says how near
 *    such faces come to their neighbours.
 *
 * Solids are made with manifold, which comes with bromesh. In a build without it all
 * that makes, joins or slices a solid throws and says so; outlines and sketches work.
 *
 * What throws rather than give a wrong solid:
 *  - `fillet` and `chamfer` for a radius that runs off a face, for an edge that ends
 *    at a face which is not flat or does not cross it, and for balls at two corners
 *    that take more than the edge between them.
 *  - `fillet` at a corner of three filleted edges, unless they are of three flat
 *    faces and all proud or all hollow: those end in a ball.
 *  - `shell`, `offsetFaces` and `draft` when a face would vanish or appear, as a
 *    proud fillet does when its radius is no more than the wall within it: shell
 *    first and fillet then. Also when a spline face is bent more tightly than the
 *    distance, for a thread's faces, and for some solids with a rolled fillet: a
 *    cylinder with a branch filleted on to it is not hollowed, nor is a box with
 *    all its edges rounded: shell first and round after.
 *
 * What `bro.cad.read` does not bring back from a STEP file that `bro.cad` wrote:
 *  - A loft that was hollowed, closed or with an open end, comes back filled, as a
 *    mesh that is not `exact`, and `warnings` does not tell of it. Compare `volume`
 *    and look at `check()`.
 *  - A loft whose side was moved by `offsetFaces` is left out, and `warnings` says so.
 *  - A plate with a slot and all its edges filleted comes back in several lumps, with
 *    other faces and some without names; `check()` tells of it.
 *  - Colours: they are in the file, but `color` is undefined.
 *
 * @example
 *   // A bracket: a plate, a boss, a hole for an M6 screw at each corner, a bore.
 *   const plate = bro.cad.extrude(bro.cad.rect(80, 50, { radius: 6 }), 8, { name: 'plate' });
 *   const boss = bro.cad.cylinder(14, 30, { at: [0, 0, 4], name: 'boss' });
 *   let s = plate.add(boss);
 *   s = s.fillet({ between: ['boss:side', 'plate:top'] }, 4);
 *   s = s.hole({ on: 'plate:top', at: [[-32, -17], [32, -17], [32, 17], [-32, 17]], clears: 'M6', counterbore: { diameter: 11, depth: 3 }, name: 'mount' });
 *   s = s.hole({ on: 'boss:top', diameter: 12, name: 'bore' });
 *   console.log(s.check().ok, s.mass(2700).mass, 'g');
 *   bro.cad.write('bracket.step', s);
 *
 * @example
 *   // The same as steps over parameters: a change makes again only what it touches.
 *   const part = bro.cad.part('bracket', { w: 80, t: 8, hole: 6.6, d: (p) => p.w * 0.625 });
 *   part.step('plate', (p) => bro.cad.extrude(bro.cad.rect(p.w, p.d), p.t))
 *       .step('round', (p, s) => s.fillet('|z', 6))
 *       .step('mount', (p, s) => s.hole({ on: 'plate:top', diameter: p.hole }));
 *   part.set({ w: 100 });
 *   part.solid.face('plate:top').area;
 *
 * @example
 *   // A sketch: drawn roughly, then held.
 *   const k = bro.cad.sketch('xy'), [a, b, c, d] = k.rect(0, 0, 41, 19);
 *   k.fix(a.from);
 *   k.distance(a, 40);
 *   k.distance(b, 20);
 *   const r = k.solve();              // { ok: true, freedom: 0, free: [], ... }
 *   const block = bro.cad.extrude(k, 10);
 */

/**
 * @typedef {Array<number>} CadPoint - [x, y, z], or [x, y] in an outline's plane
 */

/**
 * @typedef {(string|CadPoint)} CadDirection - '+x', '-y', 'z' and so on, or [x, y, z]
 */

/**
 * 'xy', 'xz' (seen from the front), 'yz' (from the right), a flat face from
 * `CadSolid.face`, or an origin and a normal.
 * @typedef {(string|CadFace|{origin?: CadPoint, normal: CadDirection, x?: CadDirection})} CadPlane
 */

/**
 * @typedef {Object} CadFace
 * @property {number} id - its place in this solid; it means nothing in the next one
 * @property {string} type - 'plane', 'cylinder', 'cone', 'sphere', 'torus', 'helix' or 'spline'
 * @property {Array<string>} tags - what made it, as 'boss:side' or 'mount:side:counterbore'
 * @property {number} area
 * @property {CadPoint} center - the middle of its area, which may be off the face
 * @property {CadPoint} [middle] - of a flat face: the middle it has without the holes in it, which stays where it is as they are cut; what is put on the face is placed from here
 * @property {CadPoint} normal - the way out of the solid, for a round face at the point nearest its centre
 * @property {CadPoint} [axis] - of a face that turns about one
 * @property {CadPoint} [origin] - on the axis
 * @property {number} [radius] - a cone's at `origin`, a torus's to the middle of the tube
 * @property {number} [tube] - a torus's tube's radius
 * @property {number} [angle] - a cone's half angle
 * @property {number} [pitch] - a helix's
 * @property {boolean} [inward] - it faces its axis, as a hole's wall does
 */

/**
 * @typedef {Object} CadEdge
 * @property {number} id
 * @property {string} type - 'line', 'circle', 'ellipse', 'spline', 'curve' (where two faces meet in none of these) or 'polyline'
 * @property {number} length
 * @property {boolean} convex
 * @property {boolean} smooth - its faces go on into each other
 * @property {number} angle - between its faces' ways out, 90 for a box
 * @property {Array<number>} faces - the ids of the two faces
 * @property {boolean} closed - all of a circle or another ring
 * @property {CadPoint} start
 * @property {CadPoint} end
 * @property {CadPoint} mid
 * @property {CadPoint} direction - in the middle
 * @property {CadPoint} [center] - of a circle or an ellipse
 * @property {CadPoint} [axis]
 * @property {number} [radius]
 * @property {number} [radius2] - an ellipse's smaller one
 */

/**
 * Which faces: a tag ('boss', 'top', 'boss:side'), '>z' (the flat faces that look up,
 * furthest up) or '<x', a face, an id, a function of the face, an array of picks, or:
 * @typedef {Object} CadFacePick
 * @property {string} [tag]
 * @property {CadDirection} [normal] - flat faces that look this way
 * @property {CadDirection} [axis] - round faces along this
 * @property {string} [type]
 * @property {number} [radius]
 * @property {boolean} [inward]
 * @property {(face: CadFace) => boolean} [where]
 * @property {CadDirection} [max] - the furthest this way
 * @property {CadDirection} [min]
 * @property {CadPoint} [near] - the one whose centre is nearest
 * @property {boolean} [largest]
 * @property {boolean} [smallest]
 */

/**
 * Which edges, sharp ones unless `smooth`: a tag of either face, '|z' (straight ones
 * along z), '>z' (furthest up) or '<x', an edge, an id, a function, an array, or:
 * @typedef {Object} CadEdgePick
 * @property {(string|CadFacePick)} [of] - around these faces
 * @property {Array<(string|CadFacePick)>} [between] - two picks of faces
 * @property {CadDirection} [direction] - straight ones along this
 * @property {string} [type]
 * @property {number} [radius]
 * @property {boolean} [convex]
 * @property {boolean} [closed]
 * @property {boolean} [smooth] - with those that are not sharp
 * @property {(edge: CadEdge) => boolean} [where]
 * @property {CadDirection} [max] - the furthest this way, with all of the edge
 * @property {CadDirection} [min]
 * @property {CadPoint} [near]
 * @property {boolean} [largest] - the longest
 * @property {boolean} [smallest]
 */

/**
 * @typedef {Object} CadHoleOptions
 * @property {(string|CadFacePick|CadPlane)} [on] - the face; the highest that looks up unless given
 * @property {(CadPoint|Array<CadPoint>)} [at=[0, 0]] - [x, y] from the face's `middle`, along its `x` as `bro.cad.plane` gives it; several for several holes
 * @property {number} [diameter] - unless `thread` or `clears` says
 * @property {number} [depth] - of the full diameter; through all when left out
 * @property {number} [tip=118] - the drill's angle, below `depth`
 * @property {boolean} [flat] - no tip
 * @property {(boolean|{diameter: number, depth: number})} [counterbore] - true with `clears`: for a cap screw's head
 * @property {(boolean|{diameter: number, angle?: number})} [countersink] - true with `clears`: for a flat head
 * @property {string} [clears] - a clearance hole for this screw, 'M6'
 * @property {(string|{diameter: number, pitch: number})} [thread] - 'M6' (coarse) or 'M10x1'
 * @property {boolean} [real] - cut the thread; else it is only said (`threads`), as drawings and tapping want it
 * @property {number} [threadDepth]
 * @property {boolean} [left]
 * @property {string} [name]
 */

/** A solid. Made by `bro.cad`'s functions. */
class CadSolid {
  /** False: a watertight mesh, whose curved faces are facets. @readonly @type {boolean} */
  exact;
  /** Why it is not exact, or ''. @readonly @type {string} */
  why;
  /** How near its faces come to its corners. @readonly @type {number} */
  tolerance;
  /** @readonly @type {number} */
  volume;
  /** @readonly @type {number} */
  area;
  /** The centre of its volume. @readonly @type {CadPoint} */
  center;
  /** @readonly @type {{min: CadPoint, max: CadPoint, size: CadPoint}} */
  bounds;
  /** Threads that were said or cut. @readonly @type {Array<{name: string, origin: CadPoint, axis: CadPoint, major: number, minor: number, pitch: number, length: number, internal: boolean, left: boolean}>} */
  threads;

  /** All that are picked; every face without a pick. @param {(string|number|Function|CadFacePick|Array)} [pick] @returns {Array<CadFace>} */
  faces(pick) {}
  /** All that are picked; every sharp edge without a pick. @param {(string|number|Function|CadEdgePick|Array)} [pick] @returns {Array<CadEdge>} */
  edges(pick) {}
  /** The one that is picked. Throws when there is none or more than one. @param {(string|number|Function|CadFacePick)} pick @returns {CadFace} */
  face(pick) {}
  /** The one that is picked. Throws when there is none or more than one. @param {(string|number|Function|CadEdgePick)} pick @returns {CadEdge} */
  edge(pick) {}
  /** Names what has no name yet: a face tagged ':top' becomes 'name:top'. @param {string} name @returns {CadSolid} */
  tag(name) {}

  /** United with others. @param {...CadSolid} others @returns {CadSolid} */
  add(others) {}
  /** Without what others take. Throws when nothing is left. @param {...CadSolid} others @returns {CadSolid} */
  subtract(others) {}
  /** What is in all of them. Throws when nothing is. @param {...CadSolid} others @returns {CadSolid} */
  intersect(others) {}

  /** @param {(number|CadPoint)} x @param {number} [y] @param {number} [z] @returns {CadSolid} */
  move(x, y, z) {}
  /** @param {CadDirection} axis @param {number} degrees @param {CadPoint} [about=[0, 0, 0]] @returns {CadSolid} */
  rotate(axis, degrees, about) {}
  /** About the origin, alike in all directions. @param {number} factor @returns {CadSolid} */
  scale(factor) {}
  /** Across a plane, or 'x', 'y' or 'z' for the one through the origin square to it. @param {(string|CadPlane)} across @param {{keep?: boolean}} [options] - `keep`: with the original @returns {CadSolid} */
  mirror(across, options) {}
  /**
   * Copies `step` apart (and `count2` rows `step2` apart), united. With `cut` or `of`,
   * copies of that solid cut from this one or added to it.
   * @param {{count: number, step: CadPoint, count2?: number, step2?: CadPoint, cut?: CadSolid, of?: CadSolid}} options
   * @returns {CadSolid}
   */
  linearPattern(options) {}
  /** Copies round an axis, spread over `angle` (360). @param {{count: number, axis?: CadDirection, about?: CadPoint, angle?: number, cut?: CadSolid, of?: CadSolid}} options @returns {CadSolid} */
  circularPattern(options) {}

  /**
   * Rounds edges, with those that go on from them smoothly unless `chain` is false.
   * The new faces are tagged ':fillet'.
   * @param {(string|number|Function|CadEdgePick|Array)} pick
   * @param {number} radius
   * @param {{chain?: boolean}} [options]
   * @returns {CadSolid}
   */
  fillet(pick, radius, options) {}
  /** Cuts edges off flat, by one width or [on the left face, on the right one]. Tagged ':chamfer'. @param {(string|number|Function|CadEdgePick|Array)} pick @param {(number|Array<number>)} width @param {{chain?: boolean}} [options] @returns {CadSolid} */
  chamfer(pick, width, options) {}
  /**
   * Hollowed to walls of `thickness`, without the faces `open`. `faces`: pairs of a
   * pick and another thickness. `outward`: the walls outside the shape. The new faces
   * have the old one's tags with ':inside' after them.
   * @param {number} thickness
   * @param {{open?: (string|CadFacePick|Array), faces?: Array<Array>, outward?: boolean}} [options]
   * @returns {CadSolid}
   */
  shell(thickness, options) {}
  /** Faces moved out by a distance (in when negative), their neighbours following. @param {(string|number|Function|CadFacePick|Array)} pick @param {number} distance @returns {CadSolid} */
  offsetFaces(pick, distance) {}
  /** Flat faces, and cylinders along the pull, tilted to narrow along `pull` (the plane's normal), turning where they cross `plane`. @param {(string|number|Function|CadFacePick|Array)} pick @param {{angle: number, plane?: CadPlane, pull?: CadDirection}} options @returns {CadSolid} */
  draft(pick, options) {}
  /** @param {CadHoleOptions} options @returns {CadSolid} */
  hole(options) {}
  /**
   * A metric thread on a cylinder of its size (its major radius outside; what a tap
   * needs inside), from the end toward `from` for `length` (all of it). Said, or with
   * `real` cut. `openEnd`: the cut runs out past the far end, where nothing is.
   * @param {(string|number|Function|CadFacePick)} pick
   * @param {{size: (string|{diameter: number, pitch: number}), from?: CadDirection, length?: number, real?: boolean, left?: boolean, openStart?: boolean, openEnd?: boolean, name?: string}} options
   * @returns {CadSolid}
   */
  thread(pick, options) {}

  /** Before and behind a plane; null for a side with nothing. @param {CadPlane} plane @returns {Array<(CadSolid|null)>} */
  split(plane) {}
  /** What is behind a plane, the ids of its cut faces, and their outlines in the plane. @param {CadPlane} plane @returns {{solid: (CadSolid|null), faces: Array<number>, outlines: Array<CadOutline>}} */
  section(plane) {}
  /** A flat face's border, to extrude or to cut with a laser. @param {(string|number|Function|CadFacePick)} pick @returns {CadOutline} */
  outline(pick) {}
  /** The separate pieces. @returns {Array<CadSolid>} */
  lumps() {}

  /** Mass in grams; inertia in g mm2 about the centre. @param {number} [density=1000] - kg/m3: steel 7850, aluminium 2700, PLA 1240 @returns {{volume: number, area: number, center: CadPoint, mass: number, inertia: Array<Array<number>>}} */
  mass(density) {}
  /** The thinnest wall, measured straight in from `samples` points to a face that looks back; with `min`, the thinnest place between each two faces nearer than it. A place thinner than the points are apart may be missed. @param {{min?: number, samples?: number}} [options] @returns {{min: (number|null), at: (Object|null), thin: Array<{thickness: number, at: CadPoint, to: CadPoint, faces: Array<number>}>}} */
  thickness(options) {}
  /** The gap to another solid, 0 where they touch or share space, right to within `tolerance`. @param {CadSolid} other @param {{tolerance?: number}} [options] @returns {{distance: number, a: CadPoint, b: CadPoint, faces: Array<number>, tolerance: number}} */
  distance(other, options) {}
  /** What two solids share. @param {CadSolid} other @returns {{volume: number, center: (CadPoint|null), bounds: (Object|null)}} */
  interference(other) {}
  /** @param {CadPoint} point @returns {boolean} */
  contains(point) {}
  /** Whether the other is the same solid in the same place, but for the names of its faces: one that was given names, or moved away and back. Quick, for it measures nothing; one made in another way is not found the same. @param {CadSolid} other @returns {boolean} */
  sameAs(other) {}
  /** For a mould opened along `pull`: each face's angles to it, its draft, and the share that neither half lets go. `ok` with `min` degrees (1) and no undercut. @param {CadDirection} [pull='z'] @param {{min?: number}} [options] @returns {Array<{face: number, tags: Array<string>, min: number, max: number, draft: number, undercut: number, ok: boolean}>} */
  draftAngles(pull, options) {}
  /** Faces that hang over more than `angle` from upright, printed as it stands. For flat ones, the widest gap bridged between two supports and the furthest reach held at one side alone. `ok`: a bridge of `bridge` (10) or less. @param {{up?: CadDirection, angle?: number, bridge?: number}} [options] @returns {Array<{face: number, tags: Array<string>, area: number, angle: number, at: CadPoint, bridge: number, cantilever: number, ok: boolean}>} */
  overhangs(options) {}
  /** The share of each face that a milling cutter touches, coming from one side or several, its holder (a diameter) kept off by its length. Told on a grid of `cell`. @param {{diameter: number, from?: (CadDirection|Array<CadDirection>), length?: number, holder?: number, ball?: boolean, corner?: number, cell?: number}} options @returns {Array<{face: number, tags: Array<string>, reached: number, ok: boolean}>} */
  reach(options) {}
  /** Closed, exact and in one piece? @returns {{ok: boolean, closed: boolean, exact: boolean, lumps: number, problems: Array<string>}} */
  check() {}

  /** Triangles no further than `chord` from the faces, with normals; `faces` has each triangle's face. For `new Mesh` and `scene.createMesh`. @param {{chord?: number}} [options] @returns {{positions: Float32Array, normals: Float32Array, indices: Uint32Array, faces: Uint32Array}} */
  mesh(options) {}
  /** The sharp edges as thin bars, to draw over the faces. @param {{width?: number, chord?: number}} [options] @returns {{positions: Float32Array, normals: Float32Array, indices: Uint32Array}} */
  edgeMesh(options) {}
}

/** Closed rings of lines, arcs and splines in a plane; rings within rings are holes. */
class CadOutline {
  /** With the rings of others: a hole, or a second island. @param {...CadOutline} others @returns {CadOutline} */
  with(others) {}
  /** @param {number} x @param {number} y @returns {CadOutline} */
  move(x, y) {}
  /** @param {number} degrees @param {CadPoint} [about] @returns {CadOutline} */
  rotate(degrees, about) {}
  /** @param {number} factor @returns {CadOutline} */
  scale(factor) {}
  /** @param {string} axis - 'x' or 'y', the one that stays @returns {CadOutline} */
  mirror(axis) {}
  /** All its pieces named: an extrusion's sides are tagged ':side:name'. @param {string} name @returns {CadOutline} */
  named(name) {}
  /** The data of an SVG path, y down, arcs as arcs. @param {number} [chord=0.01] - for splines @returns {string} */
  svgPath(chord) {}
}

/** An outline drawn piece by piece, from `bro.cad.path`. */
class CadPath {
  /** @param {CadPoint} to @param {string} [name] @returns {CadPath} */
  line(to, name) {}
  /** By a distance. @param {CadPoint} step @param {string} [name] @returns {CadPath} */
  by(step, name) {}
  /** Counterclockwise unless `clockwise`. With a radius, the shorter way unless `large`. @param {CadPoint} to @param {{center?: CadPoint, radius?: number, through?: CadPoint, clockwise?: boolean, large?: boolean}} how @param {string} [name] @returns {CadPath} */
  arc(to, how, name) {}
  /** An arc that goes on smoothly from the last piece. @param {CadPoint} to @param {string} [name] @returns {CadPath} */
  tangent(to, name) {}
  /** @param {Array<CadPoint>} points @param {string} [name] @returns {CadPath} */
  spline(points, name) {}
  /** With a line back to the start where one is needed. @param {string} [name] @returns {CadOutline} */
  close(name) {}
}

/** A constraint of a sketch. Its `value` may be set, and the sketch solves again. @typedef {{name: string, on: Array, value: number, remove: () => void}} CadConstraint */

/** Points and curves held by constraints, from `bro.cad.sketch`. Usable wherever an outline is. */
class CadSketch {
  /** @param {(number|CadPoint)} x @param {number} [y] @param {{fixed?: boolean}} [options] @returns {Object} the point, with `x`, `y` and `at` */
  point(x, y, options) {}
  /** Ends are points or [x, y]. A curve has `construction`, which leaves it out of the outline. @param {Object} from @param {Object} to @param {string} [name] @returns {Object} the line, with `from`, `to` and `length` */
  line(from, to, name) {}
  /** @param {Object} center @param {number} radius @param {string} [name] @returns {Object} the circle, with `center` and `radius` */
  circle(center, radius, name) {}
  /** @param {Object} center @param {Object} from @param {Object} to @param {{clockwise?: boolean, name?: string}} [options] @returns {Object} the arc, with `center`, `from`, `to` and `radius` */
  arc(center, from, to, options) {}
  /** Through points, which constraints may move. @param {Array} points @param {string} [name] @returns {Object} */
  spline(points, name) {}
  /** Lines from point to point, closed unless `close` is false. @param {Array} points @param {{close?: boolean, names?: Array<string>}} [options] @returns {Array<Object>} */
  polyline(points, options) {}
  /** Four lines kept level and upright: front, right, back, left. @param {number} x @param {number} y @param {number} width @param {number} height @returns {Array<Object>} */
  rect(x, y, width, height) {}

  /** Two points in one place, or a point on a curve. @returns {CadConstraint} */
  coincident(a, b) {}
  /** A point on a line (which goes on past its ends), a circle or an arc. @returns {CadConstraint} */
  on(point, curve) {}
  /** A line, or two points. @returns {CadConstraint} */
  horizontal(a, b) {}
  /** A line, or two points. @returns {CadConstraint} */
  vertical(a, b) {}
  /** @returns {CadConstraint} */
  parallel(a, b) {}
  /** @returns {CadConstraint} */
  perpendicular(a, b) {}
  /** From the first line's way counterclockwise to the second's. @returns {CadConstraint} */
  angle(a, b, degrees) {}
  /** A line and a circle or arc, or two of those; at the end they share, where they do. @returns {CadConstraint} */
  tangent(a, b) {}
  /** Two lines' lengths, or two radii. @returns {CadConstraint} */
  equal(a, b) {}
  /** `distance(line, d)`: its length. `distance(a, b, d)`: two points, a point and a line, or two lines that are parallel. @returns {CadConstraint} */
  distance(a, b, d) {}
  /** From the first point to the second along x. @returns {CadConstraint} */
  distanceX(a, b, d) {}
  /** @returns {CadConstraint} */
  distanceY(a, b, d) {}
  /** @returns {CadConstraint} */
  radius(curve, r) {}
  /** @returns {CadConstraint} */
  diameter(curve, d) {}
  /** @returns {CadConstraint} */
  concentric(a, b) {}
  /** @returns {CadConstraint} */
  midpoint(point, line) {}
  /** Two points about a line or a point. @returns {CadConstraint} */
  symmetric(a, b, about) {}
  /** Keeps a point where it is. @returns {Object} the point */
  fix(point) {}

  /**
   * Moves what is drawn as little as it need until all holds. `freedom`: how many
   * numbers could still be chosen, and `free` what they move. `redundant`:
   * constraints that others say already. When not `ok` nothing moves, and `conflicts`
   * are constraints that cannot hold together from where the sketch was drawn, none
   * of which can be left out. Which side a distance or a tangent is on is as drawn.
   * @returns {{ok: boolean, freedom: number, free: Array, redundant: Array<{constraint: CadConstraint, with: Array<CadConstraint>}>, conflicts: Array<CadConstraint>, error: number}}
   */
  solve() {}
  /** What the curves enclose. Throws when they are open or in conflict. @returns {CadOutline} */
  outline() {}
}

/** A part as named steps over parameters, from `bro.cad.part`. */
class CadPart {
  /** The parameters' values; one given as a function is worked out from the others. @readonly @type {Object} */
  params;
  /** The part, made again from the first step that a change matters to. Throws with the step's name where one fails. @readonly @type {CadSolid} */
  solid;
  /** Each step, what it read, and whether it worked. @readonly @type {Array<{name: string, on: boolean, ok: boolean, error: (string|null), reads: Array<string>, exact: (boolean|null), volume: (number|null)}>} */
  steps;
  /** @param {Object} values @returns {CadPart} */
  set(values) {}
  /**
   * Adds a step. Faces it makes are tagged with its name, by which later steps find
   * them whatever the parameters are. It is to depend on nothing but its arguments.
   * @param {string} name
   * @param {(params: Object, solid: (CadSolid|null)) => CadSolid} make
   * @param {{before?: string, after?: string}} [options]
   * @returns {CadPart}
   */
  step(name, make, options) {}
  /** @param {string} name @param {(params: Object, solid: (CadSolid|null)) => CadSolid} make @returns {CadPart} */
  replace(name, make) {}
  /** @param {string} name @returns {CadPart} */
  remove(name) {}
  /** Leaves a step out, or with false takes it in again. @param {string} name @param {boolean} [off=true] @returns {CadPart} */
  suppress(name, off) {}
  /** To before another step, or to the end. @param {string} name @param {string} [before] @returns {CadPart} */
  move(name, before) {}
  /** The part as it is after a step. @param {string} name @returns {CadSolid} */
  after(name) {}
}

/**
 * @typedef {Object} CadDimensionOptions
 * @property {number} [offset] - from the part, in millimetres on the sheet; negative for the other side
 * @property {string} [along] - 'x', 'y' or 'aligned'
 * @property {(number|Array<number>|string)} [tolerance] - 0.1, [0.1, 0] (upper and lower) or 'H7'
 * @property {string} [text] - instead of the number, which '<>' stands for
 * @property {number} [count] - '4x' before it
 * @property {number} [angle=45] - a radius's or diameter's, on the sheet
 */

/** A view on a sheet. */
class CadView {
  /** Width and height on the sheet. @readonly @type {Array<number>} */
  size;
  /** Its middle on the sheet. @type {Array<number>} */
  at;
  /** Where a place of the solid is on the sheet. @param {CadPoint} point @returns {Array<number>} */
  place(point) {}
}

/** A sheet, from `bro.cad.drawing`. Its millimetres count from the top left, y down. */
class CadDrawing {
  /** @type {Array<number>} */
  size;
  /** The scale of views that give none, chosen to fit unless set. @type {(number|null)} */
  scale;
  /**
   * 'front', 'back', 'left', 'right', 'top', 'bottom', 'iso', or a name of your own
   * with `from` one of those or a `normal` toward the eye and `x`.
   * @param {string} name
   * @param {{at?: Array<number>, scale?: number, hidden?: boolean, smooth?: boolean, label?: string, from?: string, normal?: CadPoint, x?: CadPoint}} [options]
   * @returns {CadView}
   */
  view(name, options) {}
  /** Front, top, a side and a slanted view, laid out: { front, top, left, iso }, with `right` for `left` in third angle. @param {{hidden?: boolean, gap?: number, iso?: boolean, isoScale?: number}} [options] @returns {Object} */
  standard(options) {}
  /** Cut by a plane, seen against its normal, and hatched. `on`: a view to mark the cut on. @param {string} label - 'A' @param {{plane: CadPlane, offset?: number, at?: Array<number>, scale?: number, hidden?: boolean, hatch?: number, on?: CadView}} options @returns {CadView} */
  section(label, options) {}
  /** What is within a circle on another view, larger (some 2.5 times, unless `scale` is given), the circle marked there. `radius` is in millimetres of the part. @param {string} label - 'B' @param {{of: CadView, center: Object, radius: number, scale?: number, at?: Array<number>}} options - `center` as a place in `dimension` @returns {CadView} */
  detail(label, options) {}
  /** Between two places: [x, y, z], a pick of an edge (its centre or middle), or `{ edge, at: 'start' }`. @param {CadView} view @param {Object} a @param {Object} b @param {CadDimensionOptions} [options] @returns {number} what it says */
  dimension(view, a, b, options) {}
  /** Of a straight edge. @param {CadView} view @param {(string|CadEdgePick)} edge @param {CadDimensionOptions} [options] @returns {number} */
  length(view, edge, options) {}
  /** @param {CadView} view @param {(string|CadEdgePick)} edge @param {CadDimensionOptions} [options] @returns {number} */
  diameter(view, edge, options) {}
  /** @param {CadView} view @param {(string|CadEdgePick)} edge @param {CadDimensionOptions} [options] @returns {number} */
  radius(view, edge, options) {}
  /** @param {CadView} view @param {(string|CadEdgePick)} a @param {(string|CadEdgePick)} b @param {CadDimensionOptions} [options] @returns {number} */
  angle(view, a, b, options) {}
  /** Words with an arrow to a place of the solid. @param {CadView} view @param {Object} at @param {string} text @param {{to?: Array<number>}} [options] @returns {CadDrawing} */
  leader(view, at, text, options) {}
  /** A place that tolerances are measured from, named by a letter in a box; `to` is where the box goes on the sheet. @param {CadView} view @param {Object} at @param {string} label @param {{to?: Array<number>}} [options] @returns {CadDrawing} */
  datum(view, at, label, options) {}
  /**
   * A frame for a geometric tolerance (ISO 1101) with an arrow to a place of the solid.
   * It is drawn, and not measured on the solid.
   * @param {CadView} view
   * @param {Object} at
   * @param {string} sign - 'straightness', 'flatness', 'roundness', 'cylindricity', 'line profile', 'surface profile', 'parallelism', 'perpendicularity', 'angularity', 'position', 'concentricity', 'symmetry', 'runout' or 'total runout'
   * @param {number} value - how far it may be off
   * @param {{datums?: (string|Array<string>), diameter?: boolean, material?: string, to?: Array<number>}} [options] - `diameter`: a round zone; `material`: 'M' (most) or 'L' (least)
   * @returns {CadDrawing}
   */
  tolerance(view, at, sign, value, options) {}
  /** @param {string} text @param {Array<number>} [at] @returns {CadDrawing} */
  note(text, at) {}
  /** @returns {string} */
  svg() {}
  /** Printed by `bro.pdf`: bytes, or the path it was written to. @param {string} [path] @returns {(Uint8Array|string)} */
  pdf(path) {}
  /** As .svg or .pdf. @param {string} path @returns {string} */
  write(path) {}
}

/** Parts in a tree of joints, from `bro.cad.assembly`. */
class CadAssembly {
  /** @readonly @type {Array<string>} */
  parts;
  /** @readonly @type {Array<Object>} */
  joints;
  /** @param {string} name @param {(CadSolid|CadPart)} solid @param {{at?: CadPoint, rotate?: Array, color?: Array<number>, density?: number}} [options] - `rotate`: [axis, degrees], done before `at` @returns {CadAssembly} */
  add(name, solid, options) {}
  /**
   * `b` hangs on `a`. A hinge turns about `axis` through `origin` and a slider goes
   * along it, both where the parts were put; `min` and `max` in degrees or
   * millimetres from there.
   * @param {string} name
   * @param {{kind?: string, a: string, b: string, origin?: CadPoint, axis?: CadDirection, min?: number, max?: number}} options - `kind`: 'fixed', 'hinge', 'slider' or 'ball'
   * @returns {CadAssembly}
   */
  joint(name, options) {}
  /** Moves a hinge or a slider, within its range. @param {string} joint @param {number} value @returns {CadAssembly} */
  set(joint, value) {}
  /** A part where it is now. @param {string} name @returns {CadSolid} */
  solid(name) {}
  /** Every part where it is now. @returns {Array<{name: string, solid: CadSolid, color: (Array<number>|undefined)}>} */
  placed() {}
  /** Parts that share more than `volume` (0.001), or with `clearance` are nearer than it; `joined` when a joint holds the two. @param {{volume?: number, clearance?: number}} [options] @returns {Array<{a: string, b: string, volume: number, distance: number, center: CadPoint, joined: boolean}>} */
  clashes(options) {}
  /** `clashes` at places through a joint's range. @param {string} joint @param {{from?: number, to?: number, steps?: number, volume?: number, clearance?: number}} [options] @returns {{ok: boolean, at: Array<{value: number, clashes: Array}>}} */
  sweep(joint, options) {}
  /** In grams, by each part's density. @returns {{mass: number, center: CadPoint, parts: Array<{name: string, mass: number, volume: number, center: CadPoint}>}} */
  mass() {}
  /**
   * Bodies and joints in a `bro.dynamics` world, in metres and kilograms, y up unless
   * `up` is 'z'. A part's shape is its convex hull, or `boxes` in the part's own
   * coordinates. The solver makes no hull thinner than 5 mm: such a part is the box
   * about it. `bodies` and `joints` have more options by name.
   * @param {DynamicsWorld} world
   * @param {{fixed?: (string|Array<string>), up?: string, position?: CadPoint, friction?: number, scale?: number, boxes?: Object<string, Array<{center: CadPoint, size: CadPoint}>>, bodies?: Object, joints?: Object}} [options]
   * @returns {{bodies: Object<string, number>, joints: Object<string, number>}}
   */
  toDynamics(world, options) {}
  /** `bro.cad.show` for every part. @param {Scene} scene @param {Object} [options] @returns {Object} */
  show(scene, options) {}
}

/** A plane as an origin and three directions; y is across x, seen with the normal toward the eye. @param {CadPlane} plane @param {number} [offset] - along the normal @returns {{origin: CadPoint, x: CadPoint, y: CadPoint, normal: CadPoint}} */
bro.cad.plane = function(plane, offset) {};

/** @param {CadDirection} direction @returns {CadPoint} */
bro.cad.direction = function(direction) {};

/** A rectangle about `at`, or with `corner` from it; its sides are named front, right, back and left. @param {number} width @param {number} height @param {{at?: CadPoint, corner?: boolean, radius?: number}} [options] @returns {CadOutline} */
bro.cad.rect = function(width, height, options) {};

/** @param {number} radius @param {{at?: CadPoint}} [options] @returns {CadOutline} */
bro.cad.circle = function(radius, options) {};

/** @param {Array<CadPoint>} corners @returns {CadOutline} */
bro.cad.polygon = function(corners) {};

/** A regular polygon `across` its flats, or with `corners` across those. @param {number} sides @param {number} across @param {{at?: CadPoint, angle?: number, corners?: boolean}} [options] @returns {CadOutline} */
bro.cad.regular = function(sides, across, options) {};

/** Round at both ends, whose centres are `length` apart. @param {number} length @param {number} radius @param {{at?: CadPoint, angle?: number}} [options] @returns {CadOutline} */
bro.cad.slot = function(length, radius, options) {};

/** @param {CadPoint} start @returns {CadPath} */
bro.cad.path = function(start) {};

/** @param {CadPlane} [plane='xy'] @returns {CadSketch} */
bro.cad.sketch = function(plane) {};

/**
 * An outline (a sketch, or a list of corners) moved along its plane's normal. Tagged
 * ':top', ':bottom' and ':side', or ':side:name' for a piece with a name.
 * @param {(CadOutline|CadSketch|Array<CadPoint>)} outline
 * @param {number} depth
 * @param {{plane?: CadPlane, offset?: number, from?: number, to?: number, both?: boolean, draft?: number, name?: string}} [options] -
 *   `from` and `to` along the normal in place of the depth; `both`: half to each side; `draft`: narrowing by so many degrees
 * @returns {CadSolid}
 */
bro.cad.extrude = function(outline, depth, options) {};

/**
 * An outline turned about 'x' or 'y' of its plane, or a line through two points of
 * it. It may touch the axis and not cross it.
 * @param {(CadOutline|CadSketch|Array<CadPoint>)} outline
 * @param {{axis?: (string|Array<CadPoint>), angle?: number, from?: number, plane?: CadPlane, offset?: number, name?: string}} [options]
 * @returns {CadSolid}
 */
bro.cad.revolve = function(outline, options) {};

/**
 * An outline carried along points in space: straight, with mitred corners, or
 * rounded by `bend`; or with `spline` smoothly through them. The outline's plane is
 * square to the path at its start, its x along `x`.
 * @param {(CadOutline|CadSketch|Array<CadPoint>)} outline
 * @param {Array<CadPoint>} path
 * @param {{bend?: number, closed?: boolean, spline?: boolean, x?: CadDirection, name?: string}} [options]
 * @returns {CadSolid}
 */
bro.cad.sweep = function(outline, path, options) {};

/** Through outlines of one ring and as many pieces each, the first piece to the first; smooth through three or more unless `ruled`. @param {Array<{outline: CadOutline, plane?: CadPlane, offset?: number}>} sections @param {{ruled?: boolean, name?: string}} [options] @returns {CadSolid} */
bro.cad.loft = function(sections, options) {};

/**
 * A folded sheet, made at once and exact at any angle. A flat part is its outline on the
 * lower side of the sheet, whose plane's normal goes through the sheet. A bend is given laid
 * flat: x along it and y into it, from 0 to `length`, its plane where the sheet is at its
 * start; it turns toward the normal by `angle` degrees, or away from it with one below
 * nothing. A line named '|' and the bend's name is where a flat part and the bend go on
 * into each other, and both have it with the same ends. Outlines may have holes and be cut
 * into; the wall of a cut that runs askew through a bend is a spline through its places.
 * Tagged name:top, name:bottom, name:side, and for a bend name:side:inner and
 * name:side:outer. lib/sheetmetal in broworkshop works out all of this from flanges.
 * @param {number} thickness
 * @param {Array<{outline: CadOutline, plane: CadPlane, name?: string}>} flats
 * @param {Array<{outline: CadOutline, plane: CadPlane, radius: number, angle: number, length: number, name?: string}>} [bends] - `radius`: the inner one
 * @param {{name?: string}} [options]
 * @returns {CadSolid}
 *
 * @example
 *   // 40 mm of 2 mm sheet, bent up by 90 degrees round 2 mm at x = 20
 *   const line = (a, b, name = '') => ({ k: 0, a, b, name });
 *   const part = (w, h, first, last) => new bro.cad.CadOutline([[line([0, 0], [w, 0], first), line([w, 0], [w, h]), line([w, h], [0, h], last), line([0, h], [0, 0])]]);
 *   const s = bro.cad.foldSheet(2,
 *     [{ name: 'a', outline: part(30, 20, '', '|lip'), plane: { origin: [0, 0, 0], x: [0, -1, 0], normal: [0, 0, 1] } },
 *      { name: 'b', outline: part(30, 20, '|lip', ''), plane: { origin: [24, 0, 4], x: [0, -1, 0], normal: [-1, 0, 0] } }],
 *     [{ name: 'lip', outline: part(30, 4.2, '|lip', '|lip'), plane: { origin: [20, 0, 0], x: [0, -1, 0], normal: [0, 0, 1] }, radius: 2, angle: 90, length: 4.2 }]);
 */
bro.cad.foldSheet = function(thickness, flats, bends, options) {};

/** On z = 0 about `at`; with `centered` true about its middle, false from its corner. @param {number} width @param {number} depth @param {number} height @param {{at?: CadPoint, centered?: boolean, name?: string}} [options] @returns {CadSolid} */
bro.cad.box = function(width, depth, height, options) {};

/** From `at` along `axis`. @param {number} radius @param {number} height @param {{at?: CadPoint, axis?: CadDirection, centered?: boolean, name?: string}} [options] @returns {CadSolid} */
bro.cad.cylinder = function(radius, height, options) {};

/** @param {number} bottom - its radius @param {number} top - its radius, or 0 @param {number} height @param {{at?: CadPoint, axis?: CadDirection, name?: string}} [options] @returns {CadSolid} */
bro.cad.cone = function(bottom, top, height, options) {};

/** @param {number} radius @param {{at?: CadPoint, name?: string}} [options] @returns {CadSolid} */
bro.cad.sphere = function(radius, options) {};

/** @param {number} radius - to the middle of the tube @param {number} tube - its radius @param {{at?: CadPoint, axis?: CadDirection, name?: string}} [options] @returns {CadSolid} */
bro.cad.torus = function(radius, tube, options) {};

/** All in one, at once. @param {...CadSolid} solids @returns {CadSolid} */
bro.cad.union = function(solids) {};

/** @param {(string|Object)} name @param {Object} [params] - values, or functions of the others @returns {CadPart} */
bro.cad.part = function(name, params) {};

/** @param {string} [name] @returns {CadAssembly} */
bro.cad.assembly = function(name) {};

/**
 * @param {(CadSolid|CadPart)} solid
 * @param {{sheet?: (string|Array<number>), portrait?: boolean, scale?: number, projection?: string, title?: {name?: string, number?: string, material?: string, finish?: string, tolerance?: string, author?: string, date?: string, sheet?: string}, digits?: number, textHeight?: number, margin?: number}} [options] -
 *   `sheet`: 'A4' to 'A0', 'letter', 'tabloid' ('A3'); `projection`: 'first' or 'third'
 * @returns {CadDrawing}
 *
 * @example
 *   const d = bro.cad.drawing(s, { sheet: 'A3', title: { name: 'Bracket', material: 'EN AW-6061' } });
 *   const v = d.standard();
 *   d.dimension(v.front, [-40, 0, 0], [40, 0, 0], { offset: 12, tolerance: 0.1 });
 *   d.diameter(v.top, { of: 'bore', closed: true }, { tolerance: 'H7' });
 *   d.write('bracket.pdf');
 */
bro.cad.drawing = function(solid, options) {};

/** Faces and crisp edges as two mesh nodes. `scale` is the scene's units to a millimetre. @param {Scene} scene @param {(CadSolid|CadPart)} solid @param {{color?: Array<number>, metallic?: number, roughness?: number, edges?: boolean, edgeColor?: Array<number>, width?: number, chord?: number, position?: CadPoint, rotation?: Array<number>, scale?: number}} [options] @returns {{faces: SceneNode, edges: (SceneNode|null)}} */
bro.cad.show = function(scene, solid, options) {};

/** Solids as a file's contents: 'step', 'stl', '3mf' or 'obj'. In STEP an assembly, and what `read` gave, is a tree of parts with their places, a solid that is used twice written once (once in each colour). The names of parts and faces are written in STEP. A list may have `{ name, solid, color }`, `color` as [red, green, blue] from 0 to 1, which is written in STEP and 3MF. @param {(CadSolid|CadPart|CadAssembly|Array|Object<string, CadSolid>)} what @param {string} format @param {{chord?: number, schema?: string}} [options] - `chord`: how far the triangles may be off; `schema`: 'AP214' or 'AP242' @returns {(string|Uint8Array)} */
bro.cad.encode = function(what, format, options) {};

/** Outlines as 'dxf' or 'svg', in millimetres: one, a list, or by the name of their layer. @param {(CadOutline|Array<CadOutline>|Object<string, CadOutline>)} what @param {string} format @param {{chord?: number, margin?: number}} [options] @returns {string} */
bro.cad.encodeOutline = function(what, format, options) {};

/** Writes a file in the format its name ends in: solids as .step, .stl, .3mf or .obj, outlines as .dxf or .svg. An assembly's parts are written where they are now. @param {string} path @param {(CadSolid|CadPart|CadAssembly|CadOutline|Array|Object)} what @param {{format?: string, chord?: number, schema?: string}} [options] @returns {string} the path */
bro.cad.write = function(path, what, options) {};

/**
 * The solids of a STEP file (AP203, AP214, AP242), in millimetres. `parts` has each
 * where it stands in the assembly, one that is used twice in two places. `nodes` is
 * the assembly's tree: a parent comes before its children, or is -1; `place` is where
 * a node's x, y and z axes go in its parent and then its origin, twelve numbers; and
 * `solids` are as they were drawn, with their `colors` beside them. A colour is [red,
 * green, blue] from 0 to 1, or undefined where the file gives the whole solid none or
 * says it in more steps than are followed, as files that `encode` wrote do. A solid
 * with a surface that is not read is left out and told of in `warnings`. What else
 * does not come back is told at the top of this file.
 * @param {(string|Uint8Array|ArrayBuffer)} source - a path, or the contents
 * @returns {{parts: Array<{name: string, node: number, solid: CadSolid, color: (Array<number>|undefined)}>, nodes: Array<{name: string, parent: number, place: Array<number>, solids: Array<CadSolid>, colors: Array<(Array<number>|undefined)>}>, warnings: Array<string>}}
 */
bro.cad.read = function(source) {};

/**
 * The outlines of a DXF file saved as text, in millimetres: lines, arcs, circles,
 * ellipses, splines and polylines, with those of blocks where they are put. What
 * closes is in `layers`, by the layer's name; what does not is in `open`. Words,
 * dimensions and hatches are counted in `warnings`, as is a piece drawn twice, which
 * is taken once.
 * @param {(string|Uint8Array|ArrayBuffer)} source - a path, or the contents
 * @param {{gap?: number}} [options] - `gap`: ends no further apart than this (0.01) are one
 * @returns {{layers: Object<string, CadOutline>, open: Array<{layer: string, points: Array<CadPoint>}>, warnings: Array<string>}}
 */
bro.cad.readOutlines = function(source, options) {};

/**
 * @typedef {Object} CadSliceOptions
 * @property {number} [layer=0.2]
 * @property {number} [width=0.45] - of a bead
 * @property {number} [walls=3]
 * @property {number} [top=4] - solid layers
 * @property {number} [bottom=4]
 * @property {number} [infill=0.15] - 0 to 1
 * @property {string} [pattern='lines'] - 'lines' (crossing from layer to layer), 'grid', 'triangles', 'honeycomb', 'gyroid' or 'concentric'
 * @property {boolean} [supports=false] - under what hangs over more than `supportAngle`
 * @property {number} [supportAngle=50]
 * @property {number} [supportGap=0.4]
 * @property {number} [skirt=1] - lines round the first layer
 * @property {number} [brim=0] - how many mm the first layer goes on round the part, to hold it down; there is no skirt then
 * @property {number} [bridgeSpeed=25] - of what hangs in the air between two sides, whose beads go from one to the other
 * @property {number} [filament=1.75]
 * @property {number} [hot=210]
 * @property {number} [bed=60]
 * @property {number} [speed=50] - mm/s
 * @property {number} [wallSpeed=30]
 * @property {number} [firstSpeed=20]
 * @property {number} [travel=150]
 * @property {number} [retract=0.8]
 * @property {number} [retractSpeed=35]
 * @property {number} [fan=255] - from the second layer
 * @property {number} [bedX=220]
 * @property {number} [bedY=220]
 * @property {number} [height=250]
 * @property {number} [x] - where its middle goes; the bed's unless given
 * @property {number} [y]
 * @property {number} [density=1240] - for `grams`
 * @property {string} [path] - write the G-code here
 */

/**
 * G-code for a plain printer with one nozzle and relative extrusion (Marlin, Klipper,
 * RepRap), the solid as it stands. The time leaves out acceleration. The kinds of beads are
 * 'outer', 'inner', 'solid', 'infill', 'support', 'skirt', 'brim' and 'bridge'.
 * @param {(CadSolid|CadPart)} solid
 * @param {CadSliceOptions} [options]
 * @returns {{gcode: string, layers: number, seconds: number, filament: number, volume: number, grams: number, warnings: Array<string>, paths: (layer: number) => Array<{kind: string, points: Float64Array}>}}
 */
bro.cad.slice = function(solid, options) {};
