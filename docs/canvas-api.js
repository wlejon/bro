// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * =============================================================================
 * CanvasRenderingContext2D - 2D Canvas Graphics Context
 * =============================================================================
 *
 * High-performance 2D drawing context.
 * Supports path drawing, gradients, text measurement, image rendering,
 * and pixel buffer manipulation.
 * @example
 * const ctx = canvas.getContext('2d');
 *   ctx.fillStyle = '#ff0000';
 *   ctx.fillRect(10, 10, 100, 100);
 */
class CanvasGradient {

  /**
   * @param {number} offset
   * @param {string} color
   */
  addColorStop(offset, color) {}

}

/**
 * An image tiled as a fill or stroke style, from `ctx.createPattern()`.
 * The pattern keeps a snapshot of its source taken at createPattern time,
 * lives in user space (the current transform moves and scales it), and is
 * sampled with the context's imageSmoothingEnabled / imageSmoothingQuality at
 * draw time.
 *
 * @example
 *   const p = ctx.createPattern(tileCanvas, 'repeat');
 *   p.setTransform({ a: 2, b: 0, c: 0, d: 2, e: 0, f: 0 });  // tiles at 2x
 *   ctx.fillStyle = p;
 *   ctx.fillRect(0, 0, 200, 200);
 */
class CanvasPattern {

  /**
   * Set the pattern's own transform, applied on top of the context's current
   * transform. Takes effect on later draws even when the pattern was already
   * assigned to fillStyle/strokeStyle. Omitted members take their identity
   * values; `m11/m12/m21/m22/m41/m42` are accepted as aliases of `a..f`.
   * Throws TypeError for a non-finite member.
   *
   * @param {{a?:number,b?:number,c?:number,d?:number,e?:number,f?:number}} [transform]
   */
  setTransform(transform) {}

}

/**
 * A canvas with no element, on the page or in a Worker, or one that draws a
 * canvas of the page: `canvas.transferControlToOffscreen()` makes that one, and
 * `postMessage(oc, [oc])` sends it to a worker, before it has a context. What it
 * drew by the end of each of its thread's turns shows at the page's next frame.
 *
 * On the page the 2D context draws with the engine's renderer; in a worker, in
 * memory on the worker's thread. The WebGL contexts are on the GPU on both, and
 * the page has a WebGPU one (webgpu-api.js). A WebGL or WebGPU picture for the page, for `drawImage` or for a bitmap is read back from
 * the GPU, so a `<canvas>`'s own context is the faster one for a scene that
 * fills the window.
 *
 * It hears `webglcontextlost` and `webglcontextrestored`, as a `<canvas>` does.
 *
 * @example
 *   const oc = canvas.transferControlToOffscreen();
 *   worker.postMessage({ canvas: oc }, [oc]);
 *   // worker.js
 *   onmessage = (e) => {
 *     const gl = e.data.canvas.getContext('webgl2');
 *     requestAnimationFrame(function frame() { draw(gl); requestAnimationFrame(frame); });
 *   };
 */
class OffscreenCanvas extends EventTarget {

  /**
   * @param {number} width
   * @param {number} height
   */
  constructor(width, height) {}

  /** @type {number} Setting it, or `height`, blanks the canvas. */
  width;

  /** @type {number} */
  height;

  /**
   * The canvas's one context: the same object each time, null for another type
   * than the first. WebGL is null where nothing may draw with the GPU, in a
   * confined worker and in a service worker; WebGPU is null in every worker.
   * @param {'2d'|'webgl'|'webgl2'|'webgpu'} type
   * @param {Object} [attributes]  as for `canvas.getContext`
   * @returns {(CanvasRenderingContext2D|WebGLRenderingContext|WebGL2RenderingContext|GPUCanvasContext|null)}
   */
  getContext(type, attributes) {}

  /**
   * Its picture, which leaves the canvas blank. InvalidStateError without a
   * context, or at no size.
   * @returns {ImageBitmap}
   */
  transferToImageBitmap() {}

  /**
   * @param {{type?: string, quality?: number}} [options]  'image/png' (the
   *   default), 'image/jpeg', 'image/webp' or 'image/avif', which toBlob and
   *   toDataURL make too. quality is 0 to 1; at 1 a WebP and an AVIF are the
   *   same pixels back.
   * @returns {Promise<Blob>}
   */
  convertToBlob(options) {}

}

