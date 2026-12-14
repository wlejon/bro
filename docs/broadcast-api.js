/**
 * =============================================================================
 * bro.broadcast - Alpha-Capable Outbound Video Stream Publishing (PipeWire / OBS)
 * =============================================================================
 *
 * Publishes live RGBA8 frames to external streaming/compositing software
 * (native PipeWire `Video/Source` on Linux; virtual stats fallback when no
 * compositor daemon is present).
 */

/**
 * @typedef {Object} BroadcastStreamOptions
 * @property {string} [name='bro-vtuber'] - Stream/node name visible to OBS/PipeWire.
 * @property {number} [width=1280]
 * @property {number} [height=720]
 * @property {number} [fps=60]
 * @property {boolean} [alpha=true] - Advertise premultiplied RGBA alpha frames.
 */

/**
 * @typedef {Object} BroadcastStats
 * @property {string} backend - `'pipewire' | 'virtual' | 'spout-pending' | 'syphon-pending'`.
 * @property {string} streamName
 * @property {boolean} active
 * @property {boolean} connected - True while an external consumer (e.g. OBS) is streaming.
 * @property {number} nodeId - PipeWire node id when native PipeWire is active.
 * @property {number} framesPublished
 * @property {number} framesDropped
 * @property {number} width
 * @property {number} height
 */

class BroadcastStream {
  /** @readonly @type {boolean} */
  active;

  /**
   * Publish one tightly-packed RGBA8 frame.
   * @param {Uint8Array|Uint8ClampedArray} rgba
   * @param {number} width
   * @param {number} height
   * @returns {boolean}
   */
  pushFrame(rgba, width, height) {}

  /**
   * @returns {BroadcastStats|null}
   */
  stats() {}

  /**
   * Close and unregister the broadcast stream.
   */
  close() {}
}

/** @type {boolean} */
bro.broadcast.available = true;

/** @type {boolean} */
bro.broadcast.nativeAvailable = true;

/** @type {string} */
bro.broadcast.backend = 'pipewire';

/**
 * Create and start an outbound broadcast video stream.
 * @param {BroadcastStreamOptions} [opts]
 * @returns {BroadcastStream}
 */
bro.broadcast.createStream = function(opts) {};
