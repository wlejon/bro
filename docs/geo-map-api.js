/**
 * =============================================================================
 * bro.geo.map - a finished map from a few words
 * =============================================================================
 *
 * Says what the layers are and gives a map to look at: a projection that suits
 * the place, colours that go together, detail for its scale, roads with casings
 * whose crossings are open, hillshade, names in areas, along lines and beside
 * points that do not lie on each other, a legend, a scale bar, a north arrow and
 * an inset. The same map is drawn on a canvas, written as SVG, or printed to PDF.
 *
 * Every choice may be overruled. For a map that is panned and zoomed use
 * `bro.geo.view` (docs/geo-api.js).
 *
 * No map data comes with it.
 *
 * @example
 *   const map = bro.geo.map({
 *     title: 'Norway', subtitle: 'Cities of more than 50,000', source: 'Natural Earth',
 *     width: 800, height: 1000, bounds: [4, 57.5, 32, 71.5],
 *     hillshade: bro.geo.readRaster('relief.tif'),
 *     graticule: true, inset: true,
 *     layers: [
 *       { data: countries, as: 'country' },
 *       { data: lakes, as: 'water' },
 *       { data: rivers, as: 'river' },
 *       { data: cities, as: 'city', where: { people: (n) => n > 50000 }, priority: 'people' },
 *     ],
 *   });
 *   map.show(canvas);
 *   map.save('norway.svg');
 *   map.save('norway.pdf');
 *
 *   // Values in classes, with their legend.
 *   bro.geo.map({ theme: 'light', layers: [{ data: counties, as: 'region', value: 'income', ramp: 'green', classes: 5, title: 'Income' }] });
 */

/**
 * A layer of a map. `as` sets its look and the other properties change it;
 * `fill`, `stroke`, `width`, `radius`, `opacity` and `casing` may be functions of
 * the properties.
 * @typedef {Object} GeoMapLayer
 * @property {(GeoLayer|Object|Array|string)} [data] - a layer or what `bro.geo.from` takes
 * @property {('land'|'country'|'region'|'water'|'ice'|'park'|'built'|'river'|'road'|'rail'|'border'|'coast'|'city'|'place'|'route'|'area')} [as] - by its geometry when not given
 * @property {(Object|Function)} [where] - which features, as for `GeoLayer.filter`
 * @property {(boolean|string|Function)} [label] - a property's name, a function, or true for the usual name columns, which countries, regions, water, rivers, roads, parks and cities have without asking
 * @property {(number|string|Function)} [priority] - whose names go first; cities with more are written larger
 * @property {string} [title] - its words in the legend; without them it is not there
 * @property {(string|Function)} [fill]
 * @property {(string|Function)} [stroke]
 * @property {(number|Function)} [width]
 * @property {Array<number>} [dash]
 * @property {(string|Function)} [casing] - the colour beside a line
 * @property {number} [casingWidth=0.8]
 * @property {(number|Function)} [radius] - of points
 * @property {(number|Function)} [opacity]
 * @property {(string|Function)} [value] - numbers to colour by, in classes
 * @property {(string|Array)} [ramp='heat'] - as for `rasterImage`
 * @property {(number|Array<number>|string)} [classes] - how many (5), or the values between them; for 'road' the column with the class ('highway')
 * @property {('quantile'|'equal')} [method='quantile']
 * @property {((value: number) => string)} [format] - numbers in the legend
 * @property {string} [size] - a property that circles are as large as, by area
 * @property {number} [most=22] - the radius of the largest circle
 * @property {number} [detail] - pixels of detail to lose, over the map's
 * @property {number} [smallest=0.6] - areas less than this many pixels across are left out
 * @property {number} [textSize]
 * @property {string} [color] - of names
 * @property {(string|null)} [halo]
 * @property {number} [repeat] - pixels from one name to the next along a line; 0 for once
 * @property {number} [rank] - layers with a higher one place their names first
 * @property {GeoRaster} [raster] - in place of `data`: a grid, with `ramp`, `range`, `unit`, `steps` and `opacity`, or three `bands`
 * @property {(boolean|GeoShade)} [hillshade] - of `raster`, over its colours
 */

/**
 * @typedef {Object} GeoShade
 * @property {GeoRaster} [raster] - for the map's own `hillshade`
 * @property {number} [strength=1]
 * @property {number} [exaggeration] - by the scale when not given
 * @property {number} [azimuth=315]
 * @property {number} [altitude=45]
 */

