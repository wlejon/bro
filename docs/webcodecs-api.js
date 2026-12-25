/**
 * =============================================================================
 * WebCodecs API Reference - Frames, samples and chunks through codecs
 * =============================================================================
 *
 * The web's WebCodecs, in pages and Workers: VideoEncoder, VideoDecoder,
 * AudioEncoder, AudioDecoder, ImageDecoder, VideoFrame, AudioData,
 * EncodedVideoChunk, EncodedAudioChunk, VideoColorSpace. Times are in
 * microseconds. Each codec runs on a thread of its own.
 *
 * What there is a codec for (`isConfigSupported()` says it of this machine):
 *   - VideoEncoder: 'vp8' and VP9 profile 0 ('vp09.00.10.08'), in software
 *   - VideoDecoder: those, and AV1, H.264 and H.265 where the machine has a
 *     decoder. H.264 and H.265 need the container's `description` (avcC, hvcC).
 *   - AudioEncoder: 'opus', in one or two channels and packets of 20 ms
 *   - AudioDecoder: 'opus', and 'mp4a.40.*' with its `description`
 *   - ImageDecoder: PNG, JPEG, GIF, WebP, AVIF, BMP
 *
 * Every encoder and decoder has `state` ('unconfigured', 'configured',
 * 'closed'), `configure(config)`, `flush()`, `reset()`, `close()`, the static
 * `isConfigSupported(config)`, and a `dequeue` event for when the number of
 * chunks or frames waiting (`encodeQueueSize`, `decodeQueueSize`) went down. A
 * codec that fails calls `error` with a DOMException and is closed.
 *
 * `VideoEncoder` is two things in bro. With an `output` callback it is the one
 * here; with a `path` it writes a WebM file by itself (docs/video-api.js). To
 * record a canvas into a file, that or MediaRecorder
 * (docs/media-recorder-api.js) is less work.
 *
 * VideoFrames and AudioDatas cannot be posted to or from a Worker; the bytes
 * of one, or a chunk's, can.
 *
 * @example
 *   // --- Encode what a canvas shows ---------------------------------------------
 *   const encoder = new VideoEncoder({
 *     output: (chunk, metadata) => {
 *       if (metadata.decoderConfig) send(metadata.decoderConfig);
 *       const bytes = new Uint8Array(chunk.byteLength);
 *       chunk.copyTo(bytes);
 *       send({ type: chunk.type, timestamp: chunk.timestamp, bytes });
 *     },
 *     error: (e) => console.error(e),
 *   });
 *   encoder.configure({ codec: 'vp8', width: 1280, height: 720, bitrate: 4e6, latencyMode: 'realtime' });
 *   const frame = new VideoFrame(canvas, { timestamp: performance.now() * 1000 });
 *   encoder.encode(frame, { keyFrame: false });
 *   frame.close();
 *   await encoder.flush();
 *
 * @example
 *   // --- The frames of an animated image ----------------------------------------
 *   const images = new ImageDecoder({ type: 'image/gif', data: await (await fetch('a.gif')).arrayBuffer() });
 *   await images.tracks.ready;
 *   for (let i = 0; i < images.tracks.selectedTrack.frameCount; i++) {
 *     const { image } = await images.decode({ frameIndex: i });
 *     ctx.drawImage(image, 0, 0);
 *     image.close();
 *   }
 */

/**
 * A picture with a time. It is taken where an image is: `drawImage`,
 * `createPattern`, `createImageBitmap`, `texImage2D`, `encoder.encode`. Close
 * it when done, for its memory is large.
 */
class VideoFrame {

  /**
   * @param {(HTMLCanvasElement|OffscreenCanvas|HTMLImageElement|HTMLVideoElement|ImageBitmap|VideoFrame|ArrayBuffer|ArrayBufferView)} source
   * @param {Object} [init]
   * @param {number} [init.timestamp] Needed but for a video or a VideoFrame
   * @param {number} [init.duration]
   * @param {string} [init.alpha] 'keep' or 'discard'
   * @param {Object} [init.visibleRect] x, y, width, height
   * @param {number} [init.displayWidth]
   * @param {number} [init.displayHeight]
   * @param {string} [init.format] Of bytes: 'I420', 'I420A', 'NV12', 'RGBA', 'RGBX', 'BGRA' or 'BGRX'
   * @param {number} [init.codedWidth] Of bytes
   * @param {number} [init.codedHeight] Of bytes
   * @param {Array<{offset: number, stride: number}>} [init.layout] Of bytes
   *   whose planes are not one after another
   * @param {Object} [init.colorSpace] Of bytes
   */
  constructor(source, init) {}

