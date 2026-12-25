/**
 * =============================================================================
 * bro.image - CPU Image Kernels, Codecs and Preprocessing
 * =============================================================================
 *
 * Plain typed-array in, plain typed-array out. Every kernel here is a C++ call
 * over whole buffers (broimage, surfaced through brokit + broimage's own
 * `_api`); JS never enters the per-pixel loop and an op is described by a small
 * struct - an enum name plus numbers - never by a JS callback.
 *
 * Everything is caller-allocated ("into"-style): you pass `dst`, nothing is
 * allocated inside the kernel, and buffers are meant to be reused across
 * frames. The two exceptions are the builders (`gradient`, `alloc`) and the
 * decoders, which necessarily hand back a fresh buffer.
 *
 * The GPU half of the namespace - `bro.image.gpu.colormap` / `fbm2D`,
 * brokernel kernels that draw to a 'kernel' canvas rather than filling a
 * typed array -
 * is documented separately in **docs/image-gpu-api.js**. It lives in bro, not
 * in broimage; it shares the namespace for ergonomics only (CPU `lookup` is
 * the GPU `colormap`, both eating a `bro.image.gradient()` LUT).
 *
 * TWO GENERATIONS OF NAMES. `bro.image` is one object assembled from several
 * installers, and the geometric / layout kernels are reachable under two name
 * sets that differ in their option contract:
 *
 *   explicitly typed   resizeU8 / cropU8 / padU8 / rotate90U8 / normalizeNchw /
 *                      u8NhwcToF32Nchw / nhwcToNchwF32 ...
 *                      uppercase N/C/H/W keys, `pad: [r,g,b,a]` arrays
 *   untyped            resize / crop / pad / rotate90 / normalize / u8ToF32 /
 *                      nhwcToNchw ...
 *                      lowercase n/c/h/w keys, padR/padG/padB/padA scalars
 *
 * Both are live and both are documented below. New code should prefer the
 * typed names: they say which element type they read, they reject a wrong
 * filter instead of silently falling back to bilinear, and they are what the
 * ML preprocessors in the stack call.
 *
 * ERRORS. A kernel trusts its dimensions (it touches w*h*channels elements
 * whatever the buffer holds), so the broimage kernels check every buffer
 * against what the kernel will read or write BEFORE running, and throw
 * instead of reading or writing out of bounds:
 *
 *   RangeError  a buffer too small for its dimensions: "<fn>: <name> is too
 *               small (needs N bytes, has M)". An image spans (h-1) rows of
 *               its stride plus one row of w*channels elements; rotate90's
 *               dst is checked at the rotated size for odd turns.
 *   RangeError  a row stride that is negative or shorter than
 *               width*channels bytes (0 = tightly packed).
 *   RangeError  a span past 2^31-1 bytes ("dimensions are too large"), and
 *               alloc() whose w*h*channels is too large.
 *   RangeError  a positional width / height / channels / count / N,C,H,W
 *               that is not a number in 1..2^31-1 (0, negative, NaN);
 *               encoders also require channels <= 4 and a quality or
 *               strideBytes in 0..2^31-1.
 *   RangeError  an integer option outside int32, or NaN ("<key> is out of
 *               range"). Integers are truncated toward zero.
 *   TypeError   a float kernel given anything but a Float32Array (another
 *               4-byte view such as Int32Array is refused, not reinterpreted);
 *               an encoder's pixels that are not a Uint8Array.
 *   TypeError   an option of the wrong type ("<key> must be a number" /
 *               "must be a string"). A missing or null key takes its default.
 *   TypeError   normalize's mean/std that are not an array or typed array,
 *               have fewer than C entries, or hold a non-number; an encoder's
 *               file path that is not a string; a non-number orient / alpha /
 *               gamma.
 *   Error       (code 'EACCES', `path` the absolute path) a path the app may
 *               not touch: a decoder / probe / frames entry point handed a
 *               path asks to read it, encodePngFile / encodeJpegFile /
 *               encodeImageFile ask to write it (docs/apps.md "Permissions"; outside the app's own
 *               places that needs the `files` grant). Named PermissionRevoked
 *               for a grant taken back. Nothing is read or written. Bytes
 *               never ask.
 *
 * Covered: the geometric kernels in both name sets (resize, crop, centerCrop,
 * flip, rotate90, pad, letterbox and the alpha-aware RGBA8 resizes), the
 * colour converters (rgbaToRgb ... hslToRgb, srgbToLinear / linearToSrgb,
 * applyGamma, whose `count` sizes both buffers), the layout shuffles
 * (normalize, u8ToF32 / f32ToU8, nhwcToNchw / nchwToNhwc, u8NhwcToF32Nchw /
 * f32NchwToU8Nhwc), applyExifOrientation and the PNG / JPEG encoders.
 *
 * @example
 *   // The colormap pipeline: build a LUT once, reduce, look up, blit.
 *   const lut = bro.image.gradient([
 *     [0.00,  10,  30,  80],
 *     [0.45, 230, 220, 150],
 *     [0.55, 100, 170,  90],
 *     [0.75, 250, 250, 250],
 *   ]);
 *   const field = bro.image.alloc(w, h, 1);          // once, reused
 *   const {min, max} = bro.image.reduce(field, 'minmax');
 *   bro.image.lookup(imgData.data, field, lut, {lo: min, hi: max});
 *   ctx.putImageData(imgData, 0, 0);
 */

// ── Classes: the DOM image element ───────────────────────────────────────────

/**
 * `Image` and `HTMLImageElement` are the same constructor under two names, as
 * on the web. `new Image()` makes a detached `<img>`.
 *
 * DECODING IS OFF THE PAGE THREAD. Assigning `src` reads the file's header and
 * returns (well under a millisecond, whatever the image's size): the natural
 * size is known at once, so layout gives the `<img>` its box straight away,
 * but `complete` stays false until a decoder thread has the pixels. Then
 * `decode()` resolves and `load` (or `error`) fires as a task. Await one of
 * them before drawing the image into a canvas or uploading it as a texture.
 *
 * A `src` is the page's subresource, answered from the app's grants without a
 * prompt (docs/apps.md, Permissions): a file in the user's home outside the
 * app's own folders needs `files`, and an http(s) URL needs `net`, as do CSS
 * url() images, @font-face and @import sources, `<video src>` and scripts or
 * stylesheets over http. Refused, the load fails (`error` fires) and nothing
 * is read or fetched.
 *
 *     const img = new Image();
 *     img.src = 'photos/big.jpg';
 *     await img.decode();
 *     ctx.drawImage(img, 0, 0);
 *
 * Decoded pictures are cached by source (a file by path, size and mtime; a
 * data: or blob: URL by its bytes), bounded by memory (512 MB), least recently used out first. The same `src` on
 * another element, or in a CSS `background-image`, reuses the picture: that
 * element is `complete` as soon as `src` is set (its `load` is still a task).
 *
 * bro-headless loads images as a window does: a frame settles the decodes
 * that have finished and paints the gap for the rest, so a script waits for
 * `load` (or `img.decode()`, or `perf.settle()`) before using an image. A
 * headless capture (screenshot, getPixel, frameImage) waits for the
 * pictures it paints.
 *
 * ORIENTATION. `image-orientation: from-image` (the initial value) turns a
 * photo with EXIF orientation upright: its natural size, its box and its
 * paint, in `<img>` and in CSS backgrounds alike. `image-orientation: none`
 * shows the stored pixels.
 *
 * SAMPLING. A scaled image is filtered (linear, mipmapped when it is scaled
 * down). `image-rendering: pixelated` or `crisp-edges` switches to
 * nearest-neighbour, for pixel art. A `<canvas>` drawImage follows the
 * context's `imageSmoothingEnabled` / `imageSmoothingQuality` instead.
 *
 * WHICH PICTURE. `srcset` (`1x`, `2x`, or `640w` with `sizes`) and the
 * `<source>`s of a `<picture>` (`srcset`, `sizes`, `media`, `type`, `width`,
 * `height`) are chosen from by the screen's density and the viewport: the least
 * density that fills the screen's pixels, else the most there is. A change to
 * any of them is acted on once, at the next microtask checkpoint, and the
 * choice is made again when the viewport changes; `src` alone begins at once.
 * `currentSrc` is the choice. A 2x picture's natural size is half its pixels.
 *
 *     <picture>
 *       <source media="(max-width: 600px)" srcset="narrow.avif">
 *       <img src="wide.png" srcset="wide.png 1x, wide@2x.png 2x">
 *     </picture>
 *
 * LAZY. `loading="lazy"` leaves an image unread until it is rendered within
 * 1250 px of the viewport, or `decode()` is called. One that waits is not
 * `complete`, and is not pending work to `perf.settle()`. Give it a size, or
 * the ones after it are all near.
 *
 * MAPS. With `usemap="#name"`, the pointer over the image is over the `<area>`
 * of that `<map>` it falls in: `shape` rect, circle, poly or default, `coords`
 * in CSS px of the image's content box. Events are the area's, and
 * `elementFromPoint` answers with it.
 */
class HTMLImageElement extends HTMLElement {

  /**
   * @param {number} [width] the `width` attribute
   * @param {number} [height] the `height` attribute
   */
  constructor(width, height) {}

  /**
   * Image source: a path resolved against the app dir and the engine mounts,
   * a `data:` URL, or a `URL.createObjectURL()` blob URL. Setting it loads it,
   * the same one again too; an empty one is an `error`.
   * @type {string}
   */
  src;

  /** Candidates, `url 2x` or `url 640w`, with commas between. @type {string} */
  srcset;

  /** The width it will have, for `w` candidates: `(max-width: 600px) 100vw, 50vw`. @type {string} */
  sizes;

  /** The source it shows, as a URL; "" before one is chosen. @readonly @type {string} */
  currentSrc;

  /** 'lazy' waits until it is near the viewport. @type {'eager'|'lazy'} */
  loading;

  /** `#name` of the `<map>` whose areas take the pointer. @type {string} */
  useMap;

  /**
   * The width it is drawn at (its content box, in CSS px) when it is
   * rendered; else the `width` attribute's, else its natural width. Setting it
   * writes the attribute.
   * @type {number}
   */
  width;

  /** As `width`. @type {number} */
  height;

  /** The picture's width in CSS px: its pixels over the density of its candidate. @readonly @type {number} */
  naturalWidth;

  /** @readonly @type {number} */
  naturalHeight;

  /**
   * True once the load settled: the pixels are decoded, or the image is
   * broken (then the natural size is 0); true too without a source. False
   * between a `src` assignment and the decode landing, unless the picture was
   * already cached.
   * @readonly
   * @type {boolean}
   */
  complete;

  /**
   * Stored and ignored - there is no network here, so there is no origin to
   * be cross. Defaults to `null`; three.js assigns it on every load.
   * @type {string|null}
   */
  crossOrigin;

  /**
   * The promise a loader awaits before touching the pixels: resolves when the
   * off-thread decode has landed (at once when the image is already
   * complete), rejects with an `EncodingError` DOMException when the image did not decode
   * or a newer `src` replaced the one it was waiting for.
   * @returns {Promise<void>}
   */
  decode() {}

  // `onload` / `onerror` / `addEventListener` / `removeEventListener` come
  // from HTMLElement and EventTarget; see brokit-api.js.
}

/** Alias: `Image === HTMLImageElement`. */
class Image extends HTMLImageElement {}

