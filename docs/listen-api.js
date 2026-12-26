// ── Typedefs ─────────────────────────────────────────────────────────────────

/**
 * @type {(string|ListenSourceOptions)}
 */
// typedef (string|ListenSourceOptions) ListenSource;

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * @typedef {Object} ListenSourceOptions
 * @property {boolean} [mic]
 * @property {boolean} [system]
 * @property {number} [process]
 * @property {number} [pid]
 * @property {boolean} [exclude]
 * @property {number} [channel]
 */

/**
 * @typedef {Object} ListenRetentionInfo
 * @property {boolean} [active]
 * @property {boolean} [paused] - pause() was called, and resume() was not since.
 * @property {number} [seconds]
 * @property {number} [rate]
 * @property {number} [hop]
 * @property {number} [frameRate]
 * @property {number} [streamFrame]
 * @property {number} [heldFrames]
 * @property {number} [heldSeconds]
 */

/**
 * @typedef {Object} AudioApp
 * @property {number} [pid]
 * @property {string} [name]
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

class ListenStream {

  /**
   * @readonly
   * @type {number}
   */
  id;

  /**
   * @readonly
   * @type {string}
   */
  kind;

  /**
   * @readonly
   * @type {boolean}
   */
  valid;

  /**
   * @readonly
   * @type {WakeStreamView}
   */
  wake;

  /**
   * @readonly
   * @type {KwsStreamView}
   */
  kws;

  /**
   * @readonly
   * @type {SenseStreamView}
   */
  sense;

  /**
   * @readonly
   * @type {GestureStreamView}
   */
  gesture;

  /**
   * @param {number} [seconds=0]
   */
  retain(seconds) {}

  /**
   * @param {number} startFrame
   * @param {number} endFrame
   * @returns {Float32Array|null}
   */
  audio(startFrame, endFrame) {}

  /**
   * @returns {number}
   */
  frame() {}

  /**
   * @returns {ListenRetentionInfo}
   */
  info() {}

  /**
   * Stop recording and keep everything else: what listens to the stream, the
   * audio it retained and its frame count. The microphone closes when nothing
   * else listens to it. A paused stream takes no feed() either.
   */
  pause() {}

  /**
   * Record again; the frames go on from where they stopped. Throws when the
   * source cannot be opened, and the stream is still paused then.
   */
  resume() {}

  /**
   * @param {Float32Array} samples
   */
  feed(samples) {}

  /**
   * Null while the stream may run. When the user takes `mic` back while it
   * runs, the stream's capture is closed and this holds the reason (the
   * refusal's message, as a PermissionRevoked Error would carry it); the
   * stream delivers nothing more.
   * @readonly
   * @type {string|null}
   */
  revoked;

  close() {}

}

// ── Namespaces ───────────────────────────────────────────────────────────────

/**
 * @param {ListenSource} [source]
 * @returns {ListenStream}
 */
bro.listen.open = function(source) {};

/**
 * @returns {boolean}
 */
bro.listen.supported = function() {};

/**
 * @returns {Array<AudioApp>}
 */
bro.listen.apps = function() {};

/**
 * @param {number} [seconds=0]
 */
bro.listen.retain = function(seconds) {};

/**
 * @param {number} startFrame
 * @param {number} endFrame
 * @returns {Float32Array|null}
 */
bro.listen.audio = function(startFrame, endFrame) {};

/**
 * @returns {number}
 */
bro.listen.frame = function() {};

/**
 * @returns {ListenRetentionInfo}
 */
bro.listen.info = function() {};

/**
 * Pause the default microphone stream, which bro.sense, bro.kws, bro.wake and
 * bro.gesture listen to: ListenStream.pause().
 */
bro.listen.pause = function() {};

/**
 * Go on listening to the default microphone stream: ListenStream.resume().
 */
bro.listen.resume = function() {};

