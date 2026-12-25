/**
 * =============================================================================
 * Video / VideoEncoder / GifEncoder / bro.media - Video Playback & Encoding
 * =============================================================================
 *
 * Media encoding and timeline analysis pipeline:
 *   - VideoEncoder: WebM or MP4 video (VP9 in software, AV1 in hardware or H.264) + Opus or AAC audio encoding
 *   - GifEncoder: Animated GIF89a export with median-cut quantization
 *   - bro.media: Audio waveform peak and thumbnail strip extraction
 *
 * Access (docs/apps.md, Permissions): the encoders write their `path`, and
 * bro.media.peaks / thumbnails / tags / probe read theirs (an http(s) URL needs `net`),
 * as `fs` would: outside the app's own folders that takes `files`. A refusal
 * is thrown before anything is opened, an Error with `code: 'EACCES'` and the
 * absolute `path`.
 *
 * @example
 *   // Encode WebM video from canvas
 *   const enc = new VideoEncoder({
 *     path: 'output.webm',
 *     width: 640,
 *     height: 480,
 *     fps: 30,
 *     quality: 'good'
 *   });
 *   enc.addCanvasFrame(canvas);
 *   enc.finish();
 *
 * @example
 *   // Extract waveform peaks
 *   const peaks = bro.media.peaks('audio.wav', { buckets: 2048 });
 *   console.log('Sample rate:', peaks.sampleRate, 'Duration:', peaks.duration);
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * WebM video and Opus audio encoder: VP9 on the CPU (libvpx, the default) or
 * AV1 on the GPU's hardware encoder (`codec: 'av1'`), or H.264 and AAC in an
 * .mp4, which every player takes (`codec: 'h264'`; docs/video-api.js).
 */
class VideoEncoder {

  /**
   *  Initializes a new VideoEncoder instance with config options.
   *
   * @param {Object} config
   */
  constructor(config) {}

  /**
   *  Configured video frame width.
   * @readonly
   * @type {number}
   */
  width;

  /**
   *  Configured video frame height.
   * @readonly
   * @type {number}
   */
  height;

  /**
   *  Number of encoded frames written to file.
   * @readonly
   * @type {number}
   */
  framesWritten;

  /**
   *  Last encoder error message.
   * @readonly
   * @type {string}
   */
  lastError;

  /**
   *  The video codec: 'vp9', 'av1' or 'h264' ('' for a sound-only file).
   * @readonly
   * @type {string}
   */
  codec;

  /**
   *  True for an HDR10 encoder (config `hdr`, codec 'av1'): 10-bit BT.2020
   *  PQ, the viewport rendered HDR while it is open. See video-api.js.
   * @readonly
   * @type {boolean}
   */
  hdr;

  /**
   *  What encodes the video: 'libvpx vp9 (software)', or the hardware
   *  encoder's own account of itself.
   * @readonly
   * @type {string}
   */
  backend;

  /**
   *  Push an RGBA frame buffer to encode.
   *
   * @param {Uint8Array} pixels
   * @param {number} [stride]
   */
  addFrameRGBA(pixels, stride) {}

  /**
   *  Snapshot and encode a canvas element frame.
   *
   * @param {Object} canvas
   */
  addCanvasFrame(canvas) {}

  /**
   *  Snapshot and encode full composited viewport frame. The readback is
   *  taken when the next frame is added (or at finish), not waited for now;
   *  with codec 'av1' or 'h264' the frame becomes NV12 on the GPU, or P010 with
   *  `hdr`. See video-api.js.
   */
  addViewportFrame() {}

  /**
   *  Push interleaved float32 PCM audio samples.
   *
   * @param {Float32Array} pcm
   */
  addAudioFramesPCM(pcm) {}

  /**
   *  Finalizes encoding and closes output file.
   */
  finish() {}

}

/**
 * Animated GIF89a encoder with per-frame 256-color palette quantization.
 */
class GifEncoder {

  /**
   *  Initializes a new GifEncoder instance with config options.
   *
   * @param {Object} config
   */
  constructor(config) {}

  /**
   *  Configured frame width.
   * @readonly
   * @type {number}
   */
  width;

  /**
   *  Configured frame height.
   * @readonly
   * @type {number}
   */
  height;

  /**
   *  Number of frames written.
   * @readonly
   * @type {number}
   */
  framesWritten;

  /**
   *  Last encoder error message.
   * @readonly
   * @type {string}
   */
  lastError;

  /**
   *  Push an RGBA frame buffer to encode.
   *
   * @param {Uint8Array} pixels
   * @param {number} [stride]
   */
  addFrameRGBA(pixels, stride) {}

  /**
   *  Snapshot and encode a canvas element frame.
   *
   * @param {Object} canvas
   */
  addCanvasFrame(canvas) {}

  /**
   *  Snapshot and encode full viewport frame.
   */
  addViewportFrame() {}

  /**
   *  Set delay for subsequent frame in centiseconds (1/100s).
   *
   * @param {number} delayCs
   */
  setNextFrameDelayCs(delayCs) {}

  /**
   *  Finalizes GIF encoding and writes trailer.
   */
  finish() {}

}

// ── Namespaces ───────────────────────────────────────────────────────────────

/**
 * Media file analysis and timeline diagnostics namespace.
 */
/**
 *  Whether media analysis subsystem is available.
 * @readonly
 * @type {boolean}
 */
bro.media.available;