// ── Kernel verbs ─────────────────────────────────────────────────────────────
//
//   reduce     buffer -> scalar(s)        minmax / sum / mean / histogram
//   map        dst[i] = f(src[i])         affine / abs / log / sqrt / exp / pow
//   combine    dst[i] = f(a[i], b[i])     add / sub / mul / min / max / lerp / wsum
//   lookup     scalar field -> RGBA8      the colormap workhorse
//   stencil    dst[i] = sum(K * src[N])   single-channel convolution
//   stencilHwc  ... the same, per channel of an interleaved image
//   resample   change size                nearest / bilinear only
// Builders: gradient() (a LUT), alloc() (a sized typed array).

/**
 * Collapse a buffer to a scalar, a pair, or a histogram.
 *
 * `src` may be any scalar TypedArray; Float32Array is the SIMD hot path and
 * everything else goes through a scalar widening read.
 *
 * @param {ArrayBufferView} src
 * @param {'minmax'|'sum'|'mean'|'histogram'} op
 * @param {object} [params]
 * @param {number} [params.stride=1] visit every Nth element - a cheap
 *   approximate range for huge buffers. `mean` is the mean of the *visited*
 *   elements; `histogram` counts only the visited ones.
 * @param {number} [params.bins=256] histogram only; an integer in 1..2^24
 *   (16777216). RangeError outside it, or for NaN ("bins is out of range").
 * @param {number} [params.lo=0] histogram only; values outside [lo,hi) are
 *   dropped, and so are NaN samples (each is range-checked as a float before
 *   it becomes a bin index)
 * @param {number} [params.hi=1] histogram only; must be > lo (RangeError)
 * @returns {{min:number,max:number}|number|Uint32Array}
 *
 * @example
 *   bro.image.reduce(arr, 'minmax');                       // {min, max}
 *   bro.image.reduce(arr, 'minmax', {stride: 8});          // ~8x cheaper
 *   bro.image.reduce(arr, 'sum');                          // number
 *   bro.image.reduce(arr, 'histogram', {bins: 256, lo: 0, hi: 1});  // Uint32Array
 */
bro.image.reduce = function(src, op, params) {};

/**
 * Element-wise unary kernel, `dst[i] = f(src[i])`. Both buffers must be
 * Float32Array; `dst === src` is allowed.
 *
 * @param {Float32Array} dst
 * @param {Float32Array} src
 * @param {{op:string, a?:number, b?:number, clamp?:number[], exp?:number}} opSpec
 *
 * @example
 *   bro.image.map(dst, src, {op: 'affine', a: 2, b: 1});             // 2x + 1
 *   bro.image.map(dst, src, {op: 'affine', a: 1, b: 0, clamp: [0, 1]});
 *   bro.image.map(dst, src, {op: 'abs'});     // also 'log' 'sqrt' 'exp'
 *   bro.image.map(dst, src, {op: 'pow', exp: 2.2});
 */
bro.image.map = function(dst, src, opSpec) {};

/**
 * Element-wise binary kernel, `dst[i] = f(a[i], b[i])`. All three buffers must
 * be Float32Array; `a` and `b` must be the same length.
 *
 * @param {Float32Array} dst
 * @param {Float32Array} a
 * @param {Float32Array} b
 * @param {{op:string, t?:number, wa?:number, wb?:number}} opSpec
 *
 * @example
 *   bro.image.combine(dst, a, b, {op: 'add'});   // also sub/mul/min/max
 *   bro.image.combine(dst, a, b, {op: 'lerp', t: 0.5});       // (1-t)a + t*b
 *   bro.image.combine(dst, a, b, {op: 'wsum', wa: 2, wb: 1}); // 2a + b
 */
bro.image.combine = function(dst, a, b, opSpec) {};

/**
 * Map each scalar in `src` through a 1D RGBA8 LUT into `dst`.
 *
 * For each `src[i]`: `t = (src[i] - lo) / (hi - lo)`,
 * `idx = clamp(floor(t * (lutN - 1)))`, `dst[i*4 .. i*4+3] = lut[idx*4 ...]`.
 * A NaN sample maps to entry 0, as does an infinite one in 'wrap' mode (in
 * 'clamp' mode +-Infinity clamps to the last / first entry); no sample ever
 * indexes outside the LUT.
 *
 * `dst` must be a 1-byte-per-element array (Uint8Array / Uint8ClampedArray)
 * holding at least `4 * src.length` bytes - typically `imageData.data`. `lut`
 * is RGBA8, so `4 * K` bytes with `K >= 2`, usually from `gradient()`.
 *
 * @param {Uint8Array|Uint8ClampedArray} dst
 * @param {ArrayBufferView} src any scalar TypedArray; Float32Array is fastest
 * @param {Uint8Array} lut
 * @param {{lo:number, hi:number, edge?:'clamp'|'wrap'}} params `edge` defaults
 *   to 'clamp'; only the exact string 'wrap' selects the toroidal mode.
 *
 * @example
 *   bro.image.lookup(imgData.data, field, lut, {lo: 0, hi: 1});
 */
bro.image.lookup = function(dst, src, lut, params) {};

/**
 * Single-channel float32 convolution.
 *
 * `dst[y*W+x] = (sum over kernel of K[ky*kw+kx] * src[...]) / divisor + bias`.
 * Kernel `w` and `h` must be odd. `srcW`/`srcH` are required and both buffers
 * must hold `srcW * srcH` floats.
 *
 * @param {Float32Array} dst
 * @param {Float32Array} src
 * @param {{data:Float32Array, w:number, h:number}} kernel
 * @param {{srcW:number, srcH:number, edge?:'clamp'|'wrap'|'zero',
 *          divisor?:number, bias?:number}} params `edge` defaults to 'clamp';
 *   anything other than clamp/wrap/zero throws.
 *
 * @example
 *   const sobelX = {data: new Float32Array([-1,0,1,-2,0,2,-1,0,1]), w: 3, h: 3};
 *   bro.image.stencil(edges, src, sobelX, {srcW: w, srcH: h, edge: 'clamp'});
 *
 *   const blur = {data: new Float32Array(9).fill(1), w: 3, h: 3};
 *   bro.image.stencil(out, src, blur, {srcW: w, srcH: h, divisor: 9});
 */
bro.image.stencil = function(dst, src, kernel, params) {};

/**
 * The multi-channel companion to `stencil`: the same kernel applied to each
 * channel of an *interleaved* HWC float32 image, which is what a blur /
 * sharpen / edge pass on RGB(A) wants without deinterleaving first.
 *
 * @param {Float32Array} dst
 * @param {Float32Array} src
 * @param {{data:Float32Array, w:number, h:number}} kernel w/h odd
 * @param {{srcW:number, srcH:number, channels?:number,
 *          edge?:'clamp'|'wrap'|'zero', divisor?:number, bias?:number}} params
 *   `channels` defaults to 1. Both buffers need `srcW*srcH*channels` floats.
 */
bro.image.stencilHwc = function(dst, src, kernel, params) {};

/**
 * Resize an interleaved float32 image. Nearest and bilinear only - for the
 * full filter set (bicubic, lanczos3, area) use `resizeF32`.
 *
 * @param {Float32Array} dst
 * @param {Float32Array} src
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number,
 *          channels?:number, filter?:'nearest'|'bilinear'}} params
 *   `channels` defaults to 1, `filter` to 'bilinear'; any other filter throws.
 *
 * @example
 *   bro.image.resample(hi, lo, {srcW: 256, srcH: 160, dstW: 1280, dstH: 800,
 *                               channels: 1, filter: 'bilinear'});
 */
bro.image.resample = function(dst, src, params) {};

/**
 * Build a 1D RGBA8 LUT from linearly interpolated color stops.
 *
 * Each stop is `[t, r, g, b]` or `[t, r, g, b, a]`, `t` in [0,1] and the
 * components in [0,255]. A stop with no alpha is fully opaque. Positions
 * outside `[first.t, last.t]` clamp to the endpoints. At least two stops
 * (TypeError otherwise, and for a stop that is not an array of 4 or 5
 * numbers), at most 2^20 (1048576) stops (RangeError).
 *
 * @param {Array<Array<number>>} stops
 * @param {number} [n=256] LUT entry count, an integer in 2..2^24 (16777216):
 *   RangeError outside it. A fraction truncates; NaN reads as 0 and so is a
 *   RangeError.
 * @returns {Uint8Array} `4 * n` bytes
 *
 * @example
 *   const viridisish = bro.image.gradient([
 *     [0.00,  68,   1,  84],
 *     [0.50,  33, 145, 140],
 *     [1.00, 253, 231,  37],
 *   ]);
 *   // A hard threshold is just a LUT shape - `lookup` does not change:
 *   const thresh = bro.image.gradient([
 *     [0.0, 0, 0, 0], [0.5, 0, 0, 0],
 *     [0.5, 255, 255, 255], [1.0, 255, 255, 255],
 *   ]);
 */
bro.image.gradient = function(stops, n) {};

/**
 * Allocate a TypedArray of `w * h * channels` elements.
 *
 * @param {number} w
 * @param {number} h
 * @param {number} channels
 * @param {'float32'|'float64'|'uint8'|'uint8c'|'int16'|'int32'|'uint16'|'uint32'} [dtype='float32']
 *   'uint8c' is Uint8ClampedArray. An unknown dtype throws.
 * @returns {ArrayBufferView}
 *
 * @example
 *   const heightmap = bro.image.alloc(1024, 1024, 1);
 *   const rgba      = bro.image.alloc(w, h, 4, 'uint8c');
 */
bro.image.alloc = function(w, h, channels, dtype) {};

// ── Decode / probe / EXIF ────────────────────────────────────────────────────
//
// Each decoder takes EITHER a path string (used as given - resolve it first if
// you want app-relative) OR the encoded bytes as a TypedArray, and returns
// `{width, height, channels, pixels}`. A path asks to read the file and throws
// an EACCES Error when the app may not (see ERRORS above). Plain 8-bit RGBA decode is already
// covered by `new Image()`; these are the high-bit-depth, HDR and
// auto-oriented cases.
//
// Formats (broimage): PNG, JPEG, WebP, JPEG XL, GIF, BMP, TGA, PIC, HDR,
// ICO/CUR, TIFF, OpenEXR (the first part's colours; every part and channel
// through `readExr`), PSD and PSB (the merged picture; the layers through
// `readPsd`), PNM with PAM and PFM, QOI and DDS (BC1 to BC7 and plain pixels,
// the first picture) - and, in bro, SVG (rasterized at its intrinsic size: its
// width/height, else its viewBox), which bro registers with broimage so every
// entry point here reads it, in workers too. An animated GIF, PNG, WebP or JPEG XL
// gives its first frame here, and every frame through `decodeFrames` /
// `openFrames` below. TIFF (classic or BigTIFF) reads the first page:
// uncompressed, LZW, Deflate, PackBits or JPEG compression, with the
// horizontal or floating-point predictor; 1/2/4/8/16/32-bit unsigned,
// 8/16/32-bit signed or 32/64-bit float samples; bilevel, gray, RGB, RGBA
// (associated alpha is straightened), palette, CMYK, and YCbCr when
// JPEG-compressed; strips or tiles, chunky or planar, either byte order. Not
// read: old-style TIFF JPEG (compression 6), uncompressed YCbCr, CIELab, JPEG
// with alpha; 12-bit or arithmetic-coded JPEG; deep OpenEXR. A DNG gives the
// raw picture developed: levels, the camera's white balance and matrices,
// exposure and crop (Bayer or LinearRaw, 8 to 16 bits, plain or in lossless
// JPEG; any other DNG its first page). A JPEG or HEIC with an HDR gain map
// gives its plain picture, and through `decodeF32` the bright one, 1 being the
// plain picture's white. `<img>`, CSS images and createImageBitmap read the
// same set. An `<img>` or CSS image of an animation plays it (see "Animated
// images" below). AVIF and HEIC/HEIF go through broimage's own HEIF reader
// (see "HEIF: AVIF and HEIC" below).

