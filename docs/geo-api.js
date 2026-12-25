/**
 * =============================================================================
 * bro.geo - maps and places
 * =============================================================================
 *
 * Reads and writes map files, measures and combines shapes, changes coordinate
 * systems, and draws maps: through a projection as a Path2D or SVG, or as a map
 * view that is panned and zoomed. Features are held in native memory as a
 * GeoLayer: geometry and a column for each property.
 *
 * No map data comes with it. Only a URL given to `openTiles` is fetched; every
 * other source is a file or bytes. Paths follow the app's file access
 * (docs/apps.md).
 *
 * Places are `[longitude, latitude]` in degrees, boxes `[west, south, east,
 * north]`. For layers in longitude and latitude, distances and lengths are in
 * metres and areas in square metres, on the sphere; for a layer in any other
 * system they are in the units of its plane.
 *
 * Elevations and satellite pictures are in geo-raster-api.js, roads, routes and
 * OpenStreetMap in geo-net-api.js, and finished maps in geo-map-api.js.
 *
 * What to know of the results:
 *  - A projection draws edges as great circles. Clips, unions and the other
 *    overlays take them as straight in the layer's coordinates.
 *  - The vertices an overlay makes lie on a grid of 2^30 steps across its input.
 *  - NAD83, ETRS89 and GDA are taken as WGS84, which is true to a metre or two,
 *    unless `transform` is given a date.
 *
 * @example
 *   const land = bro.geo.read('countries.shp');          // in EPSG:4326
 *   const [i] = land.indices({ NAME: 'Norway' });
 *   console.log(land.area(i) / 1e6, 'km2');
 *
 *   // A map on a canvas.
 *   const p = bro.geo.projection('equalEarth', { box: [10, 10, 790, 440] });
 *   ctx.fillStyle = '#dce9f2';  ctx.fill(p.spherePath());
 *   ctx.strokeStyle = '#fff';   ctx.stroke(p.path(bro.geo.graticule()));
 *   ctx.fillStyle = '#8a9a7b';  ctx.fill(p.path(land));
 *   ctx.stroke(p.path(bro.geo.borders(land, 'inner')));  // each border once
 *
 *   // Which country is each city in, and how many people live in its cities?
 *   const cities = bro.geo.from([{ name: 'Oslo', lon: 10.75, lat: 59.91, people: 709000 }]);
 *   const named = bro.geo.join(cities, land, { prefix: 'country_' });
 *   const totals = bro.geo.tally(land, cities, { value: 'people' });
 */

/**
 * @typedef {Array<number>} GeoPoint - [longitude, latitude], or [x, y] on a plane; functions that take one also take `{lon, lat}` and `{x, y}`
 */

/**
 * @typedef {Array<number>} GeoBox - [x0, y0, x1, y1], the lower values first
 */

/**
 * @typedef {Object} GeoReadOptions
 * @property {(string|number)} [layer] - which layer of a file with several, by name or place
 * @property {string} [format] - of bytes that do not tell: 'wkb', 'mvt'
 * @property {(number|string)} [crs=4326] - the EPSG code to convert to, or 'keep'
 * @property {number} [from] - the EPSG code the data is in, over what the file says
 */

/**
 * @typedef {Object} GeoWriteOptions
 * @property {number} [digits] - after the decimal point; 7 for GeoJSON, else as many as it takes
 * @property {number} [grid=100000] - TopoJSON's steps across the map; 0 for exact coordinates
 * @property {string} [format] - for `save`, when the path's ending does not say
 */

/**
 * The arrays a layer is made of. Part `p` has the vertices from `parts[p]` up to
 * `parts[p + 1]`; feature `f` has the parts from `features[f]` up to
 * `features[f + 1]`. Rings do not repeat their first vertex.
 * @typedef {Object} GeoArrays
 * @property {Float64Array} xy - x and y in turn
 * @property {(Float64Array|null)} z
 * @property {Uint32Array} parts
 * @property {Uint8Array} kinds - 0 points, 1 line, 2 outline, 3 hole of the outline before it
 * @property {Uint32Array} features
 */

