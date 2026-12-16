/**
 * @fileoverview bro.video.output - The viewer's video output as an app sees
 * it: which parts of the viewer's settings apply here, and what the device
 * offers. The settings themselves are `graphics.*` keys in `bro.settings`
 * (settings.md "Video output"); the engine's Video panel edits them.
 *
 * The picture and colour vision are a pass in the presenter, as each frame
 * goes to the screen, over page, canvas, WebGL and 3D alike; a neutral
 * picture skips it. Quality overrides the 3D renderer's choices where the
 * viewer picked something other than "app". Comfort scales every perspective
 * camera's field of view, drops lens effects, and makes
 * `@media (prefers-reduced-motion: reduce)` match.
 *
 * @example
 * // A colour-matching tool shows its own colours and rendering choices
 * // exactly (colour vision and comfort still apply):
 * bro.video.output.allow('exact');
 * // or, in bro.json: { "videoOutput": "exact" }
 *
 * @example
 * // An app that sets its own field of view for gameplay:
 * bro.video.output.allow({ comfort: false });
 */

/**
 * Which parts of the viewer's settings apply in this app.
 * @typedef {{picture: boolean, colorVision: boolean, quality: boolean,
 *            comfort: boolean}} VideoOutputPolicy
 */

const bro_video_output = {
  /** The parts a policy names, in order. @type {string[]} */
  parts: ['picture', 'colorVision', 'quality', 'comfort'],

  /**
   * What applies in this app now (bro.json `videoOutput`, then `allow`).
   * @returns {VideoOutputPolicy}
   */
  policy() {},

  /**
   * Change what applies in this app. An object sets the parts it names and
   * keeps the rest; `true` allows all; `false` or `'exact'` turns `picture`
   * and `quality` off; `'none'` allows nothing. A part turned off acts as if
   * the viewer had it off; their settings are kept for other apps, and the
   * Video panel shows it as off in this app. Throws TypeError on an unknown
   * part.
   * @param {Partial<VideoOutputPolicy>|boolean|'exact'|'none'|'all'} parts
   * @returns {VideoOutputPolicy} The policy now.
   */
  allow(parts) {},

  /**
   * What the device offers: a GPU at all, ray tracing on it, and HDR output.
   * @returns {{gpu: boolean, rayTracing: boolean, hdr: boolean}}
   */
  info() {},
};

/** @namespace bro */
bro.video.output = bro_video_output;