// ── HEIF: AVIF and HEIC ──────────────────────────────────────────────────────
//
// broimage reads the HEIF container itself (ISO/IEC 23008-12, MIAF): the
// primary item, grids, alpha auxiliary images (premultiplied ones are
// straightened), clap crops, colr (nclx and ICC), Exif items and thumbnail
// items, so `probeDimensions`, `readExif`, `readExifOrientation` and
// `readHeifInfo` work on any HEIF, decoder or not. The coded pixels then go
// to a codec:
//
//   AVIF  dav1d, always built into bro (vcpkg); same on every
//         platform. 8, 10 and 12 bit; 4:2:0, 4:2:2, 4:4:4 and monochrome;
//         BT.601/709/2020 (and the other H.273 matrices, identity, YCgCo),
//         full or limited range, from the item's nclx (else the bitstream's).
//         Out comes 8-bit sRGB RGBA. An animated AVIF (avis) shows its first
//         frame; an AVIF with only a sequence track decodes that track's
//         first sample.
//   HEIC  the system's decoder only - bro carries no HEVC decoder. Windows:
//         WIC, which needs the HEVC Video Extensions from the Microsoft Store
//         (and the HEIF Image Extensions); macOS: ImageIO; Linux: the
//         system's libheif (libheif.so.1, with its libde265 HEVC decoder),
//         opened at run time when it is installed - never linked or
//         shipped; BROIMAGE_LIBHEIF names another library to open.
//         `decodeSupport` says which, and why not (on Linux without
//         libheif: install it).
//
// HDR: a PQ (transfer 16) or HLG (18) image is tone-mapped to SDR - linear
// light by the PQ EOTF (or HLG's inverse OETF plus a 1000-nit OOTF), SDR
// white at 203 nits, BT.2020 gamut converted to BT.709, highlights above 75 %
// rolled off (extended Reinhard on max(R,G,B)) up to the clli maximum (else
// 1000 nits), then sRGB-encoded. No HDR surface is produced. `readHeifInfo`'s
// `hdr` says the image was HDR.
//
// Orientation: a HEIF's turn is its irot/imir properties, NOT its Exif
// Orientation tag (which the spec says to ignore). `decode*` returns the
// stored pixels (after clap); `decodeOriented`, `<img>`, CSS images and
// createImageBitmap apply the transform; `readExifOrientation` and
// `readExif().orientation` report it as the equivalent 1..8 code. imir is
// read as the 2022 revision defines it (mode 0 flips top-to-bottom), as
// WIC, libavif and Chrome do.
//
// Limits: 65536 px a side, 2^28 pixels; a grid's tiles must cover its
// output. Not read: image sequences past their first frame, depth and other
// non-alpha auxiliary images, derived `iovl` overlays, gain maps outside
// `decodeF32` (the base SDR image shows), and HEVC tiles inside a grid where the system decoder
// takes the file whole (the system decodes the whole HEIC, grids included).

/**
 * Whether this bro can decode a type: 'probably' or ''. Takes a MIME type
 * ('image/avif', 'image/heic', 'image/png', ...) or an extension ('heic',
 * '.avif'). For HEIC it probes the system decoder (cached after the first
 * call).
 * @param {string} type
 * @returns {''|'probably'}
 * @example if (!bro.image.canDecode('image/heic')) hideHeicFromThePicker();
 */
bro.image.canDecode = function(type) {};

/**
 * `canDecode` with the reason: `{supported, reason}`. `reason` is '' when
 * supported, else what a decode of that type will report, e.g. "HEIC needs
 * the HEVC Video Extensions from the Microsoft Store (...)" on Windows or
 * "HEIC needs libheif (libheif.so.1), which is not installed: install
 * libheif from the system's packages (...)" on Linux.
 * @param {string} type MIME type or extension
 * @returns {{supported:boolean, reason:string}}
 */
bro.image.decodeSupport = function(type) {};

/**
 * A HEIF's container facts without decoding pixels (null if not HEIF).
 *   mime                 'image/avif' | 'image/heic' | 'image/heif'
 *   codec                the primary item's type: 'av01', 'hvc1', 'grid', ...
 *   majorBrand           ftyp major brand
 *   width, height        as displayed after clap, before irot/imir
 *   bitDepth, hasAlpha
 *   grid                 (gridRows, gridColumns when true)
 *   orientation          1..8 from irot/imir
 *   hasExif, hasIcc
 *   colorPrimaries, transferCharacteristics, matrixCoefficients, fullRange
 *                        H.273 codes (nclx, else the bitstream's)
 *   hdr                  PQ or HLG
 *   sequence             an image sequence (only its first frame decodes)
 *   thumbnails           [{width, height, codec}]
 * @param {string|ArrayBufferView} src path or encoded bytes
 * @returns {?Object}
 */
bro.image.readHeifInfo = function(src) {};

/**
 * A HEIF's own thumbnail item, decoded and upright: the smallest whose
 * shorter side is at least `minSide` (0: the largest). Null when it has no
 * usable thumbnail (decode the image instead).
 * @param {string|ArrayBufferView} src path or encoded bytes
 * @param {number} [minSide=0]
 * @returns {?{width:number,height:number,channels:number,pixels:Uint8Array}}
 */
bro.image.decodeThumbnail = function(src, minSide) {};

/**
 * Decode a 16-bit image - most importantly 16-bit PNG depth maps and masks,
 * which an 8-bit decode would quantize away. TIFF, JPEG XL, OpenEXR (as sRGB,
 * cut off at 1), PSD and PNM keep their precision here too.
 * @param {string|ArrayBufferView} src path or encoded bytes
 * @returns {{width:number,height:number,channels:number,pixels:Uint16Array}|null}
 *   null on failure.
 * @example const {width, height, pixels} = bro.image.decodeU16('depth16.png');
 */
bro.image.decodeU16 = function(src) {};

/**
 * Decode a float / HDR image: Radiance `.hdr`/`.pic`, OpenEXR, PFM, JPEG XL,
 * PSD, DDS (BC6H and float pixels), TIFF. RGBA in linear light, but for a
 * TIFF's floats, which are as stored.
 * @param {string|ArrayBufferView} src
 * @returns {{width:number,height:number,channels:number,pixels:Float32Array}|null}
 */
bro.image.decodeF32 = function(src) {};

/**
 * A GeoTIFF's (or any TIFF's) raster as native float values, e.g. metres of
 * an elevation model: classic TIFF or BigTIFF, stripped or tiled (a Cloud-
 * Optimized GeoTIFF reads straight), 1/2/4/8/16/32-bit unsigned, 8/16/32-bit
 * signed or 32/64-bit float samples (with the horizontal or floating-point
 * predictor), converted to float32. `window` decodes only that rectangle of
 * pixels (width/height 0: to the edge). Throws on what it cannot read.
 * @param {string|ArrayBufferView} src  a path or the file's bytes
 * @param {{x?:number,y?:number,width?:number,height?:number}} [window]
 * @returns {{width:number,height:number,channels:number,pixels:Float32Array,samples:Float32Array,info:object}}
 *   pixels (also as samples): width * height * channels, row 0 the top; info as readGeoTiffInfo's
 * @example // A Copernicus GLO-30 tile: 3600 x 3600 metres, its corner at (lon -112, lat 37)
 * const t = bro.image.decodeGeoTiff('Copernicus_DSM_COG_10_N36_00_W112_00_DEM.tif');
 * const [, , , lon0, lat0] = t.info.tiepoints;  // pixel (0, 0)'s corner
 */
bro.image.decodeGeoTiff = function(src, window) {};

/**
 * A GeoTIFF's layout and georeferencing without its pixels.
 * @param {string|ArrayBufferView} src
 * @returns {{width:number,height:number,channels:number,bitsPerSample:number,
 *   sampleFormat:number,tileWidth:number,tileHeight:number,isTiled:boolean,isBigTiff:boolean,
 *   pixelScale:number[],tiepoints:number[],modelTransform:number[]|null,noData:number|null,epsg:number|null}}
 *   sampleFormat 1 unsigned, 2 signed, 3 float; pixelScale (ModelPixelScale) and
 *   tiepoints (groups of 6: i, j, k, x, y, z) as the file has them; epsg the
 *   projected or geographic CRS code where its GeoKeys give one
 */
bro.image.readGeoTiffInfo = function(src) {};

/**
 * Decode to 8-bit RGBA with the EXIF orientation already applied, so phone
 * photos come out upright - the Orientation tag of a JPEG, a TIFF (its own
 * IFD0), a WebP or a PNG (eXIf); for a HEIF, its irot/imir. Never returns
 * null: a failed decode returns `width`/`height` 0, an empty `pixels` and
 * `error`, the reason (e.g. HEIC without a system decoder), so check them.
 * @param {string|ArrayBufferView} src
 * @returns {{width:number,height:number,channels:number,pixels:Uint8Array,error?:string}}
 */
bro.image.decodeOriented = function(src) {};

// ── Scaled decode ────────────────────────────────────────────────────────────
//
// A photo decoded for the size it will be shown at - a thumbnail, a viewer
// fitting a 24 MP photo to the screen - costs what that size needs, not what
// the file holds. JPEG decodes in broimage (SIMD; every JPEG decode
// in bro does, `<img>` and `decodeOriented` included), and its IDCT decodes
// at 1/8, 2/8 ... 8/8 of the stored size: `decodeScaled` takes the smallest
// of those that covers the box, then an area resize takes it to the box.
// When the box is no bigger than the camera's own thumbnail (a JPEG's EXIF
// one, usually 160 x 120; a HEIF's thumbnail item) that is used, and from a
// path only the head of the file is read.
//
// What it does not change: a JPEG's entropy-coded data is read serially
// whatever the scale, so a 1/8 decode of a 10 MB camera JPEG still costs
// ~50 ms of one core (full: ~75 ms; stb_image, before: ~100 ms). Many photos
// are fast by running in parallel - bro.thumb's pool spans the machine's
// cores - not by one decode being instant.
//
// Canon CR3 (RAW): never RAW-decoded. A CR3 carries a 160 x 120 THMB, a
// 1620 x 1080 PRVW and a full-size JPEG; `decodeScaled` takes the smallest
// that covers the box (a thumbnail or a screen-sized view reads only the
// file's first ~0.5 MB), `decodeOriented` / `<img>` the full-size one, and
// `readExif` its CMT1/CMT2/CMT4 blocks. Orientation is CMT1's.
//
//   numbers on halo (Ryzen AI Max+ 395), Canon R50 6000 x 4000 JPEGs, ms:
//     full decode 76 (stb 100) · 1/8 53 · 256 px thumbnail 55 (was 197)
//     2560 x 1440 screen fit 76 · EXIF thumbnail 0.1
//     CR3: 256 px from PRVW 3.7 · screen fit from the full-size JPEG 45
//     958-photo card, cold, bro.thumb 'large': 3.0 s (30 workers; 2 took 28 s)