/** Features with their properties, from `bro.geo.read`, `from` and the calls that make layers. */
class GeoLayer {
  /** @type {string} */
  name;
  /** The number of features. @readonly @type {number} */
  length;
  /** The EPSG code; 0 for a plane of its own. @readonly @type {number} */
  crs;
  /** @readonly @type {number} */
  vertices;
  /** The memory held. @readonly @type {number} */
  byteLength;
  /** Null when there is no geometry. @readonly @type {(GeoBox|null)} */
  bounds;
  /** `type` is 'number', 'string', 'boolean', 'json' or 'null'. @readonly @type {Array<{name: string, type: string}>} */
  columns;
  /** GeoJSON's name for a feature's geometry, or null without one. A Multi geometry of one part has the single name. @param {number} i @returns {(string|null)} */
  type(i) {}
  /** @param {number} i @returns {Object} */
  properties(i) {}
  /** A feature's geometry as GeoJSON. @param {number} i @returns {(Object|null)} */
  geometry(i) {}
  /** The whole feature as GeoJSON. @param {number} i @returns {Object} */
  feature(i) {}
  /** One property; undefined when there is no such column. @param {number} i @param {string} column @returns {*} */
  get(i, column) {}
  /** Sets one property, with a new column when there is none. @param {number} i @param {string} column @param {*} value @returns {GeoLayer} */
  set(i, column, value) {}
  /** A column's values: numbers as a Float64Array with NaN for none, others as an array with null. @param {string} name @returns {(Float64Array|Array|undefined)} */
  column(name) {}
  /** @param {string} name @param {(Array|TypedArray)} values - one for each feature @returns {GeoLayer} */
  setColumn(name, values) {}
  /** Copies of the arrays the geometry is in. @returns {GeoArrays} */
  arrays() {}
  /** The features of these numbers, in this order. @param {(Array<number>|Uint32Array)} indices @returns {GeoLayer} */
  take(indices) {}
  /**
   * The features that match.
   * @param {(Object|((properties: Object, i: number) => boolean))} where - a function, or for each column a value, an array of values or a function of the value
   * @returns {GeoLayer}
   */
  filter(where) {}
  /** The numbers of the features that match. @param {(Object|((properties: Object, i: number) => boolean))} [where] - as for `filter` @returns {Array<number>} */
  indices(where) {}
  /** Of a feature, or a Float64Array of every feature's. @param {number} [i] @returns {(number|Float64Array)} */
  area(i) {}
  /** Of lines, or of polygons' borders. @param {number} [i] @returns {(number|Float64Array)} */
  lineLength(i) {}
  /** Null without geometry; for every feature, x and y in turn. @param {number} [i] @returns {(GeoPoint|Float64Array|null)} */
  centroid(i) {}
  /** The point well inside a polygon where its label goes. @param {number} [i] @returns {(GeoPoint|Float64Array|null)} */
  labelPoint(i) {}
  /** @param {number} [i] @returns {(GeoBox|Float64Array|null)} */
  featureBounds(i) {}
  /** @param {number} i @param {number} [digits] @returns {string} */
  wkt(i, digits) {}
  /** @param {number} i @returns {Uint8Array} */
  wkb(i) {}
  /** A GeoJSON FeatureCollection, in longitude and latitude. @param {GeoWriteOptions} [options] @returns {Object} */
  toGeoJSON(options) {}
  /**
   * The properties as a bro.table, with `lon` and `lat` of the label point, a
   * `wkt` column, or neither.
   * @param {{geometry?: ('point'|'wkt'|false), digits?: number}} [options]
   * @returns {Table}
   */
  toTable(options) {}
}

