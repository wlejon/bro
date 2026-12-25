/**
 * =============================================================================
 * bro.geo - networks: routes, travel times, tracks and rounds
 * =============================================================================
 *
 * Finds the quickest way over roads, times from many places to many, how far one
 * comes in some minutes, which roads a recorded track was on, and good rounds for
 * one vehicle or a fleet. Roads come from an OpenStreetMap file (.osm.pbf, .osm,
 * .osm.gz) or from any layer of lines. Layers are in docs/geo-api.js.
 *
 * Making a network prepares it (a contraction hierarchy, on all cores), which for
 * a country takes long; `save` keeps the result, and `openNetwork` has it back
 * without that. After it a route needs only a small part of the network.
 *
 * What to know of the results:
 *  - Turn restrictions at a junction are kept. Those by way of another road
 *    (a `via` way) are not.
 *  - Times are of free roads: speed limits, the class of a road and traffic lights,
 *    without traffic.
 *  - Places are put on the nearest road within `reach` metres, 1000 when not
 *    given. Roads with no way to the rest are passed over.
 *  - A saved network is for machines of the same byte order.
 *
 * GPX is read by `bro.geo.read`. Data from OpenStreetMap is to be credited to its
 * contributors on what is made of it.
 *
 * @example
 *   const roads = bro.geo.network('norway.osm.pbf', { by: 'car' });
 *   roads.save('norway.car.net');
 *   const way = roads.route([[10.75, 59.91], [5.32, 60.39]]);
 *   console.log(way.metres / 1000, 'km', way.seconds / 3600, 'h');
 *   for (const s of way.steps) console.log(s.direction, s.name, Math.round(s.metres));
 *
 *   const reach = roads.isochrones([10.75, 59.91], [10, 20, 30]);
 *   const [ride] = bro.geo.readAll('ride.gpx');
 *   const matched = roads.match(ride, { error: 10 });
 */

/**
 * @typedef {Object} GeoRoute
 * @property {number} seconds
 * @property {number} metres
 * @property {Float64Array} xy - the way as longitude and latitude in turn
 * @property {GeoLayer} layer - the same as one line, with `seconds` and `metres`
 * @property {Array<{seconds: number, metres: number}>} legs - between each two of the places
 * @property {Array<{name: string, direction: string, seconds: number, metres: number, turn: number, point: number, leg: number}>} steps -
 *   roads by name: `direction` is 'start', 'straight', 'slight left', 'left', 'sharp left', 'back' or the same to the right; `turn` its degrees, right positive; `point` the vertex of the way it begins at
 */

/** Roads to travel on, from `bro.geo.network`. */
class GeoNetwork {
  /** Pieces of road between junctions. @readonly @type {number} */
  roads;
  /** @readonly @type {number} */
  junctions;
  /** @readonly @type {number} */
  shortcuts;
  /** @readonly @type {GeoBox} */
  bounds;
  /** The quickest way past all of the places in order; null when there is none, or a place is too far from a road. @param {Array<GeoPoint>} places - two or more @param {{reach?: number}} [options] @returns {(GeoRoute|null)} */
  route(places, options) {}
  /** From each to each, a row for each of `from`; Infinity where there is no way. @param {(Array<GeoPoint>|GeoLayer)} from @param {(Array<GeoPoint>|GeoLayer|null)} [to] - `from` again when not given @param {{reach?: number}} [options] @returns {{seconds: Float64Array, metres: Float64Array, rows: number, columns: number}} */
  matrix(from, to, options) {}
  /** The nearest place on a road, or null. @param {GeoPoint} place @param {{reach?: number}} [options] @returns {({point: GeoPoint, distance: number, road: number, t: number}|null)} */
  snap(place, options) {}
  /** What is reached within each of some times, as areas with `minutes`; null when no road is near. @param {GeoPoint} place @param {(number|Array<number>)} minutes @param {{offRoad?: number, reach?: number}} [options] - `offRoad` is km/h beside the roads (4) @returns {(GeoLayer|null)} */
  isochrones(place, minutes, options) {}
  /** The roads that are reached, as lines with `from` and `to` seconds. @param {GeoPoint} place @param {number} minutes @param {{reach?: number}} [options] @returns {(GeoLayer|null)} */
  reached(place, minutes, options) {}
  /**
   * The roads a recorded track was on. Its parts between gaps are the features of
   * `layer`, with `metres`, `seconds`, and the `first` and `last` of its points;
   * for each point there is where it was (NaN for none), its distance from there
   * and the road's number (-1).
   * @param {(GeoLayer|Array<GeoPoint>)} track
   * @param {{error?: number, reach?: number}} [options] - `error`: how far a point is usually off, in metres (8)
   * @returns {{layer: GeoLayer, points: Float64Array, distances: Float64Array, roads: Int32Array}}
   */
  match(track, options) {}
  /** The roads as lines. @returns {GeoLayer} */
  layer() {}
  /** All of it, for `openNetwork`. @returns {Uint8Array} */
  bytes() {}
  /** @param {string} path */
  save(path) {}
}

