/**
 * =============================================================================
 * Text Tracks API Reference - Subtitles, captions and timed data
 * =============================================================================
 *
 * The web's text tracks: <track> in a <video> or <audio> (docs/video-api.js),
 * tracks a page makes itself, WebVTT, and cues drawn over the picture.
 *
 *   <video src="film.webm">
 *     <track src="film.en.vtt" kind="subtitles" srclang="en" label="English" default>
 *   </video>
 *
 * What to know:
 *   - A track is loaded once its mode is 'hidden' or 'showing'; `default` makes
 *     the first subtitles or captions track 'showing', and a metadata or
 *     chapters track 'hidden'. `canplaythrough` and `autoplay` wait for it.
 *   - 'subtitles' and 'captions' that are 'showing' are drawn over the video,
 *     where the cue's settings say. The other kinds are for the page.
 *   - A file is WebVTT (settings, <c> <i> <b> <u> <v> <lang> <ruby>,
 *     timestamps in the text, STYLE and REGION blocks) or SubRip: `.srt`, or
 *     text that reads as one. SubRip's <i>, <b>, <u>, <font color> and {\an8} are kept.
 *   - A cue is a twentieth of the video's height, white on a dark ground, until
 *     CSS says otherwise: see below.
 *   - Cues are looked at once a frame while the element plays. `enter`, `exit`
 *     and `cuechange` come in the order of the times; one that is passed
 *     between two frames is entered and left; one that a seek passes over is
 *     told nothing. The last of them come before `ended`.
 *   - Nothing is active before the element has played or been sought.
 *
 * STYLE, in the page's style sheets or in the file's STYLE blocks (the page's
 * are stronger):
 *   video::cue { font-size: 6vh; background: rgba(0, 0, 80, 0.7) }
 *   video::cue(b) { color: gold }
 *   video::cue(.loud) { text-shadow: 0 0 4px red }
 *   video::cue(v[voice="Ada"]) { color: aqua }
 *   video::cue(c:past) { color: gray }     what a timestamp says is over; also :future
 *   video::cue-region(#top) { background: none }
 * `vh` is of the video. What counts: color, opacity, visibility, background
 * colours, text-shadow, text-decoration lines, font, line-height, white-space,
 * and of a whole cue `outline` (always solid) and text-wrap. The lines of a cue
 * are made about equally long; `text-wrap: wrap` fills each one instead.
 * In a region with `scroll:up` the lines slide up as one comes, for 0.433 s of
 * the video's time; while it is paused they are in their places at once.
 *
 * With the element's own `controls` (docs/video-api.js) the subtitles can be
 * chosen from a menu, and cues are drawn above the bar while it is there.
 *
 * @example
 *   // --- A track the page makes ------------------------------------------------------
 *   const track = video.addTextTrack('captions', 'Live', 'en');
 *   track.mode = 'showing';                       // it is 'hidden' at first
 *   const cue = new VTTCue(1, 3.5, 'Hello <b>there</b>');
 *   cue.line = 0;                                 // the first line, at the top
 *   track.addCue(cue);
 *
 * @example
 *   // --- Something done at a time ------------------------------------------------------
 *   const marks = video.addTextTrack('metadata');
 *   const mark = new VTTCue(12, 14, JSON.stringify({ slide: 3 }));
 *   mark.onenter = () => showSlide(JSON.parse(mark.text).slide);
 *   marks.addCue(mark);
 *
 * @example
 *   // --- Another language ---------------------------------------------------------------
 *   for (const t of video.textTracks) t.mode = t.language === 'fr' ? 'showing' : 'disabled';
 */

/**
 * What <video> and <audio> have of this.
 */
class HTMLMediaElement extends HTMLElement {

  /**
   * The tracks: those of the <track> children, then the added ones.
   * @readonly
   * @type {TextTrackList}
   */
  textTracks;

  /**
   * @param {'subtitles'|'captions'|'descriptions'|'chapters'|'metadata'} kind Anything else is a TypeError
   * @param {string} [label]
   * @param {string} [language]
   * @returns {TextTrack}
   */
  addTextTrack(kind, label, language) {}

  /**
   * Takes away one that addTextTrack made; any other is a NotFoundError.
   *
   * @param {TextTrack} track
   */
  removeTextTrack(track) {}

}

/**
 * <track>. Its events are `load`, `error` and `cuechange`.
 */
class HTMLTrackElement extends HTMLElement {

  /**
   * 'subtitles' without the attribute, 'metadata' for a kind there is none of.
   * @type {string}
   */
  kind;

  /**
   * As a whole URL. Another one empties the track and loads it again.
   * @type {string}
   */
  src;