/**
 * Reads a layer from a file, from bytes, or from text that is JSON or XML:
 * GeoJSON (also one object a line), TopoJSON, shapefiles (with the .dbf, .prj
 * and .cpg beside them, or all in a .zip), KML and KMZ, GPX, FlatGeobuf, WKT,
 * WKB and Mapbox vector tiles; any of them gzipped. Anything else goes to
 * `from`.
 * @param {(string|Uint8Array|ArrayBuffer|Object)} source
 * @param {GeoReadOptions} [options]
 * @returns {GeoLayer}
 */
bro.geo.read = function(source, options) {};

/** Every layer of a file: TopoJSON's objects, GPX's waypoints, routes and tracks, a zip's shapefiles. @param {(string|Uint8Array|ArrayBuffer)} source @param {GeoReadOptions} [options] @returns {Array<GeoLayer>} */
bro.geo.readAll = function(source, options) {};

/**
 * A layer from GeoJSON (or an array of features or geometries), WKT text, an
 * array of places, a flat array of numbers, or rows or columns with a longitude
 * and latitude or WKT. Longitude and latitude are found by their usual names.
 * @param {(Object|string|Array|TypedArray)} data
 * @param {{lon?: string, lat?: string, wkt?: string, crs?: number}} [options] - `lon`, `lat` and `wkt` name columns; `crs` is the code rows' and places' numbers are in
 * @returns {GeoLayer}
 */
bro.geo.from = function(data, options) {};

/** A layer from a bro.table, as `from` of its columns. @param {Table} table @param {{lon?: string, lat?: string, wkt?: string, crs?: number}} [options] @returns {GeoLayer} */
bro.geo.fromTable = function(table, options) {};

/** A layer from arrays such as `GeoLayer.arrays` gives. @param {{xy: Float64Array, parts: Uint32Array, kinds: Uint8Array, features: Uint32Array, z?: Float64Array, crs?: number}} arrays @returns {GeoLayer} */
bro.geo.fromArrays = function(arrays) {};

/**
 * A layer as text ('geojson', 'topojson', 'kml', 'gpx', 'wkt') or bytes ('fgb',
 * 'wkb', 'kmz'), or for 'shp' an object of the shapefile's files. The formats
 * that are always in longitude and latitude are converted to it. Only TopoJSON
 * takes several layers.
 * @param {(GeoLayer|Array<GeoLayer>)} layers
 * @param {string} format
 * @param {GeoWriteOptions} [options]
 * @returns {(string|Uint8Array|{shp: Uint8Array, shx: Uint8Array, dbf: Uint8Array, prj: string, cpg: string})}
 */
bro.geo.write = function(layers, format, options) {};

/** Writes a file in the format of its ending: .geojson, .json, .topojson, .kml, .kmz, .gpx, .fgb, .wkt, .wkb, or .shp with the files beside it. A shapefile holds one kind of geometry, the first feature's. @param {(GeoLayer|Array<GeoLayer>)} layers @param {string} path @param {GeoWriteOptions} [options] */
bro.geo.save = function(layers, path, options) {};

/** One layer of all the layers' features. @param {Array<GeoLayer>} layers - in one coordinate system @returns {GeoLayer} */
bro.geo.merge = function(layers) {};

// ---- measuring ---------------------------------------------------------------

/** Metres between two places, on the sphere or along the WGS84 ellipsoid. @param {GeoPoint} a @param {GeoPoint} b @param {{ellipsoid?: boolean}} [options] @returns {number} */
bro.geo.distance = function(a, b, options) {};

/** The direction from `a` to `b` at its start, in degrees clockwise from north. @param {GeoPoint} a @param {GeoPoint} b @returns {number} */
bro.geo.bearing = function(a, b) {};

/** @param {GeoPoint} from @param {number} bearing - degrees @param {number} metres @returns {GeoPoint} */
bro.geo.destination = function(from, bearing, metres) {};

/** The place `t` (0 to 1) of the way along the great circle. @param {GeoPoint} a @param {GeoPoint} b @param {number} t @returns {GeoPoint} */
bro.geo.between = function(a, b, t) {};

