/**
 * =============================================================================
 * Media Capabilities API Reference - What this machine decodes and encodes well
 * =============================================================================
 *
 * The web's navigator.mediaCapabilities, on the page and in workers: ask before
 * choosing between several versions of a video. How a <video> did is
 * getVideoPlaybackQuality(), below.
 *
 * What to know:
 *   - `supported` is what canPlayType(), MediaSource.isTypeSupported() and
 *     MediaRecorder.isTypeSupported() say, and for calls what
 *     RTCRtpReceiver.getCapabilities() has, at that size.
 *   - `powerEfficient` is true where the GPU decodes the codec at that size and
 *     depth. Pictures are encoded by the CPU: false. Sound is always true.
 *   - `smooth` compares width * height * framerate with the highest level the
 *     GPU's driver says it decodes (at least 30 of its largest pictures a
 *     second), or with the speed of the software decoder: as measured on the
 *     videos played so far, and before that a guess by the number of cores, but
 *     1280x720 at 30 is always smooth. How fast pictures are encoded is always
 *     such a guess.
 *   - A `contentType` names one codec: 'video/webm; codecs="vp09.00.10.08"'.
 *     Anything else in it is a TypeError. For type 'webrtc' it is 'video/VP9'.
 *   - Not supported, whatever the codec: `hdrMetadataType`, `hasAlphaChannel`,
 *     `spatialRendering`, and anything with a `keySystemConfiguration`
 *     (`keySystemAccess` is always null).
 *
 * @example
 *   // --- The largest that plays smoothly --------------------------------------------------
 *   for (const v of versions) {   // from the largest down
 *       const { smooth } = await navigator.mediaCapabilities.decodingInfo({
 *           type: 'file',
 *           video: { contentType: v.type, width: v.width, height: v.height, bitrate: v.bitrate, framerate: v.fps },
 *       });
 *       if (smooth) { video.src = v.url; break; }
 *   }
 */

/**
 * navigator.mediaCapabilities.
 */
class MediaCapabilities {

  /**
   * @param {Object} configuration
   * @param {string} configuration.type - 'file', 'media-source' or 'webrtc'
   * @param {Object} [configuration.video] - {contentType, width, height, bitrate, framerate}, all needed, and
   *   `colorGamut` ('srgb', 'p3', 'rec2020'), `transferFunction` ('srgb', 'pq', 'hlg')
   * @param {Object} [configuration.audio] - {contentType, channels, bitrate, samplerate}: the first is needed
   * @returns {Promise<{supported: boolean, smooth: boolean, powerEfficient: boolean, keySystemAccess: null, configuration: Object}>}
   *   Of a video with sound, what is true of both. Rejected with a TypeError for a configuration that is not one.
   */
  decodingInfo(configuration) {}

  /**
   * @param {Object} configuration - as for decodingInfo()
   * @param {string} configuration.type - 'record' (MediaRecorder) or 'webrtc'
   * @returns {Promise<{supported: boolean, smooth: boolean, powerEfficient: boolean, configuration: Object}>}
   */
  encodingInfo(configuration) {}

}

/**
 * What <video> has of this.
 */
class HTMLVideoElement extends HTMLMediaElement {

  /**
   * The pictures since the element was given what it plays.
   * @returns {VideoPlaybackQuality}
   */
  getVideoPlaybackQuality() {}

}

/**
 * Counts, as they were when it was asked for.
 */
class VideoPlaybackQuality {

  /**
   * When that was, on performance.now()'s clock.
   * @readonly
   * @type {number}
   */
  creationTime;

  /**
   * Those shown and those dropped.
   * @readonly
   * @type {number}
   */
  totalVideoFrames;

  /**
   * Those whose time had passed, as it played, before they could be shown. What a seek passes over is not counted.
   * @readonly
   * @type {number}
   */
  droppedVideoFrames;

  /**
   * Always 0.
   * @readonly
   * @type {number}
   */
  corruptedVideoFrames;

}