  /**
   * null once it is closed.
   * @readonly
   * @type {string|null}
   */
  format;

  /**
   * @readonly
   * @type {number}
   */
  codedWidth;

  /**
   * @readonly
   * @type {number}
   */
  codedHeight;

  /**
   * @readonly
   * @type {DOMRect|null}
   */
  codedRect;

  /**
   * @readonly
   * @type {DOMRect|null}
   */
  visibleRect;

  /**
   * @readonly
   * @type {number}
   */
  displayWidth;

  /**
   * @readonly
   * @type {number}
   */
  displayHeight;

  /**
   * @readonly
   * @type {number}
   */
  timestamp;

  /**
   * @readonly
   * @type {number|null}
   */
  duration;

  /**
   * @readonly
   * @type {VideoColorSpace}
   */
  colorSpace;

  /**
   * @param {Object} [options] As copyTo's
   * @returns {number} The bytes copyTo needs.
   */
  allocationSize(options) {}

  /**
   * @param {(ArrayBuffer|ArrayBufferView)} destination
   * @param {Object} [options]
   * @param {Object} [options.rect] The part to copy; left out, visibleRect
   * @param {Array<{offset: number, stride: number}>} [options.layout]
   * @param {string} [options.format] Its own, or 'RGBA', 'RGBX', 'BGRA', 'BGRX'
   * @returns {Promise<Array<{offset: number, stride: number}>>} Where each plane is.
   */
  copyTo(destination, options) {}

  /**
   * @returns {VideoFrame} Another of the same pixels, closed on its own.
   */
  clone() {}

  close() {}

}

/**
 * The colours of a frame: `primaries`, `transfer`, `matrix`, `fullRange`, each
 * null where it is not said.
 */
class VideoColorSpace {

  /**
   * @param {{primaries?: string, transfer?: string, matrix?: string, fullRange?: boolean}} [init]
   */
  constructor(init) {}

  /**
   * @returns {Object}
   */
  toJSON() {}

}

/**
 * Samples with a time. Formats: 'u8', 's16', 's32', 'f32', whose channels are
 * interleaved, and the same with '-planar', one channel after another.
 */
class AudioData {

  /**
   * @param {Object} init
   * @param {string} init.format
   * @param {number} init.sampleRate
   * @param {number} init.numberOfFrames
   * @param {number} init.numberOfChannels
   * @param {number} init.timestamp
   * @param {(ArrayBuffer|ArrayBufferView)} init.data
   */
  constructor(init) {}

  /**
   * null once it is closed.
   * @readonly
   * @type {string|null}
   */
  format;

  /**
   * @readonly
   * @type {number}
   */
  sampleRate;

  /**
   * @readonly
   * @type {number}
   */
  numberOfFrames;

  /**
   * @readonly
   * @type {number}
   */
  numberOfChannels;

  /**
   * @readonly
   * @type {number}
   */
  timestamp;

  /**
   * @readonly
   * @type {number}
   */
  duration;

  /**
   * @param {Object} options As copyTo's
   * @returns {number}
   */
  allocationSize(options) {}

  /**
   * @param {(ArrayBuffer|ArrayBufferView)} destination
   * @param {Object} options
   * @param {number} options.planeIndex The channel, of a planar format; else 0
   * @param {number} [options.frameOffset]
   * @param {number} [options.frameCount]
   * @param {string} [options.format] Any of the formats; left out, its own
   */
  copyTo(destination, options) {}

  /**
   * @returns {AudioData}
   */
  clone() {}

  close() {}

}

/**
 * A piece of coded video. EncodedAudioChunk is the same of sound.
 */
class EncodedVideoChunk {

  /**
   * @param {{type: string, timestamp: number, duration?: number, data: (ArrayBuffer|ArrayBufferView)}} init
   *   type: 'key' or 'delta'
   */
  constructor(init) {}

  /**
   * @readonly
   * @type {string}
   */
  type;

  /**
   * @readonly
   * @type {number}
   */
  timestamp;

  /**
   * @readonly
   * @type {number|null}
   */
  duration;

  /**
   * @readonly
   * @type {number}
   */
  byteLength;