/**
 * The context of a `canvas.getContext('bitmaprenderer')` canvas: it shows an
 * ImageBitmap handed to it, at that bitmap's size. See imagebitmap-api.js.
 */
class ImageBitmapRenderingContext {

  /**
   * @readonly
   * @type {HTMLCanvasElement}
   */
  canvas;

  /**
   * Replace the canvas's bitmap with `bitmap`'s pixels and detach `bitmap`
   * (its width/height become 0 and it can no longer be drawn or transferred).
   * `null` resets the canvas to transparent black at its own width/height.
   * Throws InvalidStateError for an already detached or closed bitmap and
   * TypeError for anything that is not an ImageBitmap.
   *
   * @param {ImageBitmap|null} bitmap
   */
  transferFromImageBitmap(bitmap) {}

}

class Path2D {

  /**
   * @param {Path2D|string} [pathOrSvgD]
   */
  constructor(pathOrSvgD) {}

  closePath() {}

  /**
   * @param {number} x
   * @param {number} y
   */
  moveTo(x, y) {}

  /**
   * @param {number} x
   * @param {number} y
   */
  lineTo(x, y) {}

  /**
   * @param {number} cpx
   * @param {number} cpy
   * @param {number} x
   * @param {number} y
   */
  quadraticCurveTo(cpx, cpy, x, y) {}

  /**
   * @param {number} cp1x
   * @param {number} cp1y
   * @param {number} cp2x
   * @param {number} cp2y
   * @param {number} x
   * @param {number} y
   */
  bezierCurveTo(cp1x, cp1y, cp2x, cp2y, x, y) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} radius
   * @param {number} startAngle
   * @param {number} endAngle
   * @param {boolean} [counterclockwise=false]
   */
  arc(x, y, radius, startAngle, endAngle, counterclockwise) {}

  /**
   * @param {number} x1
   * @param {number} y1
   * @param {number} x2
   * @param {number} y2
   * @param {number} radius
   */
  arcTo(x1, y1, x2, y2, radius) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} radiusX
   * @param {number} radiusY
   * @param {number} rotation
   * @param {number} startAngle
   * @param {number} endAngle
   * @param {boolean} [counterclockwise=false]
   */
  ellipse(x, y, radiusX, radiusY, rotation, startAngle, endAngle, counterclockwise) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} w
   * @param {number} h
   */
  rect(x, y, w, h) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} w
   * @param {number} h
   * @param {number|Array<number|{x:number,y:number}>} [radii]
   */
  roundRect(x, y, w, h, radii) {}

  /**
   * @param {Path2D} path
   * @param {{a?:number,b?:number,c?:number,d?:number,e?:number,f?:number}} [transform]
   */
  addPath(path, transform) {}

}

class TextMetrics {

  /** @readonly @type {number} */
  width;

  /** @readonly @type {number} */
  actualBoundingBoxLeft;

  /** @readonly @type {number} */
  actualBoundingBoxRight;

  /** @readonly @type {number} */
  actualBoundingBoxAscent;

  /** @readonly @type {number} */
  actualBoundingBoxDescent;

  /** @readonly @type {number} */
  fontBoundingBoxAscent;

  /** @readonly @type {number} */
  fontBoundingBoxDescent;

  /** @readonly @type {number} */
  emHeightAscent;

  /** @readonly @type {number} */
  emHeightDescent;

  /** @readonly @type {number} */
  hangingBaseline;

  /** @readonly @type {number} */
  alphabeticBaseline;

  /** @readonly @type {number} */
  ideographicBaseline;

}

class CanvasRenderingContext2D {

  /**
   * @readonly
   * @type {HTMLCanvasElement}
   */
  canvas;

  /**
   * @readonly
   * @type {number}
   */
  canvasWidth;

  /**
   * @readonly
   * @type {number}
   */
  canvasHeight;

  /**
   * A CSS color string, a CanvasGradient or a CanvasPattern. A gradient or
   * pattern reads back as the same object; a color reads back as
   * `rgba(r,g,b,a)`. An unparseable value is ignored.
   * @type {string|CanvasGradient|CanvasPattern}
   */
  fillStyle;

