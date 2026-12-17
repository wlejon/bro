/**
 * =============================================================================
 * bro.loopback - what the machine plays, as live chunks (system mix or one app)
 * =============================================================================
 *
 * The render side of capture, beside bro.mic: the whole system mix, one
 * application's audio (and the processes it started), or everything but one
 * application, delivered as bro.mic delivers the microphone: fixed-size
 * chunks, drained to `onChunk` on the main thread once per engine frame. It
 * runs alongside bro.mic (each has its own capture), at the device's own rate
 * unless `targetRate` asks for another, mono.
 *
 * Capture is broaudio's LoopbackCapture: WASAPI process loopback on Windows,
 * CoreAudio process taps on macOS 14.4+, PulseAudio monitors on Linux (the
 * system mix only). Where none is available `supported()` is false and
 * `start` throws. It asks the same `mic` grant as the microphone; taking the
 * grant back stops it and `onError` hears a PermissionRevoked Error.
 *
 * bro.listen opens the same sources for the speech stack (16 kHz, with its
 * models attached); bro.loopback is the full-rate stream for processing the
 * sound itself.
 *
 * @example
 *   // The system mix, 1024-sample chunks at the device's rate
 *   bro.loopback.start({
 *     samples: true,
 *     onChunk: (c) => process(c.samples, bro.loopback.rate()),
 *   });
 *
 * @example
 *   // One app's audio
 *   const app = bro.loopback.apps().find((a) => /chrome/i.test(a.name));
 *   if (app) bro.loopback.start({ source: { pid: app.pid }, samples: true, onChunk });
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * Which audio to capture: the system mix, or one application's.
 * @typedef {Object} LoopbackSource
 * @property {number} pid - An app's process id (bro.loopback.apps()).
 * @property {boolean} [exclude] - Everything except that app's audio (default false: only it).
 */

/**
 * @typedef {Object} LoopbackStartOptions
 * @property {('system'|LoopbackSource)} [source] - 'system' (the default) or { pid, exclude }.
 * @property {number} [chunkFrames] - Samples per chunk at the delivered rate (default 1024, at most 2^20).
 * @property {number} [targetRate] - Delivered rate in Hz; 0 (the default) is the device's own (see rate()).
 * @property {boolean} [samples] - Deliver each chunk's PCM in `samples` (default false: levels only).
 * @property {Function} [onChunk] - (chunk: MicChunk) => void on the main thread, as bro.mic's.
 * @property {Function} [onError] - (err: Error) => void when the grant is taken back while it runs.
 */

/**
 * @typedef {Object} LoopbackStats
 * @property {number} [framesDelivered] - Buffers the capture thread received.
 * @property {number} [samplesDelivered] - Samples the capture thread received.
 * @property {number} [rollingPeak] - Rolling peak level in [0, 1].
 * @property {number} [chunkCount] - Chunks published to the ring.
 * @property {number} [dropped] - Chunks lost to a main thread more than the ring behind.
 * @property {number} [chunkFrames] - Samples per chunk.
 * @property {number} [sampleRate] - The delivered rate in Hz.
 */

/**
 * An application playing audio now.
 * @typedef {Object} LoopbackApp
 * @property {number} pid
 * @property {string} name - Its executable's name ("chrome.exe").
 */

// ── Namespaces ───────────────────────────────────────────────────────────────

/**
 * Start capturing (stopping a capture already running). Throws when the
 * platform cannot capture what it plays, the grant is refused, the app is
 * gone, or the device refuses.
 * @param {LoopbackStartOptions} [opts]
 */
bro.loopback.start = function(opts) {};

/** Stop capturing; no onChunk runs after this returns. */
bro.loopback.stop = function() {};

/** @returns {boolean} Whether a capture is running. */
bro.loopback.isActive = function() {};

/** @returns {boolean} Whether this platform can capture what it plays. */
bro.loopback.supported = function() {};

/** @returns {number} The delivered sample rate in Hz while running, else 0. */
bro.loopback.rate = function() {};

/** @returns {Array<LoopbackApp>} Applications with an audio session now (may be empty). */
bro.loopback.apps = function() {};

/** @returns {LoopbackStats|null} The running capture's counters, or null. */
bro.loopback.stats = function() {};
