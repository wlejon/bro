/**
 * =============================================================================
 * bro.geo - rasters: elevations, satellite bands and other grids on the Earth
 * =============================================================================
 *
 * Reads and writes GeoTIFF, also a part at a time from a URL, and works on the
 * grids: other projections, mosaics, map algebra, hillshade, slope, what is seen
 * from a place, where water runs, statistics by area, shapes to grids and back,
 * pictures, and meshes for a 3D scene. Layers of features are in
 * docs/geo-api.js.
 *
 * A GeoRaster holds its bands as 32-bit floats, rows from the top, with NaN where
 * there is no value. Heights are taken to be in metres.
 *
 * What to know of it:
 *  - Hillshade, slope, aspect, viewshed, drainage and meshes use band 0 and take
 *    the grid's rows to run from north to south.
 *  - JPEG-compressed TIFFs are not read. Files written stay below 4 GB.
 *  - `calc` does the same to every pixel; sums over neighbours are not in it.
 *
 * @example
 *   const dem = bro.geo.readRaster('alps.tif', { bounds: [7, 45.8, 8, 46.4] });
 *   const metric = bro.geo.warp(dem, { crs: 32632, step: 30 });
 *   const steep = bro.geo.calc('s > 30 ? 1 : 0', { s: bro.geo.slope(metric) });
 *   bro.geo.saveRaster(steep, 'steep.tif', { type: 'uint8' });
 *
 *   // Greenness from two satellite bands, by field.
 *   const ndvi = bro.geo.calc('(nir - red) / (nir + red)', { nir: [scene, 3], red: [scene, 0] });
 *   const fields = bro.geo.zonal(ndvi, bro.geo.read('fields.geojson'), { prefix: 'ndvi_' });
 *
 *   // Only the tiles needed are fetched.
 *   const file = await bro.geo.openRaster('https://example.org/elevation.tif');
 *   const part = await file.read({ bounds: [500000, 5100000, 520000, 5120000], width: 800 });
 */

/** A grid of numbers, from `readRaster`, `raster` and the calls that make them. */
class GeoRaster {
  /** @type {string} */
  name;
  /** @readonly @type {number} */
  width;
  /** @readonly @type {number} */
  height;
  /** @readonly @type {number} */
  bands;
  /** The EPSG code; 0 when it is not known. Setting it moves nothing. @type {number} */
  crs;
  /** @readonly @type {GeoBox} */
  bounds;
  /** [x, a, b, y, c, d]: the corner of a pixel is at x + col * a + row * b, y + col * c + row * d. @readonly @type {Array<number>} */
  transform;
  /** A copy of a band's values. @param {number} [band=0] @returns {Float32Array} */
  band(band) {}
  /** @param {number} band @param {(Array<number>|TypedArray)} values - width * height of them @returns {GeoRaster} */
  setBand(band, values) {}
  /** The value at a place in the raster's system, or null. @param {GeoPoint} place @param {number} [band=0] @param {('nearest'|'bilinear'|'cubic')} [resampling='bilinear'] @returns {(number|null)} */
  at(place, band, resampling) {}
  /** The column and row of a place; 0.5 is the first one's middle. @param {GeoPoint} place @returns {(Array<number>|null)} */
  pixel(place) {}
  /** The place of a column and row. @param {number} column @param {number} row @returns {GeoPoint} */
  place(column, row) {}
  /** Null values when the band is empty. @param {number} [band=0] @returns {{min: (number|null), max: (number|null), mean: (number|null), count: number}} */
  range(band) {}
}

// ---- files -----------------------------------------------------------------------

/**
 * A new raster on a place, or `like` another.
 * @param {{width?: number, height?: number, bounds?: GeoBox, transform?: Array<number>, crs?: number, like?: GeoRaster, bands?: number, values?: (TypedArray|Array<number>|Array<TypedArray>), fill?: number}} options -
 *   `values` for one band, or a list for several; without them every pixel is `fill` (NaN). `crs` is 4326 when not given.
 * @returns {GeoRaster}
 */
bro.geo.raster = function(options) {};

/** Reads a GeoTIFF, or the part of it in a box or a window of pixels. @param {(string|Uint8Array|ArrayBuffer)} source - a path or bytes @param {{bounds?: GeoBox, window?: Array<number>, crs?: number}} [options] - `bounds` in the raster's system, `window` as [x, y, width, height], `crs` over what the file says @returns {GeoRaster} */
bro.geo.readRaster = function(source, options) {};

