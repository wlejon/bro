/**
 * =============================================================================
 * bro.mesh.tetrahedra - a solid body as tetrahedra, for finite elements
 * =============================================================================
 *
 * A closed triangle surface in; tetrahedra that fill it and meet face to face out,
 * or an Error that says what is wrong and where. They are Delaunay's, refined until
 * size and shape are as asked, with slivers taken out afterwards.
 *
 * What to know of it:
 *  - The surface must be closed, all its triangles facing outward (or all inward),
 *    and must not cross or touch itself. An open edge, a triangle that is turned
 *    round and two that cross are each named in the error. Hollows are surfaces of
 *    their own inside, facing into the hollow.
 *  - Edges where the surface turns by more than `crease` are kept, and so are their
 *    corners: flat sides stay flat, a box stays a box. Between creases the surface is
 *    triangulated anew, so curved parts are met within about `error`, not exactly;
 *    the result says how far apart the two were found, and over twice `error` is an
 *    Error. `error` often asks for smaller triangles than `size` does: a sphere of
 *    radius R needs sides of about sqrt(8 R error).
 *  - Walls thinner than `size` get tetrahedra as small as the wall is thick.
 *  - Shape: `smallestDihedral` is the sharpest angle between two faces of one
 *    tetrahedron, `poor` counts those with one under 10 degrees. No bound is
 *    promised for it. Where the body itself has an edge that sharp, so do they.
 *  - It decides by exact tests, so points on one plane or sphere do no harm.
 *  - It runs on the calling thread. Large bodies are work for a worker.
 *
 * @example
 *   const body = bro.mesh.booleanDifference(bro.mesh.box(4, 1, 2), bro.mesh.cylinder(0.5, 2, 64));
 *   const solid = bro.mesh.tetrahedra(body, { size: 0.3, error: 0.01 });
 *   console.log(solid.tetrahedra.length / 4, 'tetrahedra', solid.volume, solid.smallestDihedral);
 *
 *   // Loads go on the surface: the new triangles that lie on given triangle 7.
 *   const loaded = [];
 *   solid.source.forEach((s, i) => { if (s === 7) loaded.push(solid.triangles.slice(3 * i, 3 * i + 3)); });
 */

/**
 * @typedef {Object} TetrahedraOptions
 * @property {number} [size] - longest side wanted, about; a twelfth of the body's longest side when left out, never more than all of it
 * @property {number} [error] - how far the new surface may be from the given one; 1/500 of that side when left out
 * @property {number} [crease=30] - degrees, 15 to 180
 * @property {number} [weld] - corners nearer to each other than this are one; a millionth of that side when left out
 * @property {number} [most=500000] - points; when more are needed it is an Error
 */

/**
 * @typedef {Object} Tetrahedra
 * @property {Float64Array} positions - x, y and z in turn
 * @property {Uint32Array} tetrahedra - four points each; `(b - a) x (c - a)` points towards `d`
 * @property {Uint32Array} triangles - the surface, three points each, counterclockwise from outside
 * @property {Uint32Array} source - for each of those, the given triangle nearest to its middle
 * @property {number} volume
 * @property {number} error - the farthest the two surfaces were found apart, at their corners and the middles of their triangles
 * @property {number} smallestDihedral - degrees
 * @property {number} largestDihedral - degrees
 * @property {number} poor - tetrahedra with an angle under 10 degrees between two faces
 */

/**
 * @param {(Mesh|{positions: (Float64Array|Float32Array|Array<number>), indices: (Uint32Array|Array<number>)})} surface - a Float64Array of positions is used in full precision
 * @param {TetrahedraOptions} [options]
 * @returns {Tetrahedra}
 */
bro.mesh.tetrahedra = function (surface, options) {};

/**
 * The same of a mesh.
 * @param {TetrahedraOptions} [options]
 * @returns {Tetrahedra}
 */
Mesh.prototype.tetrahedra = function (options) {};