// ---- coordinate systems --------------------------------------------------------

/**
 * A layer or a place in another coordinate system, by EPSG code. With a date the
 * drift between NAD83, ETRS89, GDA and WGS84 is counted (docs/geo-map-api.js).
 * @param {(GeoLayer|GeoPoint)} what
 * @param {number} to
 * @param {(number|{date: (Date|number), source?: number})} [source=4326] - the system a place is in, or options
 * @param {{date?: (Date|number)}} [options] - after `source`; a number is a year such as 2026.5
 * @returns {(GeoLayer|GeoPoint|null)} null for a place the system does not have
 */
bro.geo.transform = function(what, to, source, options) {};

/** The same coordinates, said to be in another system. @param {GeoLayer} layer @param {number} code @returns {GeoLayer} */
bro.geo.withCrs = function(layer, code) {};

/** The systems there are: longitude and latitude, Web Mercator, UTM, and national and polar grids. @returns {Array<{code: number, name: string}>} */
bro.geo.crsList = function() {};

// ---- shapes from shapes ----------------------------------------------------------

/** Fewer vertices. Borders that features share stay shared, without gaps. @param {GeoLayer} layer @param {{tolerance?: number, keep?: number}} options - the size of detail to lose, or the share of vertices to keep (0 to 1) @returns {GeoLayer} */
bro.geo.simplify = function(layer, options) {};

/** Polygons' borders as lines, each once, with the features beside it as `a` and `b`. Borders are shared where their vertices are equal. @param {GeoLayer} layer @param {('all'|'inner'|'outer')} [which='all'] - inner: between two features @returns {GeoLayer} */
bro.geo.borders = function(layer, which) {};

/** What of a layer (points, lines or polygons) is within a box or a layer's polygons. @param {GeoLayer} layer @param {(GeoBox|GeoLayer)} mask @returns {GeoLayer} */
bro.geo.clip = function(layer, mask) {};

/** What of a layer is outside another's polygons. @param {GeoLayer} layer @param {GeoLayer} mask @returns {GeoLayer} */
bro.geo.subtract = function(layer, mask) {};

/** A feature for each overlap of one of `a` with one of `b`, with the properties of both. @param {GeoLayer} a @param {GeoLayer} b @param {{prefix?: string}} [options] - before the names of `b`'s properties @returns {GeoLayer} */
bro.geo.intersect = function(a, b, options) {};

/** Polygons joined into one feature, or one for each value of a property, with `count`. @param {(GeoLayer|Array<GeoLayer>)} layers @param {string} [by] - the property @returns {GeoLayer} */
bro.geo.union = function(layers, by) {};

/** Polygons without crossings, overlaps or spikes. @param {GeoLayer} layer @returns {GeoLayer} */
bro.geo.repair = function(layer) {};

/** All within a distance of each feature; a negative one shrinks polygons. @param {(GeoLayer|Object|string|Array)} layer - or what `from` takes @param {number} distance @param {{steps?: number}} [options] - in a quarter circle, 16 @returns {GeoLayer} */
bro.geo.buffer = function(layer, distance, options) {};

// ---- finding ---------------------------------------------------------------------

/** The polygons a point is in, by number. @param {GeoLayer} layer @param {GeoPoint} point @returns {Uint32Array} */
bro.geo.at = function(layer, point) {};

/** The features whose bounds meet a box. @param {GeoLayer} layer @param {GeoBox} box @returns {Uint32Array} */
bro.geo.search = function(layer, box) {};

/** The nearest features, the nearest first; `point` is where on it. @param {GeoLayer} layer @param {GeoPoint} point @param {{count?: number, within?: number}} [options] - 1, at any distance @returns {Array<{index: number, distance: number, point: GeoPoint}>} */
bro.geo.nearest = function(layer, point, options) {};