/** What a GeoTIFF is, without reading its pixels. `transform` is null when it does not say where it is. @param {(string|Uint8Array|ArrayBuffer)} source @returns {{width: number, height: number, bands: number, bits: number, type: ('uint'|'int'|'float'), crs: number, transform: (Array<number>|null), tileWidth: number, tileHeight: number}} */
bro.geo.rasterInfo = function(source) {};

/**
 * A cloud-optimized GeoTIFF: deflated tiles, with smaller copies for a quick look.
 * Whole numbers are rounded, and keep NaN as their "no data" value: 0 for the
 * unsigned types, the least one for 'int16'.
 * @param {GeoRaster} raster
 * @param {{type?: ('float32'|'int16'|'uint16'|'uint8'), overviews?: boolean}} [options] - 'float32', with overviews
 * @returns {Uint8Array}
 */
bro.geo.encodeRaster = function(raster, options) {};

/** Writes what `encodeRaster` gives. @param {GeoRaster} raster @param {string} path @param {{type?: ('float32'|'int16'|'uint16'|'uint8'), overviews?: boolean}} [options] */
bro.geo.saveRaster = function(raster, path, options) {};

/** A GeoTIFF read by parts, from `bro.geo.openRaster`. */
class GeoRasterFile {
  /** @type {string} */
  name;
  /** @type {number} */
  width;
  /** @type {number} */
  height;
  /** @type {number} */
  bands;
  /** @type {number} */
  crs;
  /** @type {GeoBox} */
  bounds;
  /** @type {Array<number>} */
  transform;
  /** @type {(number|null)} */
  nodata;
  /** The smaller copies in it. @type {Array<{width: number, height: number}>} */
  overviews;
  /** The part in a box (all of it when not given), from the smallest copy that is still as fine as `width` or `height` pixels across the box. @param {{bounds?: GeoBox, width?: number, height?: number}} [options] - `bounds` in the raster's system @returns {Promise<GeoRaster>} */
  read(options) {}
}

/** Opens a GeoTIFF without reading its pixels. Of a URL only parts are fetched, so the server must answer range requests. @param {(string|Uint8Array|ArrayBuffer)} source - a path, a URL or bytes @returns {Promise<GeoRasterFile>} */
bro.geo.openRaster = function(source) {};

// ---- grids from grids ----------------------------------------------------------------

/**
 * The raster on another grid: another system, box or fineness, or `like` another
 * raster. 'average' and 'mode' weigh all pixels under each new one, for making
 * a raster coarser; 'nearest' and 'mode' keep classes whole.
 * @param {GeoRaster} raster
 * @param {{crs?: number, bounds?: GeoBox, step?: number, width?: number, height?: number, like?: GeoRaster, resampling?: ('nearest'|'bilinear'|'cubic'|'average'|'mode')}} options - `bounds` and `step` (a pixel's size) in the new system
 * @returns {GeoRaster}
 */
bro.geo.warp = function(raster, options) {};

/** One raster of several, on the grid of the first. Where they overlap, `rule` decides; 'feather' fades the seams. @param {Array<GeoRaster>} rasters @param {{rule?: ('first'|'last'|'min'|'max'|'mean'|'feather'), resampling?: string}} [options] @returns {GeoRaster} */
bro.geo.mosaic = function(rasters, options) {};

/**
 * Map algebra: a formula worked out for every pixel. It has `+ - * /`,
 * comparisons (1 or 0), `&& || !`, `a ? b : c`, and abs, sqrt, exp, log, log10,
 * pow, min, max, floor, ceil, round, sin, cos, tan, atan2, clamp and isnan. NaN in
 * gives NaN out.
 * @param {string} expression
 * @param {Object<string, (GeoRaster|Array)>} rasters - by the names in the formula: a raster's first band, or [raster, band]; all of one size
 * @returns {GeoRaster}
 */
bro.geo.calc = function(expression, rasters) {};

// ---- the shape of the land ---------------------------------------------------------------

/** Light on the land, 0 to 1. `soft` adds light from around, so that ridges along the light show too. @param {GeoRaster} raster @param {{azimuth?: number, altitude?: number, exaggeration?: number, soft?: boolean}} [options] - degrees clockwise from north (315) and above the horizon (45) @returns {GeoRaster} */
bro.geo.hillshade = function(raster, options) {};

/** Degrees from level. @param {GeoRaster} raster @param {{exaggeration?: number}} [options] @returns {GeoRaster} */
bro.geo.slope = function(raster, options) {};

/** The way down, in degrees clockwise from north; NaN where it is level. @param {GeoRaster} raster @returns {GeoRaster} */
bro.geo.aspect = function(raster) {};