  /**
   * @param {(ArrayBuffer|ArrayBufferView)} destination
   */
  copyTo(destination) {}

}

/**
 * Chunks into VideoFrames. The first chunk after `configure()` and `flush()`
 * is a 'key' one, else it throws a DataError.
 */
class VideoDecoder extends EventTarget {

  /**
   * @param {{output: function(VideoFrame): void, error: function(DOMException): void}} init
   */
  constructor(init) {}

  /**
   * @param {Object} config
   * @param {string} config.codec
   * @param {(ArrayBuffer|ArrayBufferView)} [config.description]
   * @param {number} [config.codedWidth]
   * @param {number} [config.codedHeight]
   * @param {Object} [config.colorSpace] Where the stream does not say
   */
  configure(config) {}

  /**
   * @param {EncodedVideoChunk} chunk
   */
  decode(chunk) {}

  /**
   * @returns {Promise<void>} Once everything given so far has come out.
   */
  flush() {}

  reset() {}

  close() {}

  /**
   * @param {Object} config
   * @returns {Promise<{supported: boolean, config: Object}>}
   */
  static isConfigSupported(config) {}

}

/**
 * AudioDatas into chunks. The first chunk's `metadata.decoderConfig` is what
 * an AudioDecoder is configured with.
 */
class AudioEncoder extends EventTarget {

  /**
   * @param {{output: function(EncodedAudioChunk, Object): void, error: function(DOMException): void}} init
   */
  constructor(init) {}

  /**
   * @param {Object} config
   * @param {string} config.codec 'opus'
   * @param {number} config.sampleRate Any: it is resampled to a rate Opus has
   * @param {number} config.numberOfChannels 1 or 2
   * @param {number} [config.bitrate]
   */
  configure(config) {}

  /**
   * @param {AudioData} data At the config's rate and channels
   */
  encode(data) {}

  /**
   * The last packet is filled up with silence.
   * @returns {Promise<void>}
   */
  flush() {}

  reset() {}

  close() {}

  /**
   * @param {Object} config
   * @returns {Promise<{supported: boolean, config: Object}>}
   */
  static isConfigSupported(config) {}

}

/**
 * Chunks into AudioDatas, 'f32'. Opus comes out at 48000 Hz unless the config
 * has another of its rates (8000, 12000, 16000, 24000), and begins with the few
 * milliseconds of the encoder's delay, which `description` tells the length of.
 */
class AudioDecoder extends EventTarget {

  /**
   * @param {{output: function(AudioData): void, error: function(DOMException): void}} init
   */
  constructor(init) {}

  /**
   * @param {Object} config
   * @param {string} config.codec
   * @param {number} config.sampleRate
   * @param {number} config.numberOfChannels
   * @param {(ArrayBuffer|ArrayBufferView)} [config.description]
   */
  configure(config) {}

  /**
   * @param {EncodedAudioChunk} chunk
   */
  decode(chunk) {}

  /**
   * @returns {Promise<void>}
   */
  flush() {}

  reset() {}

  close() {}

  /**
   * @param {Object} config
   * @returns {Promise<{supported: boolean, config: Object}>}
   */
  static isConfigSupported(config) {}

}

/**
 * An image file's frames, each composed as it is shown.
 */
class ImageDecoder {

  /**
   * @param {Object} init
   * @param {string} init.type The MIME type
   * @param {(ArrayBuffer|ArrayBufferView|ReadableStream)} init.data
   */
  constructor(init) {}

  /**
   * @readonly
   * @type {string}
   */
  type;

  /**
   * Whether the whole file is here.
   * @readonly
   * @type {boolean}
   */
  complete;

  /**
   * @readonly
   * @type {Promise<void>}
   */
  completed;

  /**
   * `ready` (a promise), `length`, `selectedIndex`, and `selectedTrack`, with
   * `animated`, `frameCount` and `repetitionCount` (Infinity: for ever).
   * @readonly
   * @type {ImageTrackList}
   */
  tracks;

  /**
   * Frames in order are quickest: one before the last given is come to from
   * the start.
   * @param {{frameIndex?: number}} [options]
   * @returns {Promise<{image: VideoFrame, complete: boolean}>} A RangeError
   *   past the last frame.
   */
  decode(options) {}

  /**
   * Drop the decodes that are waiting.
   */
  reset() {}

  close() {}

  /**
   * @param {string} type
   * @returns {Promise<boolean>}
   */
  static isTypeSupported(type) {}

}
