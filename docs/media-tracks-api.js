/**
 * =============================================================================
 * Media Tracks API Reference - The sound and pictures of a <video> or <audio>
 * =============================================================================
 *
 * The web's audioTracks and videoTracks: what tracks a media element's resource
 * has (docs/video-api.js), and which of them play. Subtitles are text tracks
 * (docs/text-track-api.js).
 *
 * What to know:
 *   - The lists are filled when `loadedmetadata` comes, and emptied when the
 *     element is given something else. `addtrack` and `removetrack` say so.
 *   - The first track of each kind that can be decoded plays at first, and its
 *     `kind` is 'main'. The others' is ''; the `label` of a file's is ''.
 *   - All `enabled` audio tracks are heard together, added up as they are. With
 *     none enabled the element is silent.
 *   - One video track is `selected` at most: selecting one unselects the other.
 *     With none selected nothing is drawn and `videoWidth` is 0.
 *   - A change goes on from the same position. Tracks turned on are opened
 *     beside what plays, which goes on until they are there.
 *   - A MediaSource's tracks are those of its buffers, the same objects.
 *   - Those of a MediaStream (`srcObject`) are its live tracks, with their `id`
 *     and `label`, and all of `kind` 'main'. Every sound is heard at first. When
 *     the selected picture leaves the stream or ends, the next is selected.
 *
 * @example
 *   // --- Another language ---------------------------------------------------------------
 *   for (const t of video.audioTracks) t.enabled = t.language === 'fre';
 */

/**
 * What <video> and <audio> have of this.
 */
class HTMLMediaElement extends HTMLElement {

  /**
   * @readonly
   * @type {AudioTrackList}
   */
  audioTracks;

  /**
   * @readonly
   * @type {VideoTrackList}
   */
  videoTracks;

}

/**
 * One track of sound.
 */
class AudioTrack {

  /**
   * Its number in the resource, as text.
   * @readonly
   * @type {string}
   */
  id;

  /**
   * 'main' or ''.
   * @readonly
   * @type {string}
   */
  kind;

  /**
   * @readonly
   * @type {string}
   */
  label;

  /**
   * As the file writes it: 'eng', 'en-GB'; '' when it does not say.
   * @readonly
   * @type {string}
   */
  language;

  /**
   * Whether it is to be heard.
   * @type {boolean}
   */
  enabled;

  /**
   * The SourceBuffer it came with, until that is removed; else null.
   * @readonly
   * @type {?SourceBuffer}
   */
  sourceBuffer;

}

/**
 * One track of pictures. `id`, `kind`, `label`, `language` and `sourceBuffer`
 * are as an AudioTrack's.
 */
class VideoTrack {

  /**
   * Whether it is the one shown.
   * @type {boolean}
   */
  selected;

}

/**
 * Tracks by index, and iterable.
 *
 * Events: `change` when a track was turned on or off, `addtrack` and
 * `removetrack` (TrackEvents, with the `track`). Each has its `on` attribute.
 */
class AudioTrackList extends EventTarget {

  /**
   * @readonly
   * @type {number}
   */
  length;

  /**
   * @param {string} id
   * @returns {?AudioTrack}
   */
  getTrackById(id) {}

}

/**
 * As an AudioTrackList.
 */
class VideoTrackList extends EventTarget {

  /**
   * @readonly
   * @type {number}
   */
  length;

  /**
   * The place of the track that is shown; -1 for none.
   * @readonly
   * @type {number}
   */
  selectedIndex;

  /**
   * @param {string} id
   * @returns {?VideoTrack}
   */
  getTrackById(id) {}

}