  /**
   * As fillStyle, for strokes.
   * @type {string|CanvasGradient|CanvasPattern}
   */
  strokeStyle;

  /**
   * A CSS filter applied to every later draw (fills, strokes, text,
   * drawImage; not clearRect or putImageData): "none" (the default) or a
   * space-separated list of blur(<length>), brightness(), contrast(),
   * grayscale(), invert(), opacity(), saturate(), sepia() (each a <number> or
   * <percentage>), hue-rotate(<angle>), drop-shadow(<color>? <dx> <dy>
   * <blur>?) and url(#id), an SVG <filter> of the canvas element's document.
   * Lengths are canvas pixels and are not scaled by the current
   * transform. The filter runs before globalAlpha and
   * globalCompositeOperation, as the spec orders them. An invalid value
   * (unknown function, negative amount, unitless non-zero length) is
   * ignored and the previous filter kept. Saved and restored with the state.
   *
   * A <filter> is read when `filter` is set: assign it again after changing
   * the element. Its objectBoundingBox is the whole canvas. A url() that names
   * nothing, or another document, does nothing, nor does one on an
   * OffscreenCanvas.
   * @example
   *   ctx.filter = 'blur(4px) grayscale(1)';
   *   ctx.drawImage(photo, 0, 0);
   *   ctx.filter = 'none';
   * @type {string}
   */
  filter;

  /**
   * @type {number}
   */
  lineWidth;

  /**
   * @type {string}
   */
  lineCap;

  /**
   * @type {string}
   */
  lineJoin;

  /**
   * @type {number}
   */
  miterLimit;

  /**
   * @type {number}
   */
  globalAlpha;

  /**
   * @type {string}
   */
  globalCompositeOperation;

  /**
   * Shadow offset in canvas pixels. The transform does not apply to it: a
   * scaled or rotated draw still casts its shadow this far right. A
   * non-finite value is ignored.
   *
   * Every fill, stroke, text and drawImage casts a shadow while shadowColor
   * is not fully transparent and shadowBlur or an offset is non-zero
   * (putImageData and clearRect never do). The shadow is cast from the
   * shape's alpha - after ctx.filter, when one is set - in shadowColor, and
   * composited under the shape with globalAlpha, the composite operation
   * and the clip, each applied to the shadow and the shape separately.
   * @example
   *   ctx.shadowColor = 'rgba(0, 0, 0, 0.5)';
   *   ctx.shadowOffsetX = 4;
   *   ctx.shadowOffsetY = 4;
   *   ctx.shadowBlur = 8;
   *   ctx.fillRect(20, 20, 100, 60);
   * @type {number}
   */
  shadowOffsetX;

  /**
   * @type {number}
   */
  shadowOffsetY;

  /**
   * Blur of the shadow: a Gaussian of standard deviation shadowBlur / 2,
   * in canvas pixels whatever the transform. Negative or non-finite values
   * are ignored.
   * @type {number}
   */
  shadowBlur;

  /**
   * Default transparent black, which draws no shadow.
   * @type {string}
   */
  shadowColor;

  /**
   * A CSS font shorthand. A relative size (em, %, lh, rem, vw, ...) is of the
   * canvas element's own style when it is set, and reads back in px.
   * @type {string}
   */
  font;

  /**
   * @type {string}
   */
  textAlign;

  /**
   * @type {string}
   */
  textBaseline;

  /**
   * @type {string}
   */
  direction;

  /**
   * A CSS length put between letters, none after the last. Part of
   * measureText's width. What is not a length is ignored.
   * @type {string}
   */
  letterSpacing;

  /**
   * A CSS length added to each space.
   * @type {string}
   */
  wordSpacing;

  /**
   * "auto", "normal" or "none".
   * @type {string}
   */
  fontKerning;

  /**
   * "auto", "optimizeSpeed", "optimizeLegibility" or "geometricPrecision",
   * which leaves out hinting: measureText then gives the width SVG text has at
   * that size, and text is drawn as SVG draws it.
   * @type {string}
   */
  textRendering;

  /**
   * false samples drawImage and patterns nearest-neighbour, whatever the
   * quality.
   * @type {boolean}
   */
  imageSmoothingEnabled;