/**
 * The layer with the properties of the place each feature is in. Lines and
 * polygons are where their middle is. With `within`, a feature in none takes the
 * nearest so near, and has its `distance`.
 * @param {GeoLayer} layer
 * @param {GeoLayer} places
 * @param {{prefix?: string, within?: number}} [options] - `prefix` goes before the names of the places' properties
 * @returns {GeoLayer}
 */
bro.geo.join = function(layer, places, options) {};

/** The areas with the `count` of the things in each, and with `value` a property's `sum`, `mean`, `min` and `max`. @param {GeoLayer} areas @param {GeoLayer} things @param {{value?: string}} [options] @returns {GeoLayer} */
bro.geo.tally = function(areas, things, options) {};

// ---- from points and grids ---------------------------------------------------------

/** Triangles between points on the plane: three point numbers each, and for each edge its other half, -1 at the outside. @param {(GeoLayer|Array<GeoPoint>|Float64Array)} points @returns {{triangles: Uint32Array, halfedges: Int32Array}} */
bro.geo.delaunay = function(points) {};

/** For each point, what is nearer to it than to any other. @param {(GeoLayer|Object|Array)} points - or what `from` takes @param {GeoBox} [box] - the points' own and a tenth more @returns {GeoLayer} */
bro.geo.voronoi = function(points, box) {};

/** Points counted in hexagons or squares of equal area, those with any: `count`, and with `value` a property's `sum` and `mean`. @param {(GeoLayer|Object|Array)} points - or what `from` takes @param {{size: number, shape?: ('hex'|'square'), value?: string}} options - `size` is across a bin's sides @returns {GeoLayer} */
bro.geo.bins = function(points, options) {};

/**
 * Lines of equal value through a grid of numbers, with `value`, or the bands
 * between them, with `from` and `to`. The grid's first row is at the top, and its
 * outermost values lie on the bounds; NaN is where there is none.
 * @param {(GeoRaster|{values: (Array<number>|Float32Array|Float64Array), width: number, height: number, bounds?: GeoBox})} grid
 * @param {{levels?: (number|Array<number>), bands?: boolean, crs?: number, band?: number}} [options] - `levels` are rising values, or about how many round ones (10); `band` is of a raster
 * @returns {GeoLayer}
 */
bro.geo.contours = function(grid, options) {};

// ---- drawing -----------------------------------------------------------------------

/**
 * @typedef {Object} GeoProjectionOptions
 * @property {GeoPoint} [center] - the place in the middle
 * @property {Array<number>} [rotate] - the globe turned by [longitude, latitude, roll] degrees, instead of by `center`
 * @property {number} [roll] - about the centre, for the projections of one side of the globe
 * @property {Array<number>} [parallels] - of the conic projections; from `center` or `fit` when not given
 * @property {number} [zone] - for 'utm'; from `center` when not given
 * @property {number} [scale] - pixels to the globe's radius
 * @property {GeoPoint} [translate] - the pixel the centre is at
 * @property {number} [horizon] - cut away what is further than this many degrees from the centre
 * @property {(GeoLayer|Array<GeoLayer>)} [fit] - with `box`, what is to fill it; the whole globe when not given
 * @property {GeoBox} [box] - in pixels
 * @property {GeoBox} [view] - the pixels in sight: what is well outside is not drawn
 */

