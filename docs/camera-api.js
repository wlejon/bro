/**
 * =============================================================================
 * bro.camera - Live Webcam Capture (SDL3 SDL_Camera) & Virtual Dataset Replay
 * =============================================================================
 *
 * Captures RGBA8 video frames from a hardware webcam via SDL3 (`live: true`),
 * or accepts pushed RGBA8 frames from open datasets / decoded video files
 * (`live: false` + `bro.camera.feed(...)`) so tracking pipelines run identically
 * headlessly and live.
 */

/**
 * @typedef {Object} CameraDeviceInfo
 * @property {number} id - Stable device id for `start({ deviceId })`.
 * @property {string} name - Human-readable camera name.
 * @property {string} position - `'front' | 'back' | 'unknown'`.
 */

/**
 * @typedef {Object} CameraStartOptions
 * @property {boolean} [live=true] - Open hardware camera (`true`) or virtual dataset feed (`false`).
 * @property {number} [deviceId=0] - Camera id from `devices()` (`0` = system default).
 * @property {number} [width=640] - Desired frame width.
 * @property {number} [height=480] - Desired frame height.
 * @property {number} [fps=30] - Desired frames per second.
 * @property {Function} [onFrame] - Callback `(frame: CameraFrame) => void` on the main thread.
 */

/**
 * @typedef {Object} CameraFrame
 * @property {number} index - Monotonic frame counter.
 * @property {number} width
 * @property {number} height
 * @property {number} timestampMs
 * @property {Uint8Array} data - Tightly packed RGBA8 pixels (`width * height * 4`).
 */

/**
 * @typedef {Object} CameraStats
 * @property {number} framesDelivered
 * @property {number} framesDropped
 * @property {number} width
 * @property {number} height
 * @property {boolean} live
 * @property {boolean} active
 * @property {string} deviceName
 */

/** @type {boolean} */
bro.camera.available = true;

/**
 * Enumerate available hardware cameras.
 * @returns {Array<CameraDeviceInfo>}
 */
bro.camera.devices = function() {};

/**
 * Start live camera capture or a virtual/open-dataset camera feed.
 * @param {CameraStartOptions} [opts]
 * @returns {boolean}
 */
bro.camera.start = function(opts) {};

/**
 * Stop camera capture and release the device.
 */
bro.camera.stop = function() {};

/**
 * @returns {boolean}
 */
bro.camera.isActive = function() {};

/**
 * Push an RGBA8 frame into a virtual (`live: false`) camera session.
 * @param {Uint8Array|Uint8ClampedArray} rgba
 * @param {number} width
 * @param {number} height
 * @param {number} [timestampMs=0]
 * @returns {boolean}
 */
bro.camera.feed = function(rgba, width, height, timestampMs) {};

/**
 * Return the most recent captured or fed frame, or null if none yet.
 * @returns {CameraFrame|null}
 */
bro.camera.latestFrame = function() {};

/**
 * Return current camera statistics.
 * @returns {CameraStats|null}
 */
bro.camera.stats = function() {};
