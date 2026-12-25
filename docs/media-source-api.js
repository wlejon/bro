/**
 * =============================================================================
 * Media Source Extensions API Reference - Playing what a page puts together
 * =============================================================================
 *
 * The web's MediaSource: a page appends pieces of WebM or fragmented MP4, got
 * from anywhere, and a <video> or <audio> element (docs/video-api.js) plays
 * them. It is what players of DASH and HLS streams are built on.
 *
 * What is read:
 *   - 'video/webm', 'audio/webm': VP8, VP9, AV1, Opus
 *   - 'video/mp4', 'audio/mp4', in fragments (an init segment, then moof and
 *     mdat pairs): AV1, VP9, H.264 and H.265 where this machine decodes them,
 *     Opus, AAC. An MP4 file that is not in fragments is refused as damaged.
 *   - 'audio/aac': AAC in ADTS frames, without a `codecs` parameter. It says no
 *     times, so its mode is 'sequence'.
 *   `MediaSource.isTypeSupported(type)` answers for this machine. WebM needs its
 *   `codecs` there; addSourceBuffer() also takes 'video/webm' alone. MP3 and
 *   Vorbis are not read.
 *
 * What to know:
 *   - Pieces may be cut anywhere; a WebM cluster is read as it comes, an MP4
 *     fragment once it is whole.
 *   - Picture and sound may be in one SourceBuffer or in one each. Add every
 *     buffer before the last of them has had its init segment: after that
 *     addSourceBuffer() is a QuotaExceededError.
 *   - `loadedmetadata` comes when every buffer has had its init segment.
 *     Playback begins once there is something at the position, waits (the
 *     `waiting` event) where nothing has been appended, and goes on by itself.
 *   - A buffer holds 150 MB with pictures in it, 20 MB of sound alone. What was
 *     played more than two seconds ago is dropped to make room; when that is
 *     not enough, appendBuffer() is a QuotaExceededError.
 *   - A piece in another resolution, or with another codec after changeType(),
 *     plays on without a gap. The element keeps the size it began with.
 *   - Encrypted media is refused.
 *   - One element has a source at a time: a second one given a URL of it fails
 *     with MediaError code 4. Each createObjectURL() gives another URL.
 *   - When the element is given something else the source is closed at once, its
 *     buffers gone; `sourceclose` follows. Another element then finds it empty.
 *
 * In a dedicated Worker it is the same, but for how an element gets it: the
 * worker posts `source.handle`, a MediaSourceHandle, and the page makes that
 * the element's `srcObject`. A URL made there is of no use to the page. (On the
 * page `srcObject` also takes a MediaSource itself, or a Blob.) A worker's
 * tracks are in its SourceBuffers' lists and, as other objects, in the element's.
 *
 * @example
 *   // --- A file in pieces --------------------------------------------------------
 *   const source = new MediaSource();
 *   video.src = URL.createObjectURL(source);
 *   source.addEventListener('sourceopen', async () => {
 *     URL.revokeObjectURL(video.src);
 *     const buffer = source.addSourceBuffer('video/webm; codecs="vp9,opus"');
 *     for (const url of pieces) {
 *       buffer.appendBuffer(await (await fetch(url)).arrayBuffer());
 *       await new Promise((done) => buffer.addEventListener('updateend', done, { once: true }));
 *     }
 *     source.endOfStream();
 *   }, { once: true });
 *   video.play();
 *
 * @example
 *   // --- One clip after another ----------------------------------------------------
 *   buffer.mode = 'sequence';       // each goes where the last ended
 *
 * @example
 *   // --- Put together in a Worker ----------------------------------------------------
 *   const source = new MediaSource();                      // in the worker
 *   postMessage(source.handle, [source.handle]);
 *   source.onsourceopen = () => { ... };
 *
 *   worker.onmessage = (e) => { video.srcObject = e.data; };   // on the page
 */

/**
 * What an element plays, put together from SourceBuffers. Its URL is made with
 * `URL.createObjectURL(source)`.
 *
 * Events: `sourceopen` (an element has it, or an ended one was changed),
 * `sourceended`, `sourceclose` (the element was given something else; the
 * buffers are gone). Each has its `on` attribute.
 */
class MediaSource extends EventTarget {

  constructor() {}

  /**
   * 'closed', 'open' or 'ended'.
   * @readonly
   * @type {string}
   */
  readyState;

  /**
   * In seconds: NaN before the first init segment, Infinity for a stream that
   * does not say. It grows with what is appended. Set it while the source is
   * open and no buffer is updating; not to before the start of a frame that is
   * there (InvalidStateError: `remove()` them first). An element that is past
   * the new end seeks to it.
   * @type {number}
   */
  duration;

  /**
   * @readonly
   * @type {SourceBufferList}
   */
  sourceBuffers;

  /**
   * Those with a track that plays: `enabled` sound, or `selected` pictures.
   * @readonly
   * @type {SourceBufferList}
   */
  activeSourceBuffers;

