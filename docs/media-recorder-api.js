/**
 * =============================================================================
 * MediaRecorder API Reference - Recording canvases, media elements and the mic
 * =============================================================================
 *
 * The web's MediaRecorder over the web's media streams.
 *
 * Where a stream comes from:
 *   - `canvas.captureStream(frameRate?)`: a canvas of any kind. A 3D scene's
 *     gives each frame drawn of it, at the size it is rendered at and without
 *     the 2D nodes over it; `VideoEncoder.addViewportFrame()`
 *     (docs/video-api.js) records the whole window.
 *   - `videoOrAudio.captureStream()`: what the element plays, its picture and
 *     its sound. `volume` and `muted` change nothing in it.
 *   - `navigator.mediaDevices.getUserMedia({ audio: true })`: a microphone
 *     (docs/media-devices-api.js)
 *   - `audioContext.createMediaStreamDestination().stream`: what is connected
 *     to that node (docs/audio-api.js)
 *   - an RTCPeerConnection's `track` event (docs/webrtc-api.js)
 *   - `new MediaStream([...tracks])`: tracks of several of them
 *
 * What is recorded: WebM, with VP8 or VP9 pictures and Opus sound, from the
 * stream's first live picture track and first live sound track. Encoding is on
 * a thread of its own. When it falls far behind, pictures are left out; sound
 * never is.
 *
 * The Blobs of one recording, joined in order, are the file. Alone, only the
 * first can be played. A recording taken in one piece (no `timeslice`, no
 * `requestData()`) also says how long it is and where its key pictures are, so
 * that players can seek in it at once.
 *
 * Pages only: a Worker has WebCodecs (docs/webcodecs-api.js), not this.
 *
 * @example
 *   // --- Record a canvas --------------------------------------------------------
 *   const stream = canvas.captureStream(60);
 *   const recorder = new MediaRecorder(stream, { mimeType: 'video/webm;codecs=vp9' });
 *   const parts = [];
 *   recorder.ondataavailable = (e) => parts.push(e.data);
 *   recorder.onstop = async () => {
 *     const file = new Blob(parts, { type: recorder.mimeType });
 *     require('fs').writeFileSync('clip.webm', new Uint8Array(await file.arrayBuffer()));
 *   };
 *   recorder.start(1000);           // a Blob every second
 *   setTimeout(() => recorder.stop(), 5000);
 *
 * @example
 *   // --- A canvas with the microphone -------------------------------------------
 *   const mic = await navigator.mediaDevices.getUserMedia({ audio: true });
 *   const both = new MediaStream([...canvas.captureStream().getTracks(), ...mic.getAudioTracks()]);
 *   new MediaRecorder(both).start();
 */

/**
 * Records a MediaStream.
 *
 * Events: `start`, `dataavailable` (a BlobEvent), `pause`, `resume`, `stop`,
 * and `error`, whose `error` is a DOMException. Each has its `on` attribute.
 */
class MediaRecorder extends EventTarget {

  /**
   * @param {MediaStream} stream
   * @param {Object} [options]
   * @param {string} [options.mimeType] 'video/webm' or 'audio/webm', with
   *   `;codecs=` of vp8 or vp9, and opus. Another is a NotSupportedError. Left
   *   out: VP8 and Opus, as the stream has tracks for.
   * @param {number} [options.videoBitsPerSecond] Left out: by the picture's size
   * @param {number} [options.audioBitsPerSecond] Left out: 128000
   * @param {number} [options.bitsPerSecond] Both together, where they are not given
   */
  constructor(stream, options) {}

  /**
   * @readonly
   * @type {MediaStream}
   */
  stream;

  /**
   * As it was asked for, and from `start()` on with the codecs used.
   * @readonly
   * @type {string}
   */
  mimeType;

  /**
   * 'inactive', 'recording' or 'paused'.
   * @readonly
   * @type {string}
   */
  state;

  /**
   * 0 until `start()` when it was not given.
   * @readonly
   * @type {number}
   */
  videoBitsPerSecond;

  /**
   * 0 until `start()` when it was not given.
   * @readonly
   * @type {number}
   */
  audioBitsPerSecond;

  /**
   * Begin a recording. It ends with `stop()`, or when the last of its tracks
   * does. Adding a track to its stream, or removing one, ends it with an
   * InvalidModificationError.
   *
   * @param {number} [timeslice] Milliseconds between `dataavailable` events.
   *   Left out: one, at the end.
   */
  start(timeslice) {}