/**
 * Makes a network of an OpenStreetMap file, or of a layer of lines that meet where
 * they share a vertex; their `name` column names them.
 * @param {(string|Uint8Array|ArrayBuffer|GeoLayer)} source
 * @param {{by?: ('car'|'bike'|'foot'), speeds?: Object<string, number>, top?: number, signals?: number, speed?: (number|string), oneway?: string}} [options] -
 *   of a file: `speeds` in km/h by `highway`, over the usual ones (0 closes them), `top` for a vehicle no faster than that, and seconds at `signals` (6; 0 on foot).
 *   Of a layer: `speed` in km/h or the column it is in (50), and the column that says `oneway` (true, 'yes', 1, or -1 for against the line)
 * @returns {GeoNetwork}
 */
bro.geo.network = function(source, options) {};

/** The network `save` or `bytes` kept. @param {(string|Uint8Array|ArrayBuffer)} source @returns {GeoNetwork} */
bro.geo.openNetwork = function(source) {};

// ---- rounds -----------------------------------------------------------------------------

/**
 * A short round past all places, from the first of them. Times are a `network`'s,
 * a square `matrix` (seconds, or what `GeoNetwork.matrix` gives), or straight
 * lines at a `speed`. The answer is good and not proven to be the best; the same
 * `seed` gives the same one.
 * @param {(Array<GeoPoint>|GeoLayer|null)} places - null with a `matrix`
 * @param {{network?: GeoNetwork, matrix?: (Object|Float64Array|Array<Array<number>>), speed?: number, end?: ('first'|'last'|'any'), steps?: number, seed?: number, reach?: number}} [options] -
 *   `end`: back at the first ('first'), at the last of the places, or wherever is best; `steps`: how long to search
 * @returns {{order: Array<number>, seconds: number}} `order` has the places' numbers, without the first again at the end
 */
bro.geo.tour = function(places, options) {};

/**
 * @typedef {Object} GeoJob
 * @property {GeoPoint} [at] - or the job is itself a place
 * @property {number} [load=0]
 * @property {number} [service=0] - minutes there
 * @property {Array<number>} [window] - minutes of the day between which it is to begin
 */

/**
 * @typedef {Object} GeoVehicle
 * @property {number} [capacity]
 * @property {GeoPoint} [start] - the `depot` when not given
 * @property {GeoPoint} [end] - its start when not given
 * @property {number} [from=0] - minutes of the day it may leave
 * @property {number} [to] - and by which it is back
 * @property {number} [most] - minutes on the way
 */

/**
 * Rounds for a fleet, past all jobs in little time. Jobs no vehicle can take are
 * in `left`.
 * @param {Array<(GeoJob|GeoPoint)>} jobs
 * @param {{depot?: GeoPoint, vehicles?: Array<GeoVehicle>, network?: GeoNetwork, matrix?: Object, speed?: number, open?: boolean, vehicleCost?: number, steps?: number, seed?: number, reach?: number}} options -
 *   times as for `tour`, where a `matrix` has the depots first and then the jobs; `open`: a round ends at its last job; `vehicleCost`: minutes that using one more vehicle must save
 * @returns {{rounds: Array<{vehicle: number, visits: Array<{job: number, arrives: number, waits: number, leaves: number}>, load: number, ends: number}>, left: Array<number>, minutes: number}}
 * @example
 *   const day = bro.geo.plan([{ at: [10.7, 59.9], load: 3, service: 5, window: [540, 720] }, [10.8, 59.95]], {
 *     depot: [10.75, 59.91], vehicles: [{ capacity: 10, from: 480 }, { capacity: 6, from: 480 }], network: roads,
 *   });
 */
bro.geo.plan = function(jobs, options) {};

// ---- OpenStreetMap and receivers -------------------------------------------------------------

/**
 * Things of an OpenStreetMap file as features, with `id` ('n1', 'w2', 'r3') and a
 * column for each tag. Multipolygons are put together from their ways.
 * @param {(string|Uint8Array|ArrayBuffer)} source - .osm.pbf, .osm or .osm.gz
 * @param {{where?: Object<string, (true|string|Array<string>)>, tags?: Array<string>, kinds?: Array<('points'|'lines'|'areas')>, bounds?: GeoBox}} [options] -
 *   `where`: things with any of these tags; `tags`: the ones to keep, all when not given
 * @returns {GeoLayer}
 * @example
 *   const parks = bro.geo.readOsm('oslo.osm.pbf', { where: { leisure: 'park', landuse: ['forest', 'grass'] }, tags: ['name'], kinds: ['areas'] });
 */
bro.geo.readOsm = function(source, options) {};

/** The fixes in a receiver's NMEA 0183 sentences, as points with `time`, `quality`, `satellites`, `hdop`, `altitude`, `speed` (m/s) and `course`. Sentences with a wrong checksum are left out. @param {(string|Uint8Array)} source - the text, or a path @returns {GeoLayer} */
bro.geo.readNmea = function(source) {};

/** Points in their order as one line, as for a GPX track. @param {GeoLayer} points @param {string} [name] @returns {GeoLayer} */
bro.geo.trackOf = function(points, name) {};