/**
 * Decode for a box: upright (EXIF orientation applied), aspect kept, the
 * box's size and never larger than the image.
 *   width, height  the box in upright pixels; 0 leaves a side free; both 0 is
 *                  the image's own size
 *   fit            'contain' (default): the largest size inside the box -
 *                  a thumbnail, a photo fitted to a screen; 'cover': the
 *                  smallest size at least width x height
 *   embedded       (default true) let the camera's thumbnail stand in when it
 *                  is at least the target size
 * Returns decodeOriented's shape plus how it got there:
 *   path           'dct' (a JPEG at dctScale/8) | 'full' | 'exif-thumbnail' |
 *                  'heif-thumbnail' | 'raw-preview' (a CR3's embedded JPEG)
 *   dctScale       1..8
 *   sourceWidth, sourceHeight     the image's own upright size
 *   decodedWidth, decodedHeight   what the decoder produced before the resize
 * A failed decode is `width`/`height` 0 with `error`, as decodeOriented's.
 * @param {string|ArrayBufferView} src path or encoded bytes
 * @param {{width?:number,height?:number,fit?:'contain'|'cover',embedded?:boolean}} [opts]
 * @returns {{width:number,height:number,channels:number,pixels:Uint8Array,path:string,dctScale:number,
 *   sourceWidth:number,sourceHeight:number,decodedWidth:number,decodedHeight:number,error?:string}}
 * @example
 *   // A viewer's first paint at the window's size, the full photo only on zoom.
 *   const fit = bro.image.decodeScaled(path, { width: innerWidth * devicePixelRatio,
 *                                              height: innerHeight * devicePixelRatio });
 */
bro.image.decodeScaled = function(src, opts) {};

/**
 * The camera's own small thumbnail, decoded in well under a millisecond: a
 * JPEG's EXIF one (IFD1) or a CR3's THMB, upright by the photo's orientation
 * and cropped to the photo's aspect ratio (cameras pad a 3:2 photo's to 4:3
 * with black bars). From a path only the head of the file is read. For an
 * instant placeholder while the real decode runs. Null when there is none.
 * @param {string|ArrayBufferView} src path or encoded bytes
 * @returns {?{width:number,height:number,channels:number,pixels:Uint8Array}}
 */
bro.image.decodeExifThumbnail = function(src) {};

/**
 * Header-only probe: dimensions without decoding any pixels. Bytes only - no
 * path form.
 * @param {ArrayBufferView} bytes
 * @returns {{width:number,height:number,channels:number}|null}
 */
bro.image.probeDimensions = function(bytes) {};

// ── Animation frames ─────────────────────────────────────────────────────────
//
// An animated GIF, WebP or JPEG XL, frame by frame. Each frame comes out COMPOSED: the
// full canvas (`width` x `height`) as it shows at that frame, straight-alpha
// RGBA8, with the format's disposal, blending, transparency and (GIF) local
// palettes and interlace applied - what a viewer draws, not the raw patch.
// Any other image is an animation of one frame (`frameCount` 1).
//
//   frameCount  frames in one play-through, from the file's own structure
//   loopCount   how many times it plays; 0 = forever. GIF: no NETSCAPE2.0
//               extension plays once, a stored count n plays n + 1 times (as
//               browsers read it). WebP and JPEG XL: the count they store.
//   delay       a frame's delay in ms as stored (0 = unspecified). A player
//               should clamp tiny ones as browsers do - <img> shows a delay
//               of 10 ms or less for 100 ms.
//
// `decodeFrames` returns the whole animation at once, under a cap; use it for
// short animations. `openFrames` steps through one frame at a time and holds
// only the canvas it composes onto (plus, for a GIF frame that restores what
// was under it, that region), so a long or huge animation never has to be
// held as RGBA. Both take a path or the encoded bytes.

/**
 * Every frame of an animation (or the one frame of a still), stopping before
 * a frame that would pass `maxFrames` or `maxBytes` (RGBA bytes of the frames
 * returned) - `truncated` then says frames were left out. A frame that fails
 * to decode after the first ends the list there (also `truncated`).
 * @param {string|ArrayBufferView} src path or encoded bytes
 * @param {{maxFrames?:number, maxBytes?:number}} [options] 0 / absent: no cap
 * @returns {{width:number, height:number, frameCount:number, loopCount:number,
 *            truncated:boolean,
 *            frames:Array<{pixels:Uint8Array, delay:number, index:number}>}|null}
 *   null when nothing decodes the bytes.
 * @example
 *   // A sprite strip from a short GIF: every frame side by side.
 *   const anim = bro.image.decodeFrames('spinner.gif', { maxBytes: 64 << 20 });
 *   const strip = new Uint8Array(anim.width * anim.frames.length * anim.height * 4);
 *   anim.frames.forEach((f, i) => {
 *     for (let y = 0; y < anim.height; y++)
 *       strip.set(f.pixels.subarray(y * anim.width * 4, (y + 1) * anim.width * 4),
 *                 (y * anim.width * anim.frames.length + i * anim.width) * 4);
 *   });
 */
bro.image.decodeFrames = function(src, options) {};

/**
 * A frame decoder: the frames in order, one per `next()`, each composed onto
 * the canvas. It keeps a copy of the bytes and one canvas - never the frames
 * already returned - so stepping through a thousand-frame GIF costs one
 * frame's memory. `next()` returns null after the last frame (or on a frame
 * that does not decode); `reset()` goes back before the first; `close()`
 * frees it now rather than at collection.
 * @param {string|ArrayBufferView} src path or encoded bytes
 * @returns {{width:number, height:number, frameCount:number, loopCount:number,
 *            delays:number[], readonly index:number,
 *            next():({pixels:Uint8Array, delay:number, index:number}|null),
 *            reset():boolean, close():void}|null}
 *   null when nothing decodes the bytes. `delays` are every frame's stored
 *   delay, read from the headers before anything is decoded.
 * @example
 *   // Play an animation into a canvas, one frame decoded at a time.
 *   const dec = bro.image.openFrames(bytes);
 *   const ctx = canvas.getContext('2d');
 *   let plays = 0;
 *   function show() {
 *     let f = dec.next();
 *     if (!f) {
 *       if (dec.loopCount && ++plays >= dec.loopCount) return dec.close();
 *       dec.reset();
 *       f = dec.next();
 *     }
 *     ctx.putImageData(new ImageData(new Uint8ClampedArray(f.pixels.buffer), dec.width, dec.height), 0, 0);
 *     setTimeout(show, f.delay <= 10 ? 100 : f.delay);
 *   }
 *   show();
 * @example
 *   // Thumbnails of every 10th frame of a huge GIF, without holding it.
 *   const dec = bro.image.openFrames('/photos/huge.gif');
 *   const thumbs = [];
 *   for (let f; (f = dec.next()); ) {
 *     if (f.index % 10 !== 0) continue;
 *     const thumb = new Uint8Array(160 * 120 * 4);
 *     bro.image.resize(thumb, f.pixels, { srcW: dec.width, srcH: dec.height, dstW: 160, dstH: 120, channels: 4 });
 *     thumbs.push(thumb);
 *   }
 *   dec.close();
 */
bro.image.openFrames = function(src) {};

// ── Animated images in <img> and CSS ────────────────────────────────────────
//
// An <img> (or `new Image()`, or a CSS background / border-image) of an
// animated GIF, WebP or JPEG XL plays it, as browsers do:
//   - Frame 0 is the image: natural size is the canvas, `decode()`, `load`
//     and `complete` are about frame 0, and createImageBitmap(img or blob)
//     takes frame 0. Canvas drawImage and WebGL texImage2D of the <img> take
//     the frame showing now.
//   - The timeline starts when the image is first painted and runs on the
//     engine's clock: bro.time pause / timescale apply, and headless
//     advanceTime(ms) moves it deterministically. Each frame shows for its
//     delay (<= 10 ms shows for 100 ms); the loop count is honoured, after
//     which the last frame stays. Every element showing the same source
//     shares one timeline.
//   - Only an animation painted on screen asks for frames: off screen,
//     clipped out, display:none, detached or in a hidden window it requests
//     no repaints and decodes nothing, so an idle page costs nothing. Shown
//     again, it is on the frame its clock has reached.
//   - Frames are budgeted per animation at 32 MB of RGBA: one whose frames fit decodes them all once and keeps them; a
//     bigger one is streamed, decoded ahead on the image decoder threads in a
//     window of 2-8 frames within the budget. They count against the image
//     cache like any picture.

/**
 * Read the raw EXIF Orientation tag: 1 Normal, 2 FlipH, 3 Rotate180,
 * 4 FlipV, 5 Transpose, 6 Rotate90CW, 7 Transverse, 8 Rotate90CCW; 1 when
 * there is no tag (or no EXIF). JPEG, TIFF, WebP and PNG, as `readExif`; for
 * a HEIF (AVIF/HEIC) the code equivalent to its irot/imir, never its Exif tag.
 * @param {string|ArrayBufferView} src path or encoded bytes
 * @returns {number}
 */
bro.image.readExifOrientation = function(src) {};

/**
 * Read a photo's EXIF metadata without decoding pixels: from a JPEG (APP1
 * "Exif" segment), a TIFF (its IFD0 and the Exif / GPS sub-IFDs), a WebP
 * (RIFF `EXIF` chunk), a PNG (`eXIf` chunk) or a HEIF (its `Exif` item;
 * `orientation` is then the irot/imir transform, not the Exif tag).
 *
 * Returns null when the file carries no EXIF block. Otherwise an object
 * holding ONLY the fields the file has: a missing tag is an absent key (not
 * null, not 0), so test with `'iso' in exif` or `exif.iso !== undefined`.
 * An EXIF block with none of these tags is `{}`.
 *
 *   make, model            string   camera maker / model (IFD0)
 *   lensMake, lensModel    string   LensMake / LensModel
 *   exposureTime           number   seconds (0.004)
 *   exposureTimeText       string   as photographers write it: "1/250" below
 *                                   a quarter second or whenever 1/t is whole,
 *                                   else decimal seconds ("0.3", "2.5", "30")
 *   fNumber                number   2.8
 *   iso                    number   PhotographicSensitivity, else ISOSpeed
 *   focalLength            number   millimetres
 *   focalLength35mm        number   FocalLengthIn35mmFilm (absent when 0)
 *   dateTaken              string   DateTimeOriginal as ISO 8601,
 *                                   "2024-05-06T14:30:00", with
 *                                   SubSecTimeOriginal fractional seconds
 *                                   (".25") and OffsetTimeOriginal appended
 *                                   when present ("...14:30:00.25+02:00");
 *                                   without it the time is local to an unknown
 *                                   zone. Absent for the all-zero placeholder.
 *   offsetTime             string   OffsetTimeOriginal as stored ("+02:00")
 *   subSecTime             string   SubSecTimeOriginal as stored ("25")
 *   latitude, longitude    number   signed decimal degrees (south / west
 *                                   negative); each only with its N/S or
 *                                   E/W reference present
 *   altitude               number   metres, below sea level negative
 *   orientation            number   1..8, as readExifOrientation
 *
 * Strings are the stored ASCII with trailing NULs / spaces trimmed.
 *
 * @param {string|ArrayBufferView} src path or encoded bytes. A path reads a
 *   JPEG's or a Canon CR3's first 256 KB (a CR3's CMT1/CMT2/CMT4 blocks are
 *   its IFD0, Exif and GPS IFDs), any other file whole (a TIFF's directory, a
 *   WebP's EXIF chunk or a PNG's eXIf may follow the pixels).
 * @returns {?{make?:string, model?:string, lensMake?:string, lensModel?:string,
 *   exposureTime?:number, exposureTimeText?:string, fNumber?:number,
 *   iso?:number, focalLength?:number, focalLength35mm?:number,
 *   dateTaken?:string, offsetTime?:string, subSecTime?:string, latitude?:number,
 *   longitude?:number, altitude?:number, orientation?:number}}
 *
 * @example
 *   const bytes = new Uint8Array(await (await fetch('IMG_0412.jpg')).arrayBuffer());
 *   const exif = bro.image.readExif(bytes);
 *   if (exif) {
 *     caption.textContent = [exif.model, exif.lensModel,
 *       exif.exposureTimeText && exif.exposureTimeText + ' s',
 *       exif.fNumber && 'f/' + exif.fNumber,
 *       exif.iso && 'ISO ' + exif.iso].filter(Boolean).join(' · ');
 *     if ('latitude' in exif && 'longitude' in exif) pinOnMap(exif.latitude, exif.longitude);
 *     taken = exif.dateTaken ? new Date(exif.dateTaken) : null;  // local time when no offset
 *   }
 */