/**
 * @typedef {Object} GeoMapSpec
 * @property {Array<(GeoMapLayer|GeoLayer|GeoRaster)>} layers - the lowest first
 * @property {number} [width=900]
 * @property {number} [height=620]
 * @property {(string|Object)} [theme='paper'] - 'paper', 'atlas', 'light' or 'dark', or `{base, ...}` with colours of your own
 * @property {GeoBox} [bounds] - what to show
 * @property {(GeoLayer|Array<GeoLayer>)} [fit] - or what is to fill it; all layers when neither is given
 * @property {number} [scale] - on paper, about the middle of what is to be shown: 50000 for 1:50,000. A printed pixel is 1/96 inch
 * @property {(string|Object|GeoProjection)} [projection] - a name, `{name, ...options}` or a projection placed already; one that suits the place when not given
 * @property {string} [title]
 * @property {string} [subtitle]
 * @property {string} [source] - the credit at the foot
 * @property {(boolean|number)} [graticule=false] - or the degrees between lines
 * @property {(GeoRaster|GeoShade)} [hillshade] - drawn over the land and under water, lines and names
 * @property {(boolean|{title?: string, at?: string})} [legend=true] - `at` is 'topLeft', 'topRight', 'bottomLeft' or 'bottomRight'; the emptiest corner when not given
 * @property {(boolean|'metric'|'imperial'|'nautical')} [scaleBar=true] - not on maps of the world
 * @property {boolean} [north] - an arrow; there on maps of towns and counties when not given
 * @property {(boolean|{data?: GeoLayer, size?: number, at?: string})} [inset=false] - a small globe with the place marked
 * @property {boolean} [frame=true]
 * @property {number} [margin] - around the map, 22 with a title
 * @property {number} [padding] - between the frame and what is fitted
 * @property {string} [background] - of the map; water or land by the layers when not given
 * @property {number} [detail=0.5] - pixels of detail to lose; 0 for none
 * @property {number} [textScale=1]
 * @property {number} [pixelRatio=2] - of rasters: their pixels to one of the map
 */

/** A map laid out, from `bro.geo.map`. */
class GeoMap {
  /** @readonly @type {number} */
  width;
  /** @readonly @type {number} */
  height;
  /** @readonly @type {GeoProjection} */
  projection;
  /** The box the map itself is in. @readonly @type {GeoBox} */
  frame;
  /** @readonly @type {number} */
  metresPerPixel;
  /** The names that found room, with where they are. @readonly @type {Array<{text: string, x: number, y: number}>} */
  labels;
  /** Sizes a canvas to the map, as sharp as the screen, and draws on it. @param {HTMLCanvasElement} canvas @returns {GeoMap} */
  show(canvas) {}
  /** Draws from the context's origin, under its own transform. @param {CanvasRenderingContext2D} context @returns {GeoMap} */
  draw(context) {}
  /** The map as an SVG document. Names stay text, in the fonts of who opens it. @returns {string} */
  svg() {}
  /** Prints to one page of the map's size. @param {(string|Object)} [options] - a path, or as for `bro.pdf.print` @returns {(Uint8Array|string)} the bytes, or the path written */
  pdf(options) {}
  /** Writes an .svg or a .pdf. @param {string} path @param {Object} [options] - as for `bro.pdf.print` */
  save(path, options) {}
}

/** @param {GeoMapSpec} spec @returns {GeoMap} */
bro.geo.map = function(spec) {};

/** @returns {Array<string>} */
bro.geo.mapThemes = function() {};

/** Finds room for names, as `map` does, in the order they are asked for. From `bro.geo.labelPlacer`; everything is in pixels. */
class GeoLabelPlacer {
  /** Keeps names out of a box. @param {GeoBox} box */
  avoid(box) {}
  /** Takes a box when it is free. @param {GeoBox} box @returns {boolean} */
  take(box) {}
  /** Places for a name along lines: for each, the x, y and angle (radians) of each letter's middle in turn. @param {Object} runs - what `GeoProjection.runs` gives @param {(Array<number>|Float32Array)} advances - each letter's width @param {number} height @param {number} [repeat=0] - pixels to the next; 0 for once @param {number} [turn=0.4] - radians from one letter to the next at most @returns {Array<Float64Array>} */
  along(runs, advances, height, repeat, turn) {}
  /** A place for a name within an area: [x, y, which], for the first of the sizes that fits, or null. @param {Object} runs - what `GeoProjection.runs` gives @param {Array<number>} sizes - width and height in turn @returns {(Array<number>|null)} */
  within(runs, sizes) {}
}

/** @param {GeoBox} sheet @param {number} [padding=2] - between names @returns {GeoLabelPlacer} */
bro.geo.labelPlacer = function(sheet, padding) {};

// ---- the whole globe, and tilesets -------------------------------------------------------

/**
 * Polygons in longitude and latitude that go around a pole, over the antimeridian
 * or over more than a hemisphere, cut so that they are right on a flat map too.
 * They are taken by their direction: outlines counterclockwise, holes clockwise.
 * @param {GeoLayer} layer
 * @returns {GeoLayer}
 */
bro.geo.fold = function(layer) {};

/**
 * `bro.geo.transform` with a date counts the drift between datums: NAD83(2011),
 * ETRS89, GDA94 and GDA2020 against WGS84 (as ITRF2014). It is some centimetres a
 * year, up to two metres in all.
 * @example
 *   const now = bro.geo.transform(survey, 4326, { date: new Date() });
 *   const place = bro.geo.transform([10, 50], 4326, 4258, { date: 2026.5 });  // from ETRS89
 */

/** A PMTiles archive of vector tiles, for `bro.geo.openTiles`. Each layer's name is its name in the tiles. @param {(GeoLayer|Array<GeoLayer>)} layers @param {{path?: string, minZoom?: number, maxZoom?: number, detail?: number, most?: number, name?: string, metadata?: Object}} [options] - zooms 0 to 14; `detail`: steps of 4096 to a tile that are lost (1); `most`: features of a layer in one tile (100,000) @returns {Uint8Array} the bytes, also written when there is a `path` */
bro.geo.writeTileset = function(layers, options) {};