  /**
   * End it: one more `dataavailable`, then `stop`. The same object can record
   * again after that.
   */
  stop() {}

  /**
   * What happens until `resume()` is not in the recording, nor is its time.
   */
  pause() {}

  resume() {}

  /**
   * Have what is recorded so far in a `dataavailable`. It may be empty.
   */
  requestData() {}

  /**
   * @param {string} mimeType
   * @returns {boolean}
   */
  static isTypeSupported(mimeType) {}

}

/**
 * MediaRecorder's `dataavailable`.
 */
class BlobEvent extends Event {

  /**
   * @readonly
   * @type {Blob}
   */
  data;

  /**
   * When the recording began, in milliseconds since 1970.
   * @readonly
   * @type {number}
   */
  timecode;

}

/**
 * A set of tracks. `addtrack` and `removetrack` are fired when an element's
 * capture or a peer connection changes them, not for the page's own `addTrack`
 * and `removeTrack`. An <audio> or <video> element plays one as its `srcObject`
 * (docs/video-api.js), `AudioContext.createMediaStreamSource(stream)` a graph.
 */
class MediaStream extends EventTarget {

  /**
   * @param {(MediaStream|MediaStreamTrack[])} [from] Whose tracks it has too
   */
  constructor(from) {}

  /**
   * @readonly
   * @type {string}
   */
  id;

  /**
   * Whether any of its tracks is live.
   * @readonly
   * @type {boolean}
   */
  active;

  /**
   * @returns {MediaStreamTrack[]}
   */
  getTracks() {}

  /**
   * @returns {MediaStreamTrack[]}
   */
  getAudioTracks() {}

  /**
   * @returns {MediaStreamTrack[]}
   */
  getVideoTracks() {}

  /**
   * @param {string} id
   * @returns {MediaStreamTrack|null}
   */
  getTrackById(id) {}

  /**
   * @param {MediaStreamTrack} track
   */
  addTrack(track) {}

  /**
   * @param {MediaStreamTrack} track
   */
  removeTrack(track) {}

  /**
   * @returns {MediaStream} One with clones of its tracks.
   */
  clone() {}

}

/**
 * One picture or one sound of a stream. Not constructible. `ended` is fired
 * when its source has no more, not for `stop()`; `mute` and `unmute` when what
 * another machine sends pauses and goes on.
 */
class MediaStreamTrack extends EventTarget {

  /**
   * Whether its source has nothing to give for now.
   * @readonly
   * @type {boolean}
   */
  muted;

  /**
   * 'video' or 'audio'.
   * @readonly
   * @type {string}
   */
  kind;

  /**
   * @readonly
   * @type {string}
   */
  id;

  /**
   * @readonly
   * @type {string}
   */
  label;

  /**
   * Set to false: black, or silence.
   * @type {boolean}
   */
  enabled;

  /**
   * 'live' or 'ended'.
   * @readonly
   * @type {string}
   */
  readyState;

  /**
   * @returns {MediaStreamTrack} One of the same source, stopped on its own.
   */
  clone() {}

  stop() {}

  /**
   * @returns {Object} width, height and frameRate, or sampleRate and channelCount
   */
  getSettings() {}

}

/**
 * The track of a canvas.
 */
class CanvasCaptureMediaStreamTrack extends MediaStreamTrack {

  /**
   * @readonly
   * @type {HTMLCanvasElement}
   */
  canvas;

  /**
   * Capture the canvas once more, as it is after the next frame is drawn:
   * what `captureStream(0)` is driven with.
   */
  requestFrame() {}

}

/**
 * What a canvas element has of this (docs/canvas-api.js has its drawing).
 */
class HTMLCanvasElement {

  /**
   * @param {number} [frameRate] At most so many pictures a second. Left out:
   *   whenever the canvas was drawn on, up to 60. 0: only at `requestFrame()`.
   * @returns {MediaStream}
   */
  captureStream(frameRate) {}

}

/**
 * What a video or audio element has of this (docs/video-api.js has its playing).
 */
class HTMLMediaElement {

  /**
   * A stream of what it plays. Its tracks come once the file's are known, end
   * when it has played to its end or is given another source, and come anew
   * when it plays again.
   * @returns {MediaStream}
   */
  captureStream() {}

}