bro.image.readExif = function(src) {};

/**
 * Apply an orientation transform to an RGBA8 buffer. The transposing codes
 * swap width and height, which is why this returns a fresh buffer rather than
 * writing in place.
 * @param {Uint8Array} pixels RGBA8, at least `width*height*4` bytes
 * @param {number} width
 * @param {number} height
 * @param {number} orient 1..8, see `readExifOrientation`
 * @returns {{width:number,height:number,channels:number,pixels:Uint8Array}}
 */
bro.image.applyExifOrientation = function(pixels, width, height, orient) {};

// ── Encode / transcode ───────────────────────────────────────────────────────
//
// `pixels` is interleaved HWC. The *File variants write the file (path used as
// given) and return a boolean; the memory variants return the encoded bytes,
// or null on failure. A *File variant asks to write its path first and throws
// an EACCES Error, writing nothing, when the app may not (see ERRORS above).

/**
 * PNG, lossless. Pass either a numeric `strideBytes` or `{ strideBytes?, text? }`
 * where `text` is a `{ keyword: value }` map or array of `{ keyword, text }`
 * entries written as `tEXt` (7-bit ASCII) or `iTXt` (UTF-8) chunks right after IHDR.
 * @param {string} path
 * @param {ArrayBufferView} pixels
 * @param {number} width
 * @param {number} height
 * @param {number} channels
 * @param {number|{strideBytes?:number, text?:Object<string, string>|Array<{keyword:string, text:string}>}} [strideBytesOrOpts=0]
 * @returns {boolean} true
 * @throws {Error} `encodePngFile: could not write <path>` when the file cannot be written
 *   (its directory missing, no permission); the directory is not created
 */
bro.image.encodePngFile = function(path, pixels, width, height, channels, strideBytesOrOpts) {};

/**
 * PNG into memory. Accepts either a numeric `strideBytes` or `{ strideBytes?, text? }`
 * for embedding `tEXt`/`iTXt` metadata chunks (e.g. ComfyUI workflow JSON).
 * @param {ArrayBufferView} pixels
 * @param {number} width
 * @param {number} height
 * @param {number} channels
 * @param {number|{strideBytes?:number, text?:Object<string, string>|Array<{keyword:string, text:string}>}} [strideBytesOrOpts=0]
 * @returns {Uint8Array|null}
 */
bro.image.encodePng = function(pixels, width, height, channels, strideBytesOrOpts) {};

/**
 * Read a PNG's header and textual metadata (`tEXt`, `zTXt`, `iTXt`) from a file
 * path or in-memory bytes without decoding pixels. Returns `null` when the file
 * cannot be opened or is not a valid PNG.
 * @param {string|ArrayBufferView|ArrayBuffer} pathOrBytes
 * @returns {{width:number, height:number, bitDepth:number, colorType:number, text:Object<string, string>, entries:Array<{keyword:string, text:string}>}|null}
 */
bro.image.readPngInfo = function(pathOrBytes) {};

/**
 * JPEG, lossy. `channels` is 1 (gray) or 3 (RGB).
 * @param {number} [quality=90] 1..100
 * @returns {boolean} true
 * @throws {Error} `encodeJpegFile: could not write <path>`, as encodePngFile
 */
bro.image.encodeJpegFile = function(path, pixels, width, height, channels, quality) {};

/** JPEG into memory. @returns {Uint8Array|null} */
bro.image.encodeJpeg = function(pixels, width, height, channels, quality) {};

/**
 * A picture into memory in one of the formats beside PNG and JPEG. A
 * Uint8Array is 8 bits a sample, a Uint16Array 16, a Float32Array linear light.
 *   'jxl'                        8 or 16 bits, lossless; 1, 3 or 4 channels
 *   'tif', 'tiff'                8, 16 or float; 1 to 4 channels
 *   'exr'                        float, stored as halves; 1, 3 or 4 channels
 *   'hdr', 'pfm'                 float; 3 channels, or 4 whose last is dropped
 *                                (pfm: 1 as well)
 *   'pnm', 'ppm', 'pgm', 'pam'   8 or 16 bits; 1 to 4 channels
 *   'qoi'                        8 bits; 3 or 4 channels
 *   'bmp', 'tga'                 8 bits; 1, 3 or 4 channels
 *   'webp'                       8 bits, lossless; 1, 3 or 4 channels, sides to 16383
 * encodeSmall below writes lossy ones.
 * @param {Uint8Array|Uint16Array|Float32Array} pixels interleaved, tightly packed
 * @param {number} width
 * @param {number} height
 * @param {number} channels
 * @param {string} format
 * @returns {Uint8Array|null} null when the format does not take such pixels
 * @throws {TypeError} an unknown format
 * @example const jxl = bro.image.encodeImage(rgba, w, h, 4, 'jxl');
 */
bro.image.encodeImage = function(pixels, width, height, channels, format) {};

/**
 * As encodeImage, into a file. The format is the path's extension unless given.
 * @param {string} path
 * @param {Uint8Array|Uint16Array|Float32Array} pixels
 * @param {number} width
 * @param {number} height
 * @param {number} channels
 * @param {string} [format]
 * @returns {boolean} true
 * @throws {Error} the format does not take such pixels, or the file cannot be written
 */
bro.image.encodeImageFile = function(path, pixels, width, height, channels, format) {};

/**
 * A file that is to be small, for one that is kept: it takes longer to write
 * than encodePng, encodeJpeg and encodeImage do.
 *   'jpeg'   1 or 3 channels, or 4 whose last is dropped; quality 85 unless told
 *   'png'    1 to 4 channels, always lossless; a quality throws
 *   'webp'   1, 3 or 4 channels; lossless unless a quality is told
 *   'jxl'    the same
 * Alpha is always kept exactly. It runs on the calling thread.
 * @param {Uint8Array} pixels interleaved, tightly packed
 * @param {number} width
 * @param {number} height
 * @param {number} channels
 * @param {'jpeg'|'png'|'webp'|'jxl'} format
 * @param {{quality?:number, fullColour?:boolean}} [options] quality: 0 to 100, each
 *   format's own; fullColour: a JPEG's colour at full size, not at half each way
 * @returns {Uint8Array|null} null when the format does not take such pixels
 * @throws {TypeError} an unknown format
 * @example const webp = bro.image.encodeSmall(rgba, w, h, 4, 'webp', { quality: 80 });
 */
bro.image.encodeSmall = function(pixels, width, height, channels, format, options) {};

/**
 * An AVIF still, 8 or 10 bits a sample. It is slower to write than a JPEG or a
 * WebP; it runs on the calling thread and, for a picture over about 1000 pixels
 * a side, on others beside it. Alpha is stored where some pixel is not opaque.
 * @param {Uint8Array} pixels interleaved, tightly packed
 * @param {number} width
 * @param {number} height
 * @param {number} channels 1, 3 or 4
 * @param {{quality?:number, lossless?:boolean, depth?:8|10, fullColour?:boolean}} [options]
 *   quality: 0 to 100 (default 70); lossless: the same pixels back, whatever the
 *   quality; depth: 8 (default) or 10, which bands less; fullColour: colour at
 *   full size (4:4:4), not at half each way (4:2:0, the default)
 * @returns {Uint8Array}
 * @throws {TypeError} pixels of another type
 * @throws {RangeError} a size, channel count, quality or depth it does not take
 * @example const avif = bro.image.encodeAvif(rgba, w, h, 4, { quality: 60 });
 */
bro.image.encodeAvif = function(pixels, width, height, channels, options) {};

/**
 * The smallest file that looks as wanted: for each format the least quality
 * whose picture, read back, differs by no more than `seen`, weighed against the
 * lossless forms. `seen` is 0 for the same picture and about 1 for what can just
 * be seen in flat places; it is a measure of broimage's own, not fitted to
 * viewers' judgments and not comparable with other measures. It writes and reads
 * dozens of files and holds the calling thread meanwhile: use a worker.
 * @param {Uint8Array} pixels interleaved, tightly packed, 1 to 4 channels
 * @param {number} width
 * @param {number} height
 * @param {number} channels
 * @param {{seen?:number, formats?:Array<'jpeg'|'webp'|'jxl'|'png'>}} [options]
 *   seen: the most allowed (default 1), 0 for lossless only; formats: only these
 * @returns {Array<{format:string, quality:?number, fullColour:boolean, seen:number, bytes:Uint8Array}>}
 *   one a format, the smallest first; `quality` null without loss. No JPEG for
 *   a picture with alpha.
 * @example const [best] = bro.image.optimizeImage(rgba, w, h, 4, { seen: 1.5 });
 */
bro.image.optimizeImage = function(pixels, width, height, channels, options) {};

/**
 * An animation as animated PNG or WebP, lossless; of each frame only the part
 * that changed is stored. It takes what decodeFrames gives.
 * @param {{width:number, height:number, loopCount?:number,
 *   frames:Array<{pixels:Uint8Array, delay?:number}>}} animation pixels: RGBA of
 *   the whole canvas; delay in ms; loopCount: 0 (the default) for ever
 * @param {'png'|'webp'} [format='png']
 * @returns {Uint8Array}
 * @throws {TypeError} a frame of another size
 * @throws {RangeError} no frames, or sides too large for the format
 * @example
 *   // A GIF made into an animated WebP.
 *   const webp = bro.image.encodeAnimation(bro.image.decodeFrames('spinner.gif'), 'webp');
 */
bro.image.encodeAnimation = function(animation, format) {};

/**
 * Every part and channel of an OpenEXR file: scanline or tiled, compressions
 * none, RLE, ZIPS, ZIP, PIZ, PXR24, B44, B44A, DWAA, DWAB; not deep parts.
 * `x`, `y`, `width`, `height` are the data window. Every channel is as large
 * as its part, whatever its type, a subsampled one spread out. A mipmapped or
 * ripmapped part gives its full size; with `levels` every size is an entry, the
 * full one first, with `part`, the file's part it is of, and `levelX` and
 * `levelY`, how often it is halved across and down.
 * @param {string|ArrayBufferView} src path or encoded bytes
 * @param {{levels?:boolean}} [options]
 * @returns {?Array<{part?:number, levelX?:number, levelY?:number, name:string, x:number, y:number, width:number, height:number,
 *   display:{x:number,y:number,width:number,height:number}, compression:string,
 *   channels:Array<{name:string, type:'uint'|'half'|'float', data:Float32Array}>}>}
 *   null when it cannot be read
 * @example
 *   const [part] = bro.image.readExr('shot.exr');
 *   const depth = part.channels.find(c => c.name === 'Z')?.data;
 */
bro.image.readExr = function(src, options) {};

/**
 * An OpenEXR file of parts as readExr gives them. `compression` is 'none',
 * 'rle', 'zips' or 'zip' (the default), a channel's `type` 'half' unless told.
 * @param {Array<{name?:string, x?:number, y?:number, width:number, height:number,
 *   display?:{x:number,y:number,width:number,height:number}, compression?:string,
 *   channels:Array<{name:string, type?:string, data:Float32Array}>}>} parts
 * @param {{tile?:number}} [options] tile: a side in pixels, for tiled parts
 * @returns {Uint8Array}
 * @throws {Error} parts that cannot be written, and why
 */
