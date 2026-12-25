/**
 * =============================================================================
 * bro.geo - triangles between edges, and meshes of good ones
 * =============================================================================
 *
 * `bro.geo.triangulate` fills outlines with triangles. Every edge given stays an
 * edge, or a line of them where points lie on it; between them the triangles are
 * Delaunay's. With `angle`, `area` or `size` points are added (Ruppert's
 * refinement) until every triangle meets them, which is what finite elements and
 * simulations need. `bro.geo.delaunay` (docs/geo-api.js) is for points alone.
 *
 * What to know of it:
 *  - It works on the plane, in the numbers as they are: a layer in degrees gets
 *    triangles that are good in degrees. Transform it first where that matters.
 *  - It decides by exact tests, so points on one line or one circle, on an edge or
 *    on top of each other are all allowed. Edges that cross are an error that names
 *    them; edges may meet at points, and points may lie on edges.
 *  - `angle` up to 20.7 degrees is always reached, but for corners of the outline
 *    that are sharper themselves; up to 28 nearly always is; 33 is the most that may
 *    be asked for. Look at `complete`: it is false when `most` points were not enough.
 *  - The given points keep their numbers; those added come after them. A point given
 *    twice is used once.
 *  - Triangles are counterclockwise where y points up.
 *  - It runs on the calling thread. Large meshes are work for a worker.
 *
 * @example
 *   // A plate with a round hole, for finite elements.
 *   const circle = Array.from({ length: 48 }, (_, i) => [5 + Math.cos(i * Math.PI / 24), 3 + Math.sin(i * Math.PI / 24)]);
 *   const plate = bro.geo.triangulate({ rings: [[[0, 0], [10, 0], [10, 6], [0, 6]], circle] },
 *       { angle: 28, size: (x, y) => 0.15 + 0.2 * Math.abs(Math.hypot(x - 5, y - 3) - 1) });
 *   console.log(plate.triangles.length / 3, 'triangles, smallest angle', plate.smallestAngle);
 *
 *   // Two materials with an edge between them.
 *   bro.geo.triangulate({
 *       points: [[0, 0], [2, 0], [2, 1], [0, 1], [1, 0], [1, 1]],
 *       edges: [[0, 4], [4, 1], [1, 2], [2, 5], [5, 3], [3, 0], [4, 5, 9]],
 *       regions: [{ at: [0.5, 0.5], marker: 1 }, { at: [1.5, 0.5], marker: 2, area: 0.01 }],
 *   }, { angle: 25 });
 */

/**
 * @typedef {Object} GeoMeshSource
 * @property {Array<Array<GeoPoint>>} [rings] - an outline and the holes in it, instead of points and edges; its region and its edges have marker 1
 * @property {(Array<GeoPoint>|Float64Array)} [points] - or x and y in turn
 * @property {(Array<Array<number>>|Uint32Array)} [edges] - each `[from, to]` or `[from, to, marker]`; or the numbers in turn, with `markers`
 * @property {Array<number>} [markers]
 * @property {Array<GeoPoint>} [holes] - a place in each part, closed in by edges, that is to stay empty
 * @property {Array<{at: GeoPoint, marker?: number, area?: number}>} [regions] - a place in each part that is to have a marker, or a largest area of its own
 */

/**
 * @typedef {Object} GeoMesh
 * @property {Float64Array} points - x and y in turn
 * @property {Uint32Array} triangles - three points each
 * @property {Int32Array} twins - for each side (3 t + k, from corner k to the next) the same side of the triangle beyond, or -1 at the border
 * @property {Int32Array} regions - each triangle's marker, or 0
 * @property {Uint32Array} edges - the given edges as they were divided, two points each
 * @property {Int32Array} markers - of those
 * @property {number} smallestAngle - degrees
 * @property {number} thin - triangles under `angle`
 * @property {boolean} complete - false when it stopped at `most` points
 * @property {function(number=): GeoLayer} layer - the triangles as polygons with `region`, in a coordinate system (the source's)
 */

/**
 * Triangles between edges. Without edges, and with `hull`, they fill the points'
 * convex hull; else only what the edges close in. A layer's areas, lines and points
 * are all taken, with the feature's number plus 1 as marker; its areas may touch, but
 * not cross (`bro.geo.repair`, `bro.geo.dissolve`).
 * @param {(GeoLayer|GeoMeshSource|Array<GeoPoint>|Float64Array)} source
 * @param {{angle?: number, area?: number, size?: (number|function(number, number): number), hull?: boolean, most?: number}} [options] -
 *   `angle`: the smallest, in degrees; `area`: the largest; `size`: the length of side wanted, everywhere or at x, y (no side is longer than 1.5 times it); `most`: points (1,000,000)
 * @returns {GeoMesh}
 */
bro.geo.triangulate = function(source, options) {};