/** A map projection placed on a canvas, from `bro.geo.projection`. */
class GeoProjection {
  /** @type {number} */
  scale;
  /** @type {GeoPoint} */
  translate;
  /** Set to a box of pixels. @type {(GeoBox|null)} */
  view;
  /** The pixel of a place; null beyond the horizon. @param {GeoPoint} place @returns {(Array<number>|null)} */
  project(place) {}
  /** The place at a pixel; null off the map. @param {Array<number>} pixel @returns {(GeoPoint|null)} */
  invert(pixel) {}
  /** Scales and moves the map so that layers, or the globe, fill a box. @param {GeoBox} box - in pixels @param {(GeoLayer|Array<GeoLayer>)} [layers] @returns {GeoProjection} */
  fit(box, layers) {}
  /** Features to fill or stroke on a canvas; points are circles. @param {GeoLayer} layer - in longitude and latitude, or for 'plane' any @param {(number|Array<number>|null)} [features] - all when not given @param {number} [radius=3] @returns {Path2D} */
  path(layer, features, radius) {}
  /** The same as the `d` of an SVG path. @param {GeoLayer} layer @param {(number|Array<number>|null)} [features] @param {number} [radius=3] @param {number} [digits=2] @returns {string} */
  svg(layer, features, radius, digits) {}
  /** The outline of the whole map. @returns {Path2D} */
  spherePath() {}
  /** @param {number} [digits=2] @returns {string} */
  sphereSvg(digits) {}
  /** The box features take up, in pixels. @param {GeoLayer} layer @param {(number|Array<number>)} [features] @returns {(GeoBox|null)} */
  bounds(layer, features) {}
  /** The middle of features as drawn, in pixels. @param {GeoLayer} layer @param {(number|Array<number>)} [features] @returns {(Array<number>|null)} */
  middle(layer, features) {}
  /** The pieces as drawn, to draw by other means: run `r` is the points from `starts[r]` up to `starts[r + 1]`; kinds are 0 line, 1 ring, 2 point. @param {GeoLayer} layer @param {(number|Array<number>)} [features] @returns {{xy: Float64Array, starts: Uint32Array, kinds: Uint8Array}} */
  runs(layer, features) {}
}

/**
 * A projection for drawing: 'mercator', 'transverseMercator', 'utm',
 * 'equirectangular', 'albers', 'lambertConformal', 'equalEarth', 'naturalEarth',
 * 'robinson', 'orthographic', 'azimuthalEqualArea', 'azimuthalEquidistant',
 * 'stereographic', 'gnomonic', or 'plane' for coordinates that are flat already.
 * They are of the sphere; `transform` has the exact systems.
 * @param {string} name
 * @param {GeoProjectionOptions} [options]
 * @returns {GeoProjection}
 */
bro.geo.projection = function(name, options) {};

/** Meridians and parallels as lines, with `axis` ('lon' or 'lat') and `value`. @param {{step?: number, lon?: number, lat?: number, bounds?: GeoBox}} [options] - degrees between them, 10 @returns {GeoLayer} */
bro.geo.graticule = function(options) {};

/**
 * A label to place. With a `radius` it goes beside its point, otherwise on it.
 * @typedef {Object} GeoLabel
 * @property {number} x
 * @property {number} y
 * @property {string} [text]
 * @property {string} [font]
 * @property {number} [width] - measured with `context` when not given
 * @property {number} [height]
 * @property {number} [radius] - of the mark at its point
 * @property {number} [priority=0] - higher goes first
 * @property {Array<string>} [spots] - to try in order: 'center', 'right', 'left', 'top', 'bottom', 'topRight', 'topLeft', 'bottomRight', 'bottomLeft'
 */

/**
 * Those of the labels that fit without overlap, and where: `x` and `y` are the
 * middle of the text, for textAlign 'center' and textBaseline 'middle'. Outside
 * `bounds` there are none; with `cut` a label that nowhere fits within them may
 * run over their edge.
 * @param {Array<GeoLabel>} labels
 * @param {{context?: CanvasRenderingContext2D, bounds?: GeoBox, cut?: boolean, padding?: number, spots?: Array<string>, avoid?: Array<GeoBox>}} [options]
 * @returns {Array<{index: number, label: GeoLabel, x: number, y: number, width: number, height: number, spot: string}>}
 */
bro.geo.placeLabels = function(labels, options) {};

/** A round distance and its width in pixels, at the middle of the projection's view or `at` a pixel; null off the map. @param {GeoProjection} projection @param {{maxWidth?: number, at?: Array<number>, units?: ('metric'|'imperial'|'nautical')}} [options] - at most 120 pixels @returns {({width: number, value: number, unit: string, label: string, metresPerPixel: number}|null)} */
bro.geo.scaleBar = function(projection, options) {};