/**
 *  Extract waveform min/max/rms peaks from audio/video file.
 *
 * @param {string} path
 * @param {{buckets?: number, from?: number, to?: number}} [options] - `buckets` defaults to 2048; `from`/`to` in seconds (0 = start/end)
 * @returns {{sampleRate: number, channels: number, duration: number, from: number, to: number, buckets: number, min: Float32Array, max: Float32Array, rms: Float32Array}|null}
 */
bro.media.peaks = function(path, options) {};

/**
 *  Extract thumbnail strip image from video file.
 *
 * @param {string} path
 * @param {{count?: number, height?: number, from?: number, to?: number}} [options] - `count` defaults to 24, `height` to 72; `from`/`to` in seconds
 * @returns {{width: number, height: number, count: number, rotation: number, times: Float64Array|Array<number>, data: Uint8ClampedArray}|null}
 */
bro.media.thumbnails = function(path, options) {};

/**
 *  Read a media file's tags, duration and audio format without decoding it: MP3, FLAC, Ogg,
 *  WAV, MP4/M4A and WebM/Matroska (see video-api.js for what each container gives).
 *
 * @param {string} path
 * @returns {{title: string, artist: string, album: string, albumArtist: string, track: number, trackTotal: number, disc: number, discTotal: number, year: number, genre: string, duration: number, sampleRate: number, channels: number, bitrate: number, codec: string, container: string, picture: {mime: string, bytes: Uint8Array}|null}|null}
 */
bro.media.tags = function(path) {};

/**
 *  What a container says of itself, with nothing decoded. `container` is what read it: 'webm'
 *  (Matroska too), 'mp4' (MOV too), 'sound' for files of sound alone, or a host's backend.
 *
 *  A track: `id`, `kind` ('video' or 'audio'), `codec` ('vp9', 'h264', 'opus' ..., '' for one that is
 *  not known, or is encrypted), `codecName` (the container's own name for it), `language`, `duration`
 *  in seconds, `encrypted`; and `sampleRate`, `channels`, or `width`, `height`, `frameRate`, `rotation`,
 *  `alpha`, `colour` ({primaries, transfer, matrix, fullRange}, in the numbers of ITU-T H.273, 2 for not
 *  said) and `hdr` ({maxLuminance, minLuminance, maxContentLight, maxAverageLight} in cd/m2, or null).
 *
 * @param {string} path
 * @returns {{container: string, duration: number, tracks: Array<Object>, chapters: Array<{start: number, end: number, title: string}>, tags: Array<{name: string, value: string}>}|null} null when nothing reads it
 */
bro.media.probe = function(path) {};

/**
 *  Check whether this build/platform can decode an audio MIME type or file extension.
 *
 * @param {string} type
 * @returns {''|'maybe'|'probably'}
 */
bro.media.canDecode = function(type) {};

/**
 * A video file's pictures by time, for an editor or a render: open once, then ask for the
 * picture showing at any time. Exact: `frameAt(t)` is the last picture whose timestamp is at or
 * before `t` (the first picture for a `t` before it, the last past the end). Reading forward
 * decodes on from the picture held; going back, or jumping more than two seconds ahead, seeks to
 * the keyframe before and decodes forward. A quarter-turned phone clip comes out upright, its
 * width and height swapped. Opened through the media backends: what a `<video>` plays (video-api.js), and anything a
 * host's registered backend reads. Reading a path outside the app's folders needs `files`.
 * Synchronous; one reader is used on one thread.
 *
 * @example
 * const clip = bro.media.openVideo('clips/take3.webm');
 * const buf = new Uint8Array(640 * 360 * 4);
 * for (let t = 0; t < clip.duration; t += 1 / 30) {
 *     const f = clip.frameAt(t, { width: 640, height: 360, into: buf });   // f.data === buf
 *     encoder.addFrameRGBA(f.data);
 * }
 *
 * @param {string} path
 * @returns {VideoReader} throws an Error saying why when no video track can be read
 */
bro.media.openVideo = function(path) {};

/**
 * A file's whole audio track as float PCM at its own rate: a video's sound (WebM/Opus here,
 * a host backend's codecs too) or an audio-only file (WAV, FLAC, MP3, Ogg). For an editor that
 * places a clip's sound beside its pictures. Synchronous, the whole track at once.
 *
 * @param {string} path
 * @returns {{sampleRate: number, channels: number, duration: number, samples: Float32Array}|null} samples interleaved; null when there is no audio this build reads
 */
bro.media.decodeAudio = function(path) {};

class VideoReader {
  /** The displayed width (after the turn), pixels. @readonly @type {number} */
  width;
  /** The displayed height, pixels. @readonly @type {number} */
  height;
  /** The video track's duration, seconds. @readonly @type {number} */
  duration;
  /** The container's average frame rate; 0 when it declares none. For display only. @readonly @type {number} */
  frameRate;
  /** Quarter turns applied to make it upright: 0, 90, 180 or 270. @readonly @type {number} */
  rotation;

  /**
   * The picture showing at `seconds`, as RGBA (top-down, opaque), scaled to `width` x `height`
   * (one of them alone keeps the aspect; neither is the displayed size). `into`: a Uint8Array of
   * exactly width * height * 4 to fill instead of a new one. `time` is the picture's own timestamp.
   *
   * @param {number} seconds
   * @param {{width?: number, height?: number, into?: Uint8Array}} [options]
   * @returns {{time: number, width: number, height: number, data: Uint8Array}|null} null when the file gives no picture
   */
  frameAt(seconds, options) {}
}