bro.image.encodeExr = function(parts, options) {};

/**
 * A Photoshop file (PSD or PSB) and its layers, the lowest first. Pixels are
 * RGBA in the file's own depth: Uint8Array, Uint16Array or Float32Array. A
 * group is its 'group-end', then its layers, then 'group' or 'closed-group'.
 * @param {string|ArrayBufferView} src path or encoded bytes
 * @param {{pixels?:boolean}} [options] pixels: false gives names and places only
 * @returns {?{width:number, height:number, depth:number, pixels:?ArrayBufferView,
 *   layers:Array<{name:string, kind:'pixels'|'group'|'closed-group'|'group-end',
 *     x:number, y:number, width:number, height:number, blend:string, opacity:number,
 *     visible:boolean, clipped:boolean, pixels:?ArrayBufferView,
 *     mask:?{x:number, y:number, width:number, height:number, outside:number,
 *       enabled:boolean, pixels:?ArrayBufferView}}>}}
 *   null when it cannot be read; `pixels` is the merged picture
 * @example const names = bro.image.readPsd('poster.psd', { pixels: false }).layers.map(l => l.name);
 */
bro.image.readPsd = function(src, options) {};

/**
 * A Photoshop file of a document as readPsd gives it, 8 or 16 bits. Without
 * `pixels` the merged picture is made from the layers.
 * @param {{width:number, height:number, depth?:number, pixels?:ArrayBufferView, layers?:Array<object>}} document
 * @returns {Uint8Array}
 * @throws {Error} a document that cannot be written, and why
 */
bro.image.encodePsd = function(document) {};

/**
 * Transcode a KTX2 / Basis texture to a GPU format or to plain RGBA8, mips
 * included. Only present when broimage was built with KTX2 support; it throws
 * otherwise.
 *
 * @param {ArrayBufferView} bytes the .ktx2 file
 * @param {'rgba8'|'bc1'|'bc3'|'bc4'|'bc5'|'bc7'} [format='rgba8']
 * @returns {{width:number, height:number, hasAlpha:boolean, srgb:boolean,
 *            format:string, mips:Array<{width:number,height:number,data:Uint8Array}>}}
 */
bro.image.transcodeKTX2 = function(bytes, format) {};

// ── Geometric, explicitly typed ──────────────────────────────────────────────
//
// Filters: 'nearest' | 'bilinear' | 'bicubic' | 'lanczos3' | 'area'. Use
// 'area' for downscales (bilinear/bicubic alias badly at large reductions) and
// 'lanczos3' for quality upscales. These names *throw* on an unknown filter.
//
// The u8 ops take optional `srcStride` / `dstStride`: the byte distance between
// successive rows, 0 meaning tightly packed (`width * channels`). Non-zero
// strides let an op work on a sub-rectangle of a bigger buffer - a tile in an
// atlas, a slice of a video frame - without copying it out first.
//
// The resize sampling rule is center-pixel (`(i + 0.5) * src/dst - 0.5`),
// matching PyTorch `align_corners=False`, which is what CLIP / SAM / Qwen-VL
// preprocessors expect.

/**
 * Resize interleaved HWC uint8 (RGBA8 and friends).
 * @param {Uint8Array} dst
 * @param {Uint8Array} src
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number, channels?:number,
 *          filter?:string, srcStride?:number, dstStride?:number}} params
 *   `channels` defaults to 4.
 * @example
 *   bro.image.resizeU8(dst, src, {srcW: 512, srcH: 512, dstW: 224, dstH: 224,
 *                                 channels: 4, filter: 'area'});
 */
bro.image.resizeU8 = function(dst, src, params) {};

/**
 * Resize interleaved HWC float32 with the full filter set (`resample` is
 * nearest/bilinear only). No stride arguments - float resizes are tight.
 * @param {Float32Array} dst
 * @param {Float32Array} src
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number,
 *          channels?:number, filter?:string}} params `channels` defaults to 1.
 */
bro.image.resizeF32 = function(dst, src, params) {};

/**
 * Resize *planar* CHW float32 - the layout brolm / Qwen3.5-VL / brodiffusion
 * preprocessors work in.
 * @param {Float32Array} dst
 * @param {Float32Array} src
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number,
 *          channels?:number, filter?:string}} params
 */
bro.image.resizeChwF32 = function(dst, src, params) {};

/**
 * Letterbox HWC uint8: scale to fit preserving aspect, center, fill the rest
 * with `pad`, and report where the content landed.
 * @param {Uint8Array} dst
 * @param {Uint8Array} src
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number, channels?:number,
 *          pad?:number[], filter?:string}} params `pad` is `[r,g,b,a]` and
 *   defaults to opaque black `[0,0,0,255]`; `channels` defaults to 4.
 * @returns {{x:number,y:number,w:number,h:number}} content rect inside dst
 * @example
 *   const rect = bro.image.letterboxU8(dst, src, {
 *     srcW: iw, srcH: ih, dstW: 640, dstH: 640, channels: 3,
 *     pad: [114, 114, 114, 255], filter: 'area',
 *   });   // rect maps model-space boxes back to image space
 */
bro.image.letterboxU8 = function(dst, src, params) {};

/**
 * Constant-pad HWC uint8 with the source placed at `(offX, offY)`; source area
 * falling outside dst is clipped.
 * @param {Uint8Array} dst
 * @param {Uint8Array} src
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number, channels?:number,
 *          offX?:number, offY?:number, pad?:number[],
 *          srcStride?:number, dstStride?:number}} params `pad` is `[r,g,b,a]`,
 *   default opaque black.
 */
bro.image.padU8 = function(dst, src, params) {};

/**
 * Copy an `[x, y, w, h]` rect out of the source; out-of-range reads clamp to
 * the source edge rather than failing.
 * @param {Uint8Array} dst at least `w*h*channels` bytes
 * @param {Uint8Array} src
 * @param {{srcW:number, srcH:number, channels?:number, x?:number, y?:number,
 *          w:number, h:number, srcStride?:number, dstStride?:number}} params
 */
bro.image.cropU8 = function(dst, src, params) {};

/**
 * Crop a `cropW x cropH` rect from the middle of the source.
 * @param {{srcW:number, srcH:number, channels?:number, cropW:number,
 *          cropH:number, srcStride?:number, dstStride?:number}} params
 */
bro.image.centerCropU8 = function(dst, src, params) {};

/**
 * Mirror left to right.
 * @param {{w:number, h:number, channels?:number, srcStride?:number,
 *          dstStride?:number}} params
 */
bro.image.flipHorizontalU8 = function(dst, src, params) {};

/**
 * Mirror top to bottom.
 * @param {{w:number, h:number, channels?:number, srcStride?:number,
 *          dstStride?:number}} params
 */
bro.image.flipVerticalU8 = function(dst, src, params) {};

/**
 * Rotate by a multiple of 90 degrees. `turns` counts 90-degree CCW turns
 * (0..3, other values reduce mod 4) and the destination dimensions swap on an
 * odd count - size `dst` accordingly.
 * @param {{srcW:number, srcH:number, channels?:number, turns?:number,
 *          srcStride?:number, dstStride?:number}} params `turns` defaults to 1.
 */
bro.image.rotate90U8 = function(dst, src, params) {};

// ── Alignment: hold a subject still across frames ────────────────────────────
//
// How did the subject (or the scene) move between two frames? alignSimilarity
// answers with a similarity, scale, rotation and translation, refined to a
// fraction of a pixel from the pixels under a mask (coarse-to-fine
// Gauss-Newton on luma, with a gain and bias for an exposure change and Huber
// weights so a wing or a splash that changed does not pull it off). A coarse
// search of whole-pixel shifts first lets a rough start converge. Aligning a
// burst works frame to the frame before, each starting from the last step's
// motion, and the steps compose: a whole burst from its first frame drifts
// out of reach once the camera pans.
//
// It is CPU work over every masked pixel at every level: decode or resize to
// a crop of a few hundred px around the subject first (an 800 px square takes
// ~0.3-0.6 s, a 512 px one about a third of that), off the page's thread.
//
//   Canon R50 burst, scene around a bathing robin, 800 px crops of 1600 px:
//   consecutive frames NCC 0.87-0.97, all converged, rotation under 0.15 deg.

/**
 * Estimate the similarity mapping `ref` onto `mov`: a reference pixel centre p
 * lands in `mov` at c + scale * R(rotation) * (p - c) + (tx, ty), with c the
 * image centre (width / 2, height / 2). Same-size images, colour compared as luma.
 * @param {Uint8Array} ref
 * @param {Uint8Array} mov
 * @param {{width:number, height:number, channels?:number,
 *          mask?:Uint8Array, init?:{scale?:number, rotation?:number, tx?:number, ty?:number},
 *          levels?:number, search?:number, iterations?:number,
 *          similarity?:boolean, photometric?:boolean,
 *          refStride?:number, movStride?:number}} params
 *   channels  1, 3 or 4 (default 4)
 *   mask      width*height bytes, nonzero = use that reference pixel (default all)
 *   init      the starting estimate (default identity); a previous result works
 *   levels    pyramid levels below full size (default 4; stops at 24 px)
 *   search    whole-pixel shift search radius at the coarsest level (default 4;
 *             0 = none), so a start that is off by up to search * 2^levels px converges
 *   similarity  false: translation only (default true)
 *   photometric false: compare pixel values as they are (default true: fit gain, bias)
 * @returns {{scale:number, rotation:number, tx:number, ty:number,
 *            gain:number, bias:number, rms:number, ncc:number, coverage:number,
 *            iterations:number, converged:boolean, matrix:number[]}}
 *   rotation in radians (y down); gain/bias: mov * gain + bias ~ ref (luma 0..1);
 *   rms the residual after alignment, ncc the correlation under the mask (-1..1),
 *   coverage the share of the mask that landed inside `mov`; matrix the 2x3
 *   [a, b, c, d, e, f] of the mapping (x' = a x + b y + c, y' = d x + e y + f).
 *   A mask under 16 pixels returns `init` with converged false.
 * @example
 *   const r = bro.image.alignSimilarity(prevCrop, crop, { width: 512, height: 512, mask });
 *   if (r.converged && r.ncc > 0.8) cx += r.tx, cy += r.ty;
 */
bro.image.alignSimilarity = function(ref, mov, params) {};

/**
 * The 2x3 matrix of a similarity about (cx, cy), in alignSimilarity's form.
 * @param {{scale?:number, rotation?:number, tx?:number, ty?:number}} s
 * @param {number} cx
 * @param {number} cy
 * @returns {number[]} [a, b, c, d, e, f]
 */
bro.image.similarityMatrix = function(s, cx, cy) {};

/**
 * Affine warp: each destination pixel centre (x + 0.5, y + 0.5) maps through
 * `matrix` to a source position, sampled nearest, bilinear or bicubic
 * (Catmull-Rom); outside the source it takes `fill` (default zeros). To show
 * frame k with the subject where it was in the reference, warp frame k with
 * the reference -> frame-k matrix. No prefilter: resize first for a strong
 * reduction.
 * @param {Uint8Array} dst
 * @param {Uint8Array} src
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number, channels?:number,
 *          matrix:number[], filter?:'nearest'|'bilinear'|'bicubic', fill?:number[],
 *          srcStride?:number, dstStride?:number}} params
 */
bro.image.warpAffineU8 = function(dst, src, params) {};