  /**
   * 'low' (the default: bilinear), 'medium' (bilinear with mipmaps, which
   * only differs when an image is drawn smaller) or 'high' (a Mitchell
   * cubic). Any other value is ignored. Applies to drawImage and patterns
   * while imageSmoothingEnabled is true. Saved and restored with the state.
   * @type {'low'|'medium'|'high'}
   */
  imageSmoothingQuality;

  /**
   * @type {number}
   */
  lineDashOffset;

  save() {}

  restore() {}

  /**
   * Clear the bitmap to transparent black and put the whole drawing state
   * back to its defaults: the save() stack is emptied, the current path,
   * transform, clip and line dash are reset, and every attribute (styles,
   * line settings, font and text settings, shadows, filter, image
   * smoothing, globalAlpha, the composite operation) returns to its initial
   * value. Assigning canvas.width or canvas.height does the same, even to
   * the current value.
   */
  reset() {}

  beginPath() {}

  closePath() {}

  /**
   * @param {Path2D} [path]
   */
  stroke(path) {}

  /**
   * @param {Path2D|'nonzero'|'evenodd'} [pathOrRule]
   * @param {'nonzero'|'evenodd'} [fillRule]
   */
  fill(pathOrRule, fillRule) {}

  /**
   * @param {Path2D|'nonzero'|'evenodd'} [pathOrRule]
   * @param {'nonzero'|'evenodd'} [fillRule]
   */
  clip(pathOrRule, fillRule) {}

  resetTransform() {}