  /**
   * @param {string} type A MIME type. One that is not played is a NotSupportedError
   * @returns {SourceBuffer}
   */
  addSourceBuffer(type) {}

  /**
   * @param {SourceBuffer} buffer
   */
  removeSourceBuffer(buffer) {}

  /**
   * No more is to come: the duration becomes the end of what is there. An
   * append or a remove() opens the source again.
   *
   * @param {'network'|'decode'} [error] Fails the element with MediaError code
   *   2 or 3 instead; with 4 when it had no tracks yet, which closes the source.
   */
  endOfStream(error) {}

  /**
   * Keeps a range for a stream with no end. The element's `seekable` does not
   * show it. InvalidStateError unless the source is open.
   *
   * @param {number} start
   * @param {number} end
   */
  setLiveSeekableRange(start, end) {}

  /** Forget that range. */
  clearLiveSeekableRange() {}

  /**
   * @param {string} type
   * @returns {boolean}
   */
  static isTypeSupported(type) {}

  /**
   * True.
   * @readonly
   * @type {boolean}
   */
  static canConstructInDedicatedWorker;

  /**
   * In a Worker alone: what a page's element plays it by. The same object each
   * time.
   * @readonly
   * @type {MediaSourceHandle}
   */
  handle;

}

/**
 * A Worker's MediaSource, as the page's `srcObject` takes it. Not
 * constructible. It is posted in the transfer list, once: posting it without,
 * again, or after an element had it is a DataCloneError. The first element it is
 * given to plays it; others, and one it was given to after it was posted on,
 * fail with MediaError code 4.
 */
class MediaSourceHandle {}

/**
 * Takes the pieces of one stream. Not constructible.
 *
 * Events: `updatestart`, `update` or `error`, `updateend`, and `abort`. Each
 * has its `on` attribute. Between the call and `updateend` the buffer is
 * `updating`, and changing it is an InvalidStateError. Bytes that cannot be read
 * end the source as `endOfStream('decode')` does; the console says why.
 */
class SourceBuffer extends EventTarget {

  /**
   * 'segments': frames go where their own times say. 'sequence': each piece
   * goes after the one before it. An InvalidStateError while a segment is half
   * appended, as setting `timestampOffset` is.
   * @type {string}
   */
  mode;

  /**
   * @readonly
   * @type {boolean}
   */
  updating;

  /**
   * What is there: where every track of the buffer has something.
   * @readonly
   * @type {TimeRanges}
   */
  buffered;

  /**
   * Its tracks, there once it has had its init segment: the very objects the
   * element's `audioTracks` and `videoTracks` have (docs/media-tracks-api.js).
   * @readonly
   * @type {AudioTrackList}
   */
  audioTracks;

  /**
   * @readonly
   * @type {VideoTrackList}
   */
  videoTracks;

  /**
   * Seconds added to the times of what is appended from now on.
   * @type {number}
   */
  timestampOffset;

  /**
   * Frames that begin before this are left out. In seconds.
   * @type {number}
   */
  appendWindowStart;

  /**
   * Frames that end after this are left out. In seconds.
   * @type {number}
   */
  appendWindowEnd;

  /**
   * What it replaces is taken away.
   *
   * @param {(ArrayBuffer|ArrayBufferView)} data
   */
  appendBuffer(data) {}

  /**
   * Forget a segment that is half there, and set the append window back.
   */
  abort() {}

  /**
   * Take away what lies between, in seconds, up to the next key frame.
   *
   * @param {number} start
   * @param {number} end
   */
  remove(start, end) {}

  /**
   * What is appended next is of another type. It begins with an init segment.
   *
   * @param {string} type
   */
  changeType(type) {}

}

/**
 * A MediaSource that says when to fetch. Its buffers are ManagedSourceBuffers.
 *
 * Events: `startstreaming` when less than 10 seconds are there from the
 * position on, `endstreaming` once 30 are, or all there will be. Each has its
 * `on` attribute.
 */
class ManagedMediaSource extends MediaSource {

  constructor() {}

  /**
   * Whether it wants more.
   * @readonly
   * @type {boolean}
   */
  streaming;

}

/**
 * Event: `bufferedchange`, a BufferedChangeEvent, when an append, a remove() or
 * endOfStream() changed what is there. Not constructible.
 */
class ManagedSourceBuffer extends SourceBuffer {}

/**
 * What came and what went.
 */
class BufferedChangeEvent extends Event {

  /**
   * @param {string} type
   * @param {{addedRanges?: TimeRanges, removedRanges?: TimeRanges}} [init]
   */
  constructor(type, init) {}

  /**
   * @readonly
   * @type {TimeRanges}
   */
  addedRanges;

  /**
   * @readonly
   * @type {TimeRanges}
   */
  removedRanges;

}

/**
 * The buffers of a MediaSource, by index, and iterable. Not constructible.
 *
 * Events: `addsourcebuffer`, `removesourcebuffer`.
 */
class SourceBufferList extends EventTarget {

  /**
   * @readonly
   * @type {number}
   */
  length;

}