// ── Sharpness: which frame of a burst is in focus ────────────────────────────
//
// Two focus measures over a region's luma, in one pass: the variance of the
// Laplacian (4-neighbour kernel) and Tenengrad (mean squared Sobel gradient).
// A blurred region, missed focus or motion, scores low on both; Tenengrad is a
// little less swayed by sensor noise. Both grow with contrast as well as with
// focus, so they rank frames of one subject (a burst) rather than compare
// unrelated photos; laplacianVar / lumaStd^2 takes the contrast out.
// Integer luma and integer sums: the same numbers on every machine and for
// any thread count. Measure at one scale throughout a comparison (the same
// decode size): detail per pixel changes with scale.
//
//   halo (Ryzen AI Max+ 395), RGBA, up to 8 threads: 6000 x 4000 ~10 ms,
//   3000 x 2000 ~3.5 ms, 1280 x 853 ~1 ms.

/**
 * Focus measures over `rect` (default the whole image) of an 8-bit image.
 * Only pixels whose 3 x 3 neighbourhood is inside the rect count; the rect is
 * clamped to the image, and an empty one (or one under 3 x 3) counts nothing
 * and returns zeros.
 * @param {Uint8Array|Uint8ClampedArray} src  HWC rows
 * @param {{width:number, height:number, channels?:number, stride?:number,
 *          rect?:{x:number, y:number, w:number, h:number}, threads?:number}} params
 *   channels  1 (luma), 2 (luma + alpha), 3 or 4 (default 4); colour is BT.601 luma
 *   stride    row pitch in bytes (default width * channels)
 *   threads   0 (default) = one under a megapixel of rect, else up to 8
 * @returns {{laplacianVar:number, tenengrad:number, lumaMean:number, lumaStd:number, pixels:number}}
 *   luma in 0..255 units; pixels = the count measured, (w - 2) * (h - 2)
 * @example
 *   // The sharpest frame of a burst, measured on the subject's box.
 *   const s = bro.image.sharpness(img.pixels, { width: img.width, height: img.height,
 *                                               channels: img.channels, rect: { x, y, w, h } });
 *   if (s.tenengrad > best.tenengrad) best = { path, ...s };
 */
bro.image.sharpness = function(src, params) {};

// ── Compare: how one image differs from another ──────────────────────────────
//
// The measured oracle for a change of look: a render against the one before
// it, overall and over a grid of cells, so a change is sized and placed (the
// sky's band, the horizon's, the ground's). Per channel the signed mean of
// b - a (brighter, bluer), the rms over every channel and the PSNR it makes,
// the largest difference, the share of pixels changed past `threshold`, and
// the SSIM of the luma (Wang et al. 2004; 8 x 8 windows stepped by 4): 1 for
// the same structure, falling as edges and texture move or blur, whatever
// the brightness does. Integer sums in one order: the same answer everywhere.
// CPU, a 1920 x 1080 RGBA pair in a few tens of milliseconds.

/**
 * @param {Uint8Array} a  the reference
 * @param {Uint8Array} b  the same size
 * @param {{width:number, height:number, channels?:number, strideA?:number, strideB?:number,
 *          rows?:number, cols?:number, threshold?:number}} params
 *   channels  1..4 (default 4); 1 and 2 are luma (+ alpha)
 *   rows, cols  the grid of cells (default 1 x 1; clamped to the image)
 *   threshold  a channel difference over this changes its pixel (default 8)
 * @returns {{mean:number[], rms:number, psnr:number, maxAbs:number, changed:number, ssim:number,
 *            cells:{x:number, y:number, w:number, h:number, mean:number[], rms:number, psnr:number,
 *                   maxAbs:number, changed:number, ssim:number}[]}}
 *   psnr in dB, Infinity when equal; changed 0..1; cells row-major.
 * @example
 *   // Before and after a lighting change, by bands down the frame.
 *   const A = bro.image.decodeOriented('before.png'), B = bro.image.decodeOriented('after.png');
 *   const d = bro.image.compare(A.pixels, B.pixels, { width: A.width, height: A.height, rows: 6 });
 *   d.cells.forEach((c) => console.log(c.y, c.mean.map((v) => v.toFixed(1)), c.ssim.toFixed(3)));
 */
bro.image.compare = function(a, b, params) {};

// ── Geometric, untyped names ─────────────────────────────────────────────────
//
// The same broimage kernels under the shorter names, with the same option keys
// except where noted. All of these are byte kernels (uint8 HWC) - the one
// exception is `resize`, which takes the float path when BOTH buffers are
// Float32Array and the byte path otherwise. They also differ from the *U8
// family in that an unrecognized `filter` silently falls back to bilinear
// instead of throwing.

/**
 * Resize. Float32Array dst+src take the float path (strides ignored);
 * anything else is treated as HWC bytes.
 * @param {ArrayBufferView} dst
 * @param {ArrayBufferView} src
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number, channels?:number,
 *          filter?:string, srcStride?:number, dstStride?:number}} params
 *   `channels` defaults to 4.
 */
bro.image.resize = function(dst, src, params) {};

/** Crop an `[x,y,w,h]` rect, uint8. Same keys as `cropU8`. */
bro.image.crop = function(dst, src, params) {};

/** Center-crop, uint8. Same keys as `centerCropU8`. */
bro.image.centerCrop = function(dst, src, params) {};

/** Mirror left to right, uint8. Same keys as `flipHorizontalU8`. */
bro.image.flipHorizontal = function(dst, src, params) {};

/** Mirror top to bottom, uint8. Same keys as `flipVerticalU8`. */
bro.image.flipVertical = function(dst, src, params) {};

/** Rotate 90-degree CCW turns, uint8. Same keys as `rotate90U8`. */
bro.image.rotate90 = function(dst, src, params) {};

/**
 * Constant-pad, uint8. Differs from `padU8`: the fill color is four scalar
 * keys rather than an array.
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number, channels?:number,
 *          offX?:number, offY?:number, padR?:number, padG?:number,
 *          padB?:number, padA?:number, srcStride?:number, dstStride?:number}} params
 *   `padR/G/B` default to 0 and `padA` to 255.
 */
bro.image.pad = function(dst, src, params) {};

// ── Alpha (RGBA8) ────────────────────────────────────────────────────────────
//
// Straight-alpha RGBA sampled directly bleeds the arbitrary RGB of fully
// transparent texels into the visible edge. Premultiply first and these ops do
// that for you.

/**
 * `R,G,B *= a/255`, in RGBA8. Pixel count comes from `src.byteLength / 4`.
 * @param {Uint8Array} dst
 * @param {Uint8Array} src
 */
bro.image.premultiplyAlpha = function(dst, src) {};

/** The inverse of `premultiplyAlpha`. */
bro.image.unpremultiplyAlpha = function(dst, src) {};

/**
 * Alpha-aware RGBA8 resize: premultiply, resize, unpremultiply. Use it for any
 * RGBA composite whose transparent regions carry arbitrary RGB - decoded PNGs,
 * sprite atlases, glyph alphas.
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number, filter?:string}} params
 *   Channels are fixed at 4.
 */
bro.image.resizeRgba8Alpha = function(dst, src, params) {};

/**
 * Alpha-aware RGBA8 letterbox. `pad` is written verbatim as straight RGBA and
 * defaults to fully transparent `[0,0,0,0]`.
 * @param {{srcW:number, srcH:number, dstW:number, dstH:number, pad?:number[],
 *          filter?:string}} params
 * @returns {{x:number,y:number,w:number,h:number}}
 */
bro.image.letterboxRgba8Alpha = function(dst, src, params) {};

// ── Color ────────────────────────────────────────────────────────────────────
//
// The uint8 channel converters take an explicit PIXEL COUNT as a third
// positional argument - it is required, not derived from the buffer length.
// The float ops take an explicit ELEMENT or PIXEL count for the same reason.
// `dst === src` is allowed on the float ops.

/**
 * RGBA8 to RGB8.
 * @param {Uint8Array} dst @param {Uint8Array} src @param {number} pixelCount
 */
bro.image.rgbaToRgb = function(dst, src, pixelCount) {};

/**
 * RGB8 to RGBA8.
 * @param {Uint8Array} dst @param {Uint8Array} src @param {number} pixelCount
 * @param {number} [alpha=255]
 */
bro.image.rgbToRgba = function(dst, src, pixelCount, alpha) {};

/** RGBA8 to gray8, Rec.601 luma. @param {number} pixelCount */
bro.image.rgbaToGray = function(dst, src, pixelCount) {};

/** RGB8 to gray8, Rec.601 luma. @param {number} pixelCount */
bro.image.rgbToGray = function(dst, src, pixelCount) {};

/**
 * sRGB to linear, IEC 61966-2-1 piecewise curve. Dispatches on the buffer
 * types: a Uint8Array src with a Float32Array dst takes the fused
 * byte-to-float path, otherwise both are float32.
 * @param {Float32Array} dst
 * @param {Float32Array|Uint8Array} src
 * @param {number} count element count (not pixels)
 */
bro.image.srgbToLinear = function(dst, src, count) {};

/**
 * Linear to sRGB. A Float32Array src with a Uint8Array dst takes the fused
 * float-to-byte path; otherwise both are float32.
 * @param {Float32Array|Uint8Array} dst
 * @param {Float32Array} src
 * @param {number} count element count
 */
bro.image.linearToSrgb = function(dst, src, count) {};

/**
 * uint8 sRGB to float32 linear in one pass - one float out per input byte.
 * Unlike `srgbToLinear`, the count is derived from the buffers.
 * @param {Float32Array} dst @param {Uint8Array} src
 */
bro.image.srgbToLinearU8ToF32 = function(dst, src) {};

/**
 * float32 linear to uint8 sRGB in one pass. Count derived from the buffers.
 * @param {Uint8Array} dst @param {Float32Array} src
 */
bro.image.linearF32ToSrgbU8 = function(dst, src) {};

/**
 * `dst = src ^ gamma` over a float32 buffer.
 * @param {Float32Array} dst @param {Float32Array} src
 * @param {number} count element count
 * @param {number} gamma
 */
bro.image.applyGamma = function(dst, src, count, gamma) {};

/**
 * RGB to HSV. Three floats per pixel, every component in [0,1] - hue is
 * normalized, multiply by 360 for degrees. `dst` may alias `src`.
 * @param {Float32Array} dst @param {Float32Array} src @param {number} pixelCount
 */
bro.image.rgbToHsv = function(dst, src, pixelCount) {};

/**
 * HSV to RGB. Hue wraps into [0,1); a NaN or infinite hue reads as 0 (red).
 * @param {number} pixelCount
 */
bro.image.hsvToRgb = function(dst, src, pixelCount) {};

/** RGB to HSL. @param {number} pixelCount */
bro.image.rgbToHsl = function(dst, src, pixelCount) {};

/** HSL to RGB. @param {number} pixelCount */
bro.image.hslToRgb = function(dst, src, pixelCount) {};

/**
 * Apply a row-major 3x3 color matrix to each pixel of an interleaved
 * RGB-or-RGBA float32 buffer: `[R' G' B']^T = M * [R G B]^T`. Alpha passes
 * through. Good for color-space conversions, saturation / hue rotation,
 * channel mixers. Pixel count is derived from `src` and `channels`.
 *
 * @param {Float32Array} dst
 * @param {Float32Array} src may alias dst
 * @param {{channels?:3|4, matrix:number[]}} params `channels` defaults to 3 and
 *   must be 3 or 4; `matrix` is 9 numbers and is required.
 *
 * @example
 *   // Desaturate to Rec.709 luma.
 *   const L = [0.2126, 0.7152, 0.0722];
 *   bro.image.applyColorMatrix3x3(out, rgb, {channels: 3, matrix: [...L, ...L, ...L]});
 */