// ---- tiles -------------------------------------------------------------------------

/** A set of map tiles, from `bro.geo.openTiles`. */
class Tileset {
  /** @type {string} */
  name;
  /** 'vector' or 'raster' @type {string} */
  type;
  /** @type {number} */
  minZoom;
  /** @type {number} */
  maxZoom;
  /** @type {GeoBox} */
  bounds;
  /** [longitude, latitude, zoom] @type {(Array<number>|null)} */
  center;
  /** @type {Object} */
  metadata;
  /** A tile's bytes, unzipped, or null. @param {number} z @param {number} x @param {number} y - from the north @returns {Promise<(Uint8Array|null)>} */
  tile(z, x, y) {}
  /** A vector tile's layers in longitude and latitude. @param {number} z @param {number} x @param {number} y @returns {Promise<Array<GeoLayer>>} */
  layers(z, x, y) {}
  close() {}
}

/**
 * Opens tiles: a PMTiles archive (path, URL or bytes; of a URL only the parts
 * needed are fetched), an .mbtiles file, or a path or URL with `{z}`, `{x}` and
 * `{y}` (`{-y}` for rows from the south). PMTiles packed with brotli or zstd are
 * not read. The options are for the last kind.
 * @param {(string|Uint8Array|ArrayBuffer)} source
 * @param {{type?: ('vector'|'raster'), name?: string, minZoom?: number, maxZoom?: number, bounds?: GeoBox}} [options]
 * @returns {Promise<Tileset>}
 */
bro.geo.openTiles = function(source, options) {};

/** The layers of a Mapbox vector tile's bytes; without `z`, `x` and `y` in 0 to 1 across the tile, y down. @param {(Uint8Array|ArrayBuffer)} bytes @param {number} [z] @param {number} [x] @param {number} [y] @returns {Array<GeoLayer>} */
bro.geo.readTile = function(bytes, z, x, y) {};

/** A Mapbox vector tile of layers in longitude and latitude; no bytes when nothing is in it. @param {(GeoLayer|Array<GeoLayer>)} layers @param {number} z @param {number} x @param {number} y @param {{extent?: number, margin?: number}} [options] - 4096 steps across, and 1/64 of a tile around it @returns {Uint8Array} */
bro.geo.writeTile = function(layers, z, x, y, options) {};

/**
 * How features are drawn in a map view. `fill`, `stroke`, `width`, `opacity` and
 * `radius` may be functions of the properties.
 * @typedef {Object} GeoRule
 * @property {string} [source] - the layer of a vector tile
 * @property {(Object|Function)} [where] - which features, as for `GeoLayer.filter`
 * @property {(string|Function)} [fill]
 * @property {(string|Function)} [stroke]
 * @property {(number|Function)} [width=1]
 * @property {Array<number>} [dash]
 * @property {(number|Function)} [opacity=1]
 * @property {(number|Function)} [radius=3] - of points
 * @property {number} [minZoom] - drawn from this zoom
 * @property {number} [maxZoom] - and below this one
 * @property {boolean} [visible=true]
 * @property {(string|Function)} [label] - a property's name, or a function of the properties
 * @property {(number|string|Function)} [priority] - of labels: a number, a property's name or a function
 * @property {string} [font='12px sans-serif']
 * @property {string} [color='#222'] - of labels
 * @property {(string|null)} [halo] - around labels; white when not given, null for none
 * @property {number} [haloWidth=3]
 * @property {Array<string>} [spots] - as for `GeoLabel`
 */