  /**
   * @returns {{a:number,b:number,c:number,d:number,e:number,f:number,m11:number,m12:number,m21:number,m22:number,m41:number,m42:number,is2D:boolean,isIdentity:boolean}}
   */
  getTransform() {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} w
   * @param {number} h
   */
  fillRect(x, y, w, h) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} w
   * @param {number} h
   */
  strokeRect(x, y, w, h) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} w
   * @param {number} h
   */
  clearRect(x, y, w, h) {}

  /**
   * @param {string} text
   * @param {number} x
   * @param {number} y
   * @param {number} [maxWidth]
   */
  fillText(text, x, y, maxWidth) {}

  /**
   * @param {string} text
   * @param {number} x
   * @param {number} y
   * @param {number} [maxWidth]
   */
  strokeText(text, x, y, maxWidth) {}

  /**
   * @param {number} x
   * @param {number} y
   */
  translate(x, y) {}

  /**
   * @param {number} angle
   */
  rotate(angle) {}

  /**
   * @param {number} x
   * @param {number} y
   */
  scale(x, y) {}

  /**
   * Accepts either 6 numbers `(a, b, c, d, e, f)` or a single matrix object `{a, b, c, d, e, f}` (or `m11..m42`).
   * @param {number|{a?:number,b?:number,c?:number,d?:number,e?:number,f?:number}} aOrMatrix
   * @param {number} [b]
   * @param {number} [c]
   * @param {number} [d]
   * @param {number} [e]
   * @param {number} [f]
   */
  setTransform(aOrMatrix, b, c, d, e, f) {}

  /**
   * @param {number} a
   * @param {number} b
   * @param {number} c
   * @param {number} d
   * @param {number} e
   * @param {number} f
   */
  transform(a, b, c, d, e, f) {}

  /**
   * @param {number} x
   * @param {number} y
   */
  moveTo(x, y) {}

  /**
   * @param {number} x
   * @param {number} y
   */
  lineTo(x, y) {}

  /**
   * @param {number} x1
   * @param {number} y1
   * @param {number} x2
   * @param {number} y2
   * @param {number} radius
   */
  arcTo(x1, y1, x2, y2, radius) {}

  /**
   * @param {number} cp1x
   * @param {number} cp1y
   * @param {number} cp2x
   * @param {number} cp2y
   * @param {number} x
   * @param {number} y
   */
  bezierCurveTo(cp1x, cp1y, cp2x, cp2y, x, y) {}

  /**
   * @param {number} cpx
   * @param {number} cpy
   * @param {number} x
   * @param {number} y
   */
  quadraticCurveTo(cpx, cpy, x, y) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} radius
   * @param {number} startAngle
   * @param {number} endAngle
   * @param {boolean} [counterclockwise=false]
   */
  arc(x, y, radius, startAngle, endAngle, counterclockwise) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} radiusX
   * @param {number} radiusY
   * @param {number} rotation
   * @param {number} startAngle
   * @param {number} endAngle
   * @param {boolean} [counterclockwise=false]
   */
  ellipse(x, y, radiusX, radiusY, rotation, startAngle, endAngle, counterclockwise) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} w
   * @param {number} h
   */
  rect(x, y, w, h) {}

  /**
   * @param {number} x
   * @param {number} y
   * @param {number} w
   * @param {number} h
   * @param {number|Array<number|{x:number,y:number}>} [radii]
   */
  roundRect(x, y, w, h, radii) {}

  /**
   * Append a polyline from a flat `[x0, y0, x1, y1, ...]` coordinate array or TypedArray.
   * @param {Array<number>|Float32Array|Float64Array} points
   */
  polyline(points) {}

  /**
   * @param {Path2D|number} pathOrX
   * @param {number} xOrY
   * @param {number|'nonzero'|'evenodd'} [yOrRule]
   * @param {'nonzero'|'evenodd'} [fillRule]
   * @returns {boolean}
   */
  isPointInPath(pathOrX, xOrY, yOrRule, fillRule) {}

  /**
   * Draw a picture: an `<img>`, a `<video>`, an ImageBitmap, a VideoFrame, an
   * OffscreenCanvas or a `<canvas>`, a 2D one, a WebGL or WebGPU one, or a 3D
   * scene's. A WebGL canvas gives its drawing buffer: draw it in the same
   * frame, or with `preserveDrawingBuffer`. A scene's gives the last frame
   * drawn of it, at its render size and without the 2D nodes over it
   * (`scene.captureFrame()` renders one now). Those are read back from the GPU
   * on each call, which waits for it.
   *
   * What of the source rectangle is outside the picture is not drawn, nor is
   * its share of the destination. A negative width or height names the same
   * rectangle from its other side; an empty or non-finite one draws nothing.
   * @param {*} image
   * @param {number} sx
   * @param {number} sy
   * @param {number} [sw]
   * @param {number} [sh]
   * @param {number} [dx]
   * @param {number} [dy]
   * @param {number} [dw]
   * @param {number} [dh]
   */
  drawImage(image, sx, sy, sw, sh, dx, dy, dw, dh) {}

  /**
   * Draw an element of the page and everything in it (text, MathML, SVG,
   * images, controls) as it is styled and laid out now, its border box's
   * corner at (x, y). It is drawn as shapes and glyphs, not as a picture of
   * them, so it stays sharp under `scale()`; the transform, the clip,
   * globalAlpha, the composite operation, the filter and the shadow apply to
   * it as a whole. A canvas in it is drawn as the picture it shows.
   *
   * It may be any rendered element, one out of sight too
   * (`position: absolute; left: -9999px`). Its own opacity, filter, mask and
   * clip-path are drawn; its own transform, blend mode and backdrop filter are
   * not, nor is anything of its ancestors, nor scrollbars. The canvas does not
   * follow later changes: draw it again. An image in it that has not loaded
   * yet is missing.
   *
   * Throws an InvalidStateError for an element that is not rendered: out of
   * the document, or with `display: none` or `contents`.
   * @example
   *   ctx.scale(3, 3);
   *   ctx.drawElementImage(document.querySelector('math'), 10, 10);
   * @param {Element} element
   * @param {number} x
   * @param {number} y
   * @param {number} [width] With `height`: the size to draw its border box at,
   *   in place of its own in CSS pixels.
   * @param {number} [height]
   */
  drawElementImage(element, x, y, width, height) {}

  /**
   * The settings getContext('2d', settings) was given, with the usual values
   * for the others. With `alpha: false` the bitmap is opaque: it starts black
   * and is cleared to black, and nothing drawn makes it less than opaque.
   * `colorSpace` ('srgb', 'display-p3', 'srgb-linear' or 'display-p3-linear')
   * is what the bitmap is in and its colours are mixed in, and what
   * getImageData and createImageData answer in unless told another.
   * `colorType` 'float16' makes it of half floats, which hold what lies outside
   * the space and is brighter than white; 'unorm8' is 8 bits a channel. In any
   * canvas but one of 8-bit sRGB, colours such as color(display-p3 1 0 0) are
   * painted as they are, and images keep the colours of their files. A window
   * shows it in 8-bit sRGB. toBlob and toDataURL write its space into the PNG,
   * and 16 bits for half floats; what is brighter than white is in it with
   * `toneMapping: {mode: 'extended'}`, else it is white.
   * @returns {{alpha:boolean, desynchronized:boolean, willReadFrequently:boolean, colorSpace:string, colorType:string, toneMapping:{mode:string}}}
   */
  getContextAttributes() {}

  /**
   * Draw a focus ring along the current path, or along `path`, if `element`
   * has the focus and is inside the canvas element.
   * @param {Path2D|Element} pathOrElement
   * @param {Element} [element] After a path
   */
  drawFocusIfNeeded(pathOrElement, element) {}

  /**
   * @param {number} sx
   * @param {number} sy
   * @param {number} sw
   * @param {number} sh
   * @param {{colorSpace?:'srgb'|'display-p3'|'srgb-linear'|'display-p3-linear', pixelFormat?:'rgba-unorm8'|'rgba-float16'}} [settings]
   *   The space to convert to, and whether `data` is a Uint8ClampedArray or a Float16Array (1 is full)
   * @returns {ImageData}
   */
  getImageData(sx, sy, sw, sh, settings) {}

  /**
   * Put pixels as they are, converted from the image data's `colorSpace`.
   * @param {ImageData} imageData
   * @param {number} dx
   * @param {number} dy
   * @param {number} [dirtyX]
   * @param {number} [dirtyY]
   * @param {number} [dirtyWidth]
   * @param {number} [dirtyHeight]
   */
  putImageData(imageData, dx, dy, dirtyX, dirtyY, dirtyWidth, dirtyHeight) {}

  /**
   * @param {(number|ImageData)} swOrImagedata
   * @param {number} [sh]
   * @param {{colorSpace?:string, pixelFormat?:string}} [settings] With a width and a height
   * @returns {ImageData}
   */
  createImageData(swOrImagedata, sh, settings) {}

  /**
   * @param {number} x0
   * @param {number} y0
   * @param {number} x1
   * @param {number} y1
   * @returns {CanvasGradient}
   */
  createLinearGradient(x0, y0, x1, y1) {}

  /**
   * @param {number} x0
   * @param {number} y0
   * @param {number} r0
   * @param {number} x1
   * @param {number} y1
   * @param {number} r1
   * @returns {CanvasGradient}
   */
  createRadialGradient(x0, y0, r0, x1, y1, r1) {}

  /**
   * A gradient about the point (x, y): its stops go once round it, clockwise
   * from `startAngle`, in radians from the right. TypeError for an argument
   * that is not finite.
   *
   * @param {number} startAngle
   * @param {number} x
   * @param {number} y
   * @returns {CanvasGradient}
   */
  createConicGradient(startAngle, x, y) {}

  /**
   * Make a pattern from an image: an HTMLImageElement / Image, an
   * HTMLCanvasElement, an HTMLVideoElement (its current frame) or an
   * ImageBitmap. `repetition` is 'repeat' (also for null or ''), 'repeat-x',
   * 'repeat-y' or 'no-repeat'; anything else throws SyntaxError. Answers null
   * for an image that has not finished loading (or a video with no frame);
   * throws InvalidStateError for a broken image, a closed ImageBitmap or a
   * canvas with zero width or height, and TypeError for anything else
   * (ImageData included, as in browsers - wrap it with createImageBitmap).
   *
   * @param {HTMLImageElement|HTMLCanvasElement|HTMLVideoElement|ImageBitmap} image
   * @param {string|null} repetition
   * @returns {CanvasPattern|null}
   */
  createPattern(image, repetition) {}

  /**
   * @param {string} text
   * @returns {TextMetrics}
   */
  measureText(text) {}

  /**
   * A list of odd length is put twice, and getLineDash() answers it so.
   * @param {Array<number>} segments
   */
  setLineDash(segments) {}

  /**
   * @returns {Array<number>}
   */
  getLineDash() {}

}