bro.image.applyColorMatrix3x3 = function(dst, src, params) {};

/**
 * The 3x4 form, whose last column is a per-channel bias:
 * `[R' G' B']^T = M * [R G B 1]^T` - matrix-plus-offset pipelines such as
 * white balance or a rescale with a DC shift.
 * @param {{channels?:3|4, matrix:number[]}} params `matrix` is 12 numbers.
 */
bro.image.applyColorMatrix3x4 = function(dst, src, params) {};

// ── Layout: HWC <-> CHW, NHWC <-> NCHW ───────────────────────────────────────
//
// The shuffle every model preprocess does on the way into a Tensor. Typical
// scalings: [0,255] -> [0,1] is scale 1/255 bias 0; [0,255] -> [-1,1] is
// scale 2/255 bias -1. Going back out: [0,1] -> [0,255] is scale 255 bias 0;
// [-1,1] -> [0,255] is scale 127.5 bias 127.5.
//
// NOTE the two generations disagree on defaults. `u8NhwcToF32Nchw` and
// `f32NchwToU8Nhwc` both default `scale` to 1 - the old contract made the
// caller say what it wanted. The untyped `u8ToF32` defaults to 1/255 and
// `f32ToU8` to 255.

/**
 * Interleaved HWC to planar CHW, float32, single image.
 * @param {Float32Array} dst @param {Float32Array} src
 * @param {{width:number, height:number, channels:number}} params all required
 */
bro.image.hwcToChw = function(dst, src, params) {};

/** Planar CHW to interleaved HWC, float32. Same keys as `hwcToChw`. */
bro.image.chwToHwc = function(dst, src, params) {};

/**
 * Packed NHWC uint8 to planar NCHW float32, with `Y = src * scale + bias`.
 * @param {Float32Array} dst at least `N*C*H*W` floats
 * @param {Uint8Array} src
 * @param {{N?:number, H:number, W:number, C:number, scale?:number,
 *          bias?:number}} params uppercase keys; `N` defaults to 1, `scale` to
 *   1 and `bias` to 0.
 * @example
 *   bro.image.u8NhwcToF32Nchw(t, rgb, {H: 224, W: 224, C: 3, scale: 1 / 255});
 */
bro.image.u8NhwcToF32Nchw = function(dst, src, params) {};

/**
 * The inverse: planar NCHW float32 to packed NHWC uint8, with
 * `clamp(round(src*scale + bias), 0, 255)`. Turns a preprocessor or model
 * tensor back into something drawable.
 * @param {Uint8Array} dst at least `N*H*W*C` bytes
 * @param {Float32Array} src
 * @param {{N?:number, C:number, H:number, W:number, scale?:number,
 *          bias?:number}} params `scale` defaults to 1, `bias` to 0.
 */
bro.image.f32NchwToU8Nhwc = function(dst, src, params) {};

/**
 * Float32 NHWC to NCHW, no dtype change.
 * @param {{N?:number, H:number, W:number, C:number}} params uppercase keys
 */
bro.image.nhwcToNchwF32 = function(dst, src, params) {};

/**
 * Float32 NCHW to NHWC.
 * @param {{N?:number, C:number, H:number, W:number}} params
 */
bro.image.nchwToNhwcF32 = function(dst, src, params) {};

/**
 * Untyped spelling of `u8NhwcToF32Nchw`, with lowercase keys and a `scale`
 * that defaults to `1/255`.
 * @param {Float32Array} dst @param {Uint8Array} src
 * @param {{n?:number, h:number, w:number, c?:number, scale?:number,
 *          bias?:number}} params `n` defaults to 1, `c` to 3.
 */
bro.image.u8ToF32 = function(dst, src, params) {};

/**
 * Untyped spelling of `f32NchwToU8Nhwc`; `scale` defaults to `255`.
 * @param {Uint8Array} dst @param {Float32Array} src
 * @param {{n?:number, c?:number, h:number, w:number, scale?:number,
 *          bias?:number}} params
 */
bro.image.f32ToU8 = function(dst, src, params) {};

/**
 * Untyped spelling of `nhwcToNchwF32`, lowercase keys.
 * @param {{n?:number, h:number, w:number, c?:number}} params `c` defaults to 3.
 */
bro.image.nhwcToNchw = function(dst, src, params) {};

/**
 * Untyped spelling of `nchwToNhwcF32`, lowercase keys.
 * @param {{n?:number, c?:number, h:number, w:number}} params
 */
bro.image.nchwToNhwc = function(dst, src, params) {};

// ── Normalize ────────────────────────────────────────────────────────────────

/**
 * Per-channel `(x - mean[c]) / std[c]` over planar NCHW float32. `dst === src`
 * is fine, and `bro.image.presets` supplies the usual triples.
 *
 * @param {Float32Array} dst
 * @param {Float32Array} src
 * @param {{N?:number, C:number, H:number, W:number, mean:number[],
 *          std:number[]}} params `mean` and `std` are required and must each
 *   have `C` entries (a JS array or a Float32Array).
 *
 * @example
 *   bro.image.normalizeNchw(t, t, {C: 3, H: 224, W: 224,
 *     mean: bro.image.presets.clip.mean, std: bro.image.presets.clip.std});
 */
bro.image.normalizeNchw = function(dst, src, params) {};

/**
 * The same kernel with everything positional - the untyped spelling.
 * @param {Float32Array} Y
 * @param {Float32Array} X
 * @param {number[]|Float32Array} mean length C
 * @param {number[]|Float32Array} std length C
 * @param {number} N @param {number} C @param {number} H @param {number} W
 * @example bro.image.normalize(t, t, mean, std, 1, 3, 224, 224);
 */
bro.image.normalize = function(Y, X, mean, std, N, C, H, W) {};

/**
 * Preprocessing constants as `{mean: [3], std: [3]}` plain arrays, in RGB
 * order, meant to be applied *after* the `[0,255] -> [0,1]` scaling:
 *
 *   presets.clip       CLIP ViT-L/14 (openai/clip-vit-large-patch14)
 *   presets.imagenet   torchvision default
 *   presets.sam        Segment Anything - the same ImageNet stats, but the
 *                      upstream model also wants a pad to 1024x1024 afterwards
 *
 * @readonly
 * @type {{clip:{mean:number[],std:number[]},
 *         imagenet:{mean:number[],std:number[]},
 *         sam:{mean:number[],std:number[]}}}
 */
bro.image.presets;

// ── Tiling: feather window + weighted accumulate ─────────────────────────────
//
// Split a large image into overlapping tiles, run a local operator (a model, a
// filter) per tile, then glue the outputs back without seams. The seam is
// hidden by a feather window - a raised-cosine ramp across each overlapped
// edge. Each tile contributes `value * window` into `acc` and `window` into
// `wacc`; a final divide resolves the blend.

/**
 * Fill a single-channel feather window for a `tw x th` tile. Overlaps are in
 * pixels, per edge; an edge with overlap 0 keeps full weight right to the
 * boundary, which is what the tiles on the image border want.
 * @param {Float32Array} win `tw * th` floats
 * @param {{tw:number, th:number, ovL?:number, ovR?:number, ovT?:number,
 *          ovB?:number}} params
 */
bro.image.featherWindow = function(win, params) {};

/**
 * Scatter one tile into the full-size accumulators, weighted by `window`.
 * `acc` (`fullW*fullH*channels`) and `wacc` (`fullW*fullH`) must be zeroed
 * before the first tile and then reused across the whole pass.
 * @param {Float32Array} acc
 * @param {Float32Array} wacc
 * @param {Float32Array} tile `tw*th*channels`, interleaved HWC
 * @param {Float32Array} window `tw*th`
 * @param {{fullW:number, fullH:number, channels?:number, tw:number, th:number,
 *          dstX?:number, dstY?:number}} params
 */
bro.image.accumulateTile = function(acc, wacc, tile, window, params) {};

/**
 * Resolve the accumulators in place: `acc[i] /= max(wacc[i], eps)`. Pixels no
 * tile covered (weight 0) resolve to 0.
 * @param {Float32Array} acc
 * @param {Float32Array} wacc
 * @param {{nPixels:number, channels?:number, eps?:number}} params `eps`
 *   defaults to 1e-6.
 *
 * @example
 *   const win = bro.image.alloc(tw, th, 1);
 *   bro.image.featherWindow(win, {tw, th, ovL: 32, ovR: 32, ovT: 32, ovB: 32});
 *   for (const t of tiles) {
 *     runModelInto(tileOut, t);
 *     bro.image.accumulateTile(acc, wacc, tileOut, win,
 *       {fullW: W, fullH: H, channels: 3, tw, th, dstX: t.x, dstY: t.y});
 *   }
 *   bro.image.normalizeAccumulator(acc, wacc, {nPixels: W * H, channels: 3});
 */
bro.image.normalizeAccumulator = function(acc, wacc, params) {};

// ── Recipes ──────────────────────────────────────────────────────────────────
//
// Colormap a scalar field
// -----------------------
//   const lut = bro.image.gradient([[0,0,0,0],[1,255,255,255]]);
//   const {min, max} = bro.image.reduce(field, 'minmax');
//   bro.image.lookup(img.data, field, lut, {lo: min, hi: max});
//   ctx.putImageData(img, 0, 0);
//   // ...or skip the CPU entirely: see docs/image-gpu-api.js.
//
// Edge-detected colormap
// ----------------------
//   const sobelX = {data: new Float32Array([-1,0,1,-2,0,2,-1,0,1]), w: 3, h: 3};
//   bro.image.stencil(edges, src, sobelX, {srcW: w, srcH: h, edge: 'clamp'});
//   const {min, max} = bro.image.reduce(edges, 'minmax');
//   bro.image.lookup(img.data, edges, viridis, {lo: min, hi: max});
//
// Histogram equalization
// ----------------------
//   const hist  = bro.image.reduce(src, 'histogram', {bins: 256, lo, hi});
//   const eqLut = buildEqLut(hist);   // small JS routine, once per histogram
//   bro.image.lookup(img.data, src, eqLut, {lo, hi});
//
// Render low-res, upsample for display
// ------------------------------------
//   bro.image.resample(hi, lo, {srcW: 256, srcH: 160, dstW: 1280, dstH: 800,
//                               channels: 1, filter: 'bilinear'});
//
// CLIP-style model preprocess, decode to tensor
// ---------------------------------------------
//   const img = bro.image.decodeOriented('photo.jpg');
//   const rgba = bro.image.alloc(224, 224, 4, 'uint8');
//   bro.image.resizeU8(rgba, img.pixels, {srcW: img.width, srcH: img.height,
//     dstW: 224, dstH: 224, channels: 4, filter: 'area'});
//   const rgb = bro.image.alloc(224, 224, 3, 'uint8');
//   bro.image.rgbaToRgb(rgb, rgba, 224 * 224);
//   const t = bro.image.alloc(224 * 224, 3, 1);            // NCHW float32
//   bro.image.u8NhwcToF32Nchw(t, rgb, {H: 224, W: 224, C: 3, scale: 1 / 255});
//   bro.image.normalizeNchw(t, t, {C: 3, H: 224, W: 224,
//     mean: bro.image.presets.clip.mean, std: bro.image.presets.clip.std});
//
// Save a canvas-shaped buffer to disk
// -----------------------------------
//   bro.image.encodePngFile(bro.resolvePath('out.png'), imgData.data, w, h, 4);