  /** @type {string} */
  srclang;

  /** @type {string} */
  label;

  /** @type {boolean} */
  default;

  /**
   * NONE (0), LOADING (1), LOADED (2) or ERROR (3), which are on the class too.
   * @readonly
   * @type {number}
   */
  readyState;

  /**
   * @readonly
   * @type {TextTrack}
   */
  track;

}

/**
 * Cues, and whether they count. Not constructible. Its event is `cuechange`.
 */
class TextTrack extends EventTarget {

  /** @readonly @type {string} */
  kind;

  /** @readonly @type {string} */
  label;

  /** @readonly @type {string} */
  language;

  /**
   * That of the <track>; '' for an added one.
   * @readonly
   * @type {string}
   */
  id;

  /**
   * 'disabled': as if it were not there. 'hidden': its cues are active and are
   * told so. 'showing': and are drawn.
   * @type {string}
   */
  mode;

  /**
   * In the order of their times; null while disabled.
   * @readonly
   * @type {TextTrackCueList}
   */
  cues;

  /**
   * Those of the time it is now; null while disabled.
   * @readonly
   * @type {TextTrackCueList}
   */
  activeCues;

  /**
   * Takes it from the track it was in.
   * @param {TextTrackCue} cue
   */
  addCue(cue) {}

  /**
   * A NotFoundError for one that is not in this track.
   * @param {TextTrackCue} cue
   */
  removeCue(cue) {}

}

/**
 * By index, and iterable. Its events are `change` (of a mode), `addtrack` and
 * `removetrack` (a TrackEvent, with the `track`).
 */
class TextTrackList extends EventTarget {

  /** @readonly @type {number} */
  length;

  /**
   * @param {string} id
   * @returns {TextTrack} or null
   */
  getTrackById(id) {}

}

/**
 * By index, and iterable.
 */
class TextTrackCueList {

  /** @readonly @type {number} */
  length;

  /**
   * @param {string} id
   * @returns {TextTrackCue} or null
   */
  getCueById(id) {}

}

/**
 * What every cue has. Not constructible: a VTTCue is one. Its events are
 * `enter` and `exit`.
 */
class TextTrackCue extends EventTarget {

  /** @readonly @type {TextTrack} */
  track;

  /** @type {string} */
  id;

  /**
   * In seconds, as endTime, which may be Infinity.
   * @type {number}
   */
  startTime;

  /** @type {number} */
  endTime;

  /**
   * The element is paused when playing passes its end.
   * @type {boolean}
   */
  pauseOnExit;

}

/**
 * A cue of WebVTT text. A setting that is no such word is ignored, a number
 * out of 0 to 100 is an IndexSizeError.
 */
class VTTCue extends TextTrackCue {

  /**
   * @param {number} startTime
   * @param {number} endTime
   * @param {string} text
   */
  constructor(startTime, endTime, text) {}

  /** @type {VTTRegion} */
  region;

  /**
   * '' for lines across, 'rl' or 'lr' for lines down, from the right or the left.
   * @type {string}
   */
  vertical;

  /**
   * `line` is a line's number (true), or percent of the video.
   * @type {boolean}
   */
  snapToLines;

  /**
   * 0 is the first line, -1 the last; 'auto' is the last that is free.
   * @type {(number|string)}
   */
  line;

  /** 'start', 'center' or 'end'. @type {string} */
  lineAlign;

  /**
   * Percent of the video's width; 'auto' goes by `align`.
   * @type {(number|string)}
   */
  position;

  /** 'line-left', 'center', 'line-right' or 'auto'. @type {string} */
  positionAlign;

  /**
   * How long a line may be, in percent of the video's width.
   * @type {number}
   */
  size;

  /** 'start', 'center', 'end', 'left' or 'right'. @type {string} */
  align;

  /** @type {string} */
  text;

  /**
   * The text as elements: <c> is a span, <v> a span with a title, <lang> a span with a lang.
   * @returns {DocumentFragment}
   */
  getCueAsHTML() {}

}

/**
 * A part of the video that cues of `region` go into, the newest at its bottom.
 * Numbers but for `lines` are percent.
 */
class VTTRegion {

  constructor() {}

  /** @type {string} */
  id;

  /** @type {number} */
  width;

  /** @type {number} */
  lines;

  /**
   * The point of the region that is put at the viewport anchor.
   * @type {number}
   */
  regionAnchorX;

  /** @type {number} */
  regionAnchorY;

  /** @type {number} */
  viewportAnchorX;

  /** @type {number} */
  viewportAnchorY;

  /** '' or 'up'. @type {string} */
  scroll;

}