/** 1 for what is seen from a place, 0 for what is hidden. The Earth's curve and the bending of light in air are counted. @param {GeoRaster} raster @param {GeoPoint} place - in the raster's system @param {{eye?: number, target?: number, reach?: number}} [options] - metres: the eye above the ground (1.7), the height of what is looked for (0), and how far to look (all of it) @returns {GeoRaster} */
bro.geo.viewshed = function(raster, place, options) {};

/** Where water runs, from `bro.geo.drainage`. */
class GeoDrainage {
  /** For each pixel how many drain through it, itself among them. @readonly @type {GeoRaster} */
  flow;
  /** The heights with their hollows filled to where water would run over. @readonly @type {GeoRaster} */
  filled;
  /** Streams where more than so many pixels drain, as lines from fork to fork with `order` (Strahler's) and `cells`. @param {number} least @returns {GeoLayer} */
  streams(least) {}
  /** What drains to each of some places: the place's number, from 1; NaN for the rest. @param {(GeoLayer|Object|Array)} places - or what `from` takes, in the raster's system @param {{snap?: number}} [options] - moved to the strongest stream within so many pixels (3) @returns {GeoRaster} */
  watersheds(places, options) {}
  /** The basins that leave the raster and are of more than so many pixels, numbered. @param {number} least @returns {GeoRaster} */
  basins(least) {}
}

/** @param {GeoRaster} raster - heights @returns {GeoDrainage} */
bro.geo.drainage = function(raster) {};

// ---- grids and features ------------------------------------------------------------------------

/** The features with `count`, `sum`, `mean`, `min`, `max` and `std` of the pixels whose middles are in each; an area smaller than a pixel has the one it is in. @param {GeoRaster} raster @param {GeoLayer} layer - in any system @param {{band?: number, prefix?: string}} [options] - `prefix` goes before the names @returns {GeoLayer} */
bro.geo.zonal = function(raster, layer, options) {};

/** Features burnt into a new raster, later ones over earlier ones. @param {GeoLayer} layer @param {{like?: GeoRaster, width?: number, height?: number, bounds?: GeoBox, crs?: number, value?: (number|string|((properties: Object, i: number) => number)), background?: number}} options - the grid as for `raster`; `value` is a number (1), a property's name or a function; `background` is NaN when not given @returns {GeoRaster} */
bro.geo.rasterize = function(layer, options) {};

/** A polygon for each patch of equal pixels, with its `value`. @param {GeoRaster} raster @param {{band?: number, least?: number}} [options] - patches of fewer than `least` pixels are left out @returns {GeoLayer} */
bro.geo.vectorize = function(raster, options) {};

// `bro.geo.contours` takes a GeoRaster in place of its grid, with { band }.

// ---- pictures and meshes ---------------------------------------------------------------------------

/**
 * A raster as RGBA pixels, clear where there is no value.
 * @param {GeoRaster} raster
 * @param {{band?: number, ramp?: (string|Array), range?: Array<number>, steps?: boolean, bands?: Array<number>}} [options] -
 *   `ramp` is 'gray', 'shade', 'land', 'sea', 'heat', 'viridis', 'diverging' or 'green', colours spread over the
 *   `range` ([low, high], the band's own when not given), or [value, colour] pairs; with `steps` a colour holds until the next value. Or three `bands` for red, green and blue.
 * @returns {{width: number, height: number, data: Uint8ClampedArray}} what `new ImageData(data, width, height)` takes
 */
bro.geo.rasterImage = function(raster, options) {};

/**
 * Heights as a mesh, with large triangles where the land is even. x is east, y up
 * and z south, in metres about `origin`; `uvs` lie over the raster's own picture.
 * @param {GeoRaster} raster
 * @param {{error?: number, exaggeration?: number, skirt?: number, size?: number}} [options] - `error`: metres the mesh may be off (a 500th of the heights' range); `skirt`: metres of wall below the edges; `size`: samples along a side at most, a power of two and one (1025)
 * @returns {{positions: Float32Array, normals: Float32Array, uvs: Float32Array, indices: Uint32Array, origin: GeoPoint, low: number, high: number}}
 * @example
 *   const m = bro.geo.terrainMesh(dem, { exaggeration: 1.5 });
 *   const texture = bro.geo.rasterImage(dem, { ramp: 'land' });
 *   scene.createMesh({ mesh: m, texture, roughness: 0.95 });
 */
bro.geo.terrainMesh = function(raster, options) {};
