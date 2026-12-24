/**
 * =============================================================================
 * bro.camera - Cameras
 * =============================================================================
 *
 * What is plugged in, what each can do, and its pictures with when each was
 * taken. Pictures are read on the camera's own thread as they arrive; the page
 * is told of the newest and reads as much of it as it needs, so a big picture
 * costs nothing until its pixels are asked for, and then only the rectangle.
 *
 * Opening a camera needs the `camera` permission (docs/apps.md). A virtual
 * camera, fed by the program, needs none and behaves the same, so what is built
 * on a camera can be tested without one.
 *
 *   const cam = await bro.camera.open({ width: 1920, height: 1080, fps: 60, exposure: 8 });
 *   ...
 *   const eye = cam.read({ x: 700, y: 400, width: 160, height: 100 });
 *   // eye.data: RGBA; eye.ageMs: how long ago it was taken
 *
 * An open camera stays open, its light on, until close() or the app ends.
 */

/**
 * @typedef {Object} CameraDevice
 * @property {string} id - The same each time it is plugged in there; for `open({ id })`.
 * @property {string} name
 */

/**
 * @typedef {Object} CameraMode
 * @property {number} width
 * @property {number} height
 * @property {number} fps
 * @property {string} wire - How it sends pictures: `'uncompressed' | 'mjpeg' | 'other'`.
 */

/**
 * The camera's own settings; one left out stays as it is. Closing the
 * camera puts back what was changed. macOS lets no program
 * set a value, only `'auto'`, and that only on some cameras (not a MacBook's own).
 * @typedef {Object} CameraSettings
 * @property {number|'auto'} [exposure] - Milliseconds. On automatic, a dim room makes for long
 *   exposures: blurred pictures, and fewer of them. A short one (8) with more light tracks best.
 * @property {number} [gain] - 0..1 over the camera's range.
 * @property {number|'auto'} [focus] - 0..1 over the camera's range.
 * @property {number|'auto'} [whiteBalance] - Kelvin.
 */

/**
 * With the settings of CameraSettings beside these. The nearest mode the camera
 * has is taken: the size first (larger before smaller), then the rate.
 * @typedef {Object} CameraOptions
 * @property {string} [id] - From `devices()`; without it, the first (real cameras are listed before virtual ones).
 * @property {number} [width=1920]
 * @property {number} [height=1080]
 * @property {number} [fps=60]
 * @property {number|'auto'} [exposure]
 * @property {number} [gain]
 * @property {number|'auto'} [focus]
 * @property {number|'auto'} [whiteBalance]
 * @property {function(CameraFrame): void} [onFrame] - Told of the newest picture, once a turn of
 *   the page at most; those between turns are passed over.
 * @property {function(Error): void} [onError] - The camera stopped (unplugged, taken by another
 *   program, or the permission taken back) and is closed.
 */

/**
 * @typedef {Object} CameraFrame
 * @property {number} index - Counts the pictures the camera delivered, from 0.
 * @property {number} takenMs - When the camera took it, on a steady clock with no fixed start:
 *   the difference of two is the time between them.
 * @property {number} ageMs - How long ago that was when this object was made.
 * @property {number} width
 * @property {number} height
 */

/**
 * @typedef {Object} CameraPixels
 * @property {number} index
 * @property {number} takenMs
 * @property {number} ageMs
 * @property {number} x - The rectangle read, clipped to the picture.
 * @property {number} y
 * @property {number} width
 * @property {number} height
 * @property {Uint8Array} data - RGBA, `width * height * 4`.
 */

/**
 * @typedef {Object} CameraStats
 * @property {number} frames - Delivered so far.
 * @property {number} late - Gaps longer than one and a half of the usual.
 * @property {number} fps - Measured over the last second or so.
 * @property {number} arrivalMs - From taken to here, smoothed.
 */

/**
 * The cameras plugged in.
 * @returns {Promise<Array<CameraDevice>>}
 */
bro.camera.devices = function() {};

/**
 * What a camera can do. Needs the `camera` permission.
 * @param {string} [id]
 * @returns {Promise<Array<CameraMode>>}
 */
bro.camera.modes = function(id) {};

/**
 * Open a camera. Rejects when there is none, another program has it, or the
 * user says no.
 * @param {CameraOptions} [options]
 * @returns {Promise<Camera>}
 */
bro.camera.open = function(options) {};

/**
 * A camera whose pictures come from `feed()`.
 * @param {{onFrame?: function(CameraFrame): void}} [options]
 * @returns {Camera}
 */
bro.camera.virtual = function(options) {};

/** An open camera, from `bro.camera.open()` or `bro.camera.virtual()`. */
class Camera {
  /** @type {string} */
  get id() {}

  /** @type {string} */
  get name() {}

  /** Still open. @type {boolean} */
  get active() {}

  /** The mode in use; null for a virtual camera. @type {CameraMode|null} */
  get mode() {}

  /** The newest picture, without its pixels; null before the first. @type {CameraFrame|null} */
  get frame() {}

  /**
   * The newest picture's pixels, or a rectangle of them. Null before the first
   * and once closed.
   * @param {{x?: number, y?: number, width?: number, height?: number}} [rect]
   * @returns {CameraPixels|null}
   */
  read(rect) {}

  /**
   * Change the camera's settings. False when it would not take one of them.
   * @param {CameraSettings} settings
   * @returns {boolean}
   */
  set(settings) {}

  /** Null for a virtual camera. @returns {CameraStats|null} */
  stats() {}

  /**
   * A virtual camera's next picture; `onFrame` has run when this returns.
   * @param {Uint8Array|Uint8ClampedArray} rgba
   * @param {number} width
   * @param {number} height
   * @param {number} [takenMs] - On the clock of `CameraFrame.takenMs`; without it, now.
   */
  feed(rgba, width, height, takenMs) {}

  /** Let the camera go. */
  close() {}
}