/**
 * @typedef {Object} GeoViewLayer
 * @property {Tileset} [tiles] - tiles, or
 * @property {GeoLayer} [layer] - a layer, or
 * @property {GeoRaster} [raster] - a raster in any system, coloured by `ramp`, `range`, `steps` and `band`, or three `bands`, as for `rasterImage`
 * @property {(boolean|Object)} [hillshade] - of `raster`, over its colours or alone; `true`, or a GeoShade's `strength`, `exaggeration`, `azimuth` and `altitude` (docs/geo-map-api.js)
 * @property {string} [resampling] - of `raster`; by the zoom when not given, and 'nearest' keeps classes whole
 * @property {Array<GeoRule>} [rules] - drawn in order; a `layer` may have one rule's fields here instead
 * @property {number} [opacity=1] - of raster tiles and rasters
 * @property {number} [minZoom]
 * @property {number} [maxZoom]
 * @property {boolean} [visible=true]
 */

/**
 * @typedef {Object} GeoViewOptions
 * @property {Array<GeoViewLayer>} [layers]
 * @property {GeoPoint} [center]
 * @property {number} [zoom=1] - the world is 256 * 2^zoom CSS pixels wide
 * @property {GeoBox} [bounds] - to show, instead of a centre and zoom
 * @property {number} [padding=20] - around `bounds`
 * @property {number} [minZoom=0]
 * @property {number} [maxZoom=22]
 * @property {string} [background]
 * @property {boolean} [interactive=true] - moved by drag, wheel, pinch and double click
 * @property {((view: MapView) => void)} [onchange] - after the view has moved and been drawn
 * @property {((error: Error) => void)} [onerror] - a tile could not be read
 */

/** A Web Mercator map on a canvas, from `bro.geo.view`. Pixels are CSS pixels of the canvas. */
class MapView {
  /** @type {number} */
  zoom;
  /** @type {GeoPoint} */
  center;
  /** What is in sight. @readonly @type {GeoBox} */
  bounds;
  /** Set a new array to change them; tiles stay loaded for entries that are kept. @type {Array<GeoViewLayer>} */
  layers;
  /** The labels last drawn, as `placeLabels` gives them. @readonly @type {Array<Object>} */
  labels;
  /** True when nothing moves and every tile in sight is there. @readonly @type {boolean} */
  settled;
  /** @param {GeoPoint} place @returns {Array<number>} */
  project(place) {}
  /** @param {Array<number>} pixel @returns {GeoPoint} */
  unproject(pixel) {}
  /** Moves the view, at once or as a flight. @param {{center?: GeoPoint, zoom?: number}} to @param {{animate?: boolean, duration?: number}} [options] - 600 ms */
  setView(to, options) {}
  /** @param {GeoBox} bounds @param {{padding?: number, animate?: boolean, duration?: number}} [options] */
  fitBounds(bounds, options) {}
  /** Draws with the next frame. */
  redraw() {}
  /** After the canvas has changed size on the page: makes it as sharp as the screen. */
  resize() {}
  /** Draws now, on the canvas or on another context. @param {CanvasRenderingContext2D} [context] */
  draw(context) {}
  /** The features under a pixel, the topmost first. @param {Array<number>} pixel @param {number} [tolerance=4] - pixels @returns {Array<{spec: GeoViewLayer, layer: GeoLayer, index: number, properties: Object}>} */
  pick(pixel, tolerance) {}
  /** Stops drawing and listening, and lets go of the tiles held. Tilesets stay open. */
  close() {}
}

/**
 * A map on a canvas that is panned and zoomed.
 * @param {HTMLCanvasElement} canvas
 * @param {GeoViewOptions} [options]
 * @returns {MapView}
 * @example
 *   const tiles = await bro.geo.openTiles('city.pmtiles');
 *   const map = bro.geo.view(canvas, {
 *     center: tiles.center, zoom: 12, background: '#f4f1ea',
 *     layers: [
 *       { tiles, rules: [
 *         { source: 'water', fill: '#a9cfe0' },
 *         { source: 'roads', stroke: '#fff', width: (p) => (p.kind === 'highway' ? 4 : 1.5) },
 *         { source: 'places', label: 'name', priority: 'population' },
 *       ] },
 *       { layer: route, stroke: '#d33', width: 3 },
 *     ],
 *   });
 */
bro.geo.view = function(canvas, options) {};
