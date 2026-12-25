/**
 * =============================================================================
 * bro.lottie - Lottie animations
 * =============================================================================
 *
 * Loads Bodymovin JSON and .lottie files and plays them on a canvas, in an
 * element, or as a <bro-lottie> element. They are drawn as vectors at the size
 * they are shown.
 *
 * Drawn: shapes, groups, fills, strokes with dashes, gradients, trim paths,
 * repeaters, rounded corners, merge paths, stars and polygons, pucker and bloat,
 * offset paths, zig zag, twist; mattes, masks with their feather,precompositions, time remapping, parents, images, solids; text
 * with its animators, along a path, in the file's own characters or the page's
 * fonts; blur, drop shadow, tint, tritone and fill effects; blend modes.
 *
 * Not drawn, and named in `unsupported` for a file that has it: expressions (the
 * keyframes' own values are used), 3D layers (flat, turned about z alone),
 * cameras, sound, Hard Mix, other effects and layer styles,justified text, small capitals, text selectors that
 * are not ranges, the blur of a text animator, images that could not be read.
 * Merge paths that subtract or intersect cut the shapes, and a stroke does not
 * follow the cut.
 *
 * Frames are counted from 0, wherever the file's own begin. Pictures beside a
 * JSON file are read from its folder, when it was opened by its path.
 *
 * <bro-lottie src animation autoplay loop speed segment fit background> plays a
 * file; `loop` may be a number of repeats. It has `animation`, `player`, `play()`,
 * `pause()`, `stop()` and `seek(to)`, and the events load, error (`event.error`),
 * loop and complete. Its size is the file's where the page gives none. The
 * element is defined when the page first touches `bro.lottie`.
 *
 * @example
 *   const a = await bro.lottie.load('loader.json');
 *   if (a.unsupported.length) console.warn(a.unsupported.join('\n'));
 *   a.setColor('Icon/*', '#ff5500', 'fill');
 *   a.setText('Title', 'Hello');
 *   const player = a.play(document.querySelector('#box'), { segment: 'intro', loop: false });
 *   player.on('complete', () => player.playSegment('idle', true));
 *
 * @example
 *   // An animation made here, as a Lottie file.
 *   const made = bro.lottie.fromElement(document.querySelector('svg'), { duration: 2 });
 *   if (made.unsupported.length) console.warn(made.unsupported.join('\n'));
 *   require('fs').writeFileSync('logo.json', made.toString());
 */

/**
 * @typedef {Object} LottieOpenOptions
 * @property {string} [animation] - which of a .lottie's, by its id
 */

/**
 * @typedef {Object} LottieMarker
 * @property {string} name
 * @property {number} start - a frame
 * @property {number} duration - in frames, 0 for a point in time
 */

/**
 * A colour or text that can be changed.
 * @typedef {Object} LottiePart
 * @property {Array<string>} path - the names of the layer, its groups and the paint, from the outside in
 * @property {('fill'|'stroke'|'gradient'|'solid'|'text')} kind
 * @property {Array<string>} colors - each it has over time, as `#rrggbb`
 * @property {string} [text]
 */

/**
 * @typedef {Object} LottieBox
 * @property {number} [x=0]
 * @property {number} [y=0]
 * @property {number} [width] - the animation's own
 * @property {number} [height]
 * @property {('contain'|'cover'|'fill'|'none')} [fit='contain']
 */

/**
 * @typedef {Object} LottiePlayOptions
 * @property {boolean} [autoplay=true]
 * @property {(boolean|number)} [loop=true] - or how many times it repeats
 * @property {number} [speed=1] - under 0 goes backwards
 * @property {(string|Array<number>)} [segment] - a marker's name, or [first, last] frames
 * @property {('contain'|'cover'|'fill'|'none')} [fit='contain']
 * @property {string} [background] - a CSS colour
 */

/**
 * An animation that was read. Players of one share its edits; `clone()` for
 * others.
 *
 * `where` in its methods names what to change: names in order with `/` between
 * them, from the outside in, others allowed in between, `*` for any one;
 * `''` is everything. Each answers how many it changed.
 */
class LottieAnimation {
  /** @readonly @type {string} */
  name;
  /** @readonly @type {number} */
  width;
  /** @readonly @type {number} */
  height;
  /** @readonly @type {number} */
  frameRate;
  /** @readonly @type {number} */
  totalFrames;
  /** Seconds. @readonly @type {number} */
  duration;
  /** @readonly @type {Array<LottieMarker>} */
  markers;
  /** The names of its layers, the top one first. @readonly @type {Array<string>} */
  layers;
  /** The ids of the animations in its .lottie file. @readonly @type {Array<string>} */
  animations;
  /** What the file asks for that is not drawn, in words. @readonly @type {Array<string>} */
  unsupported;
  /** @returns {Array<LottiePart>} */
  parts() {}
  /** @returns {LottieAnimation} */
  clone() {}
  /** @param {string} where @param {string} color @param {('fill'|'stroke')} [paint] - both without it @returns {number} */
  setColor(where, color, paint) {}
  /** Every colour that is `from`, gradients' too. @param {string} from @param {string} to @returns {number} */
  swapColor(from, to) {}
  /** @param {string} where @param {string} text @returns {number} */
  setText(where, text) {}
  /** @param {string} where - a layer or a group @returns {number} */
  hide(where) {}
  /** @param {string} where @returns {number} */
  show(where) {}
  /** Draws one frame. @param {CanvasRenderingContext2D} ctx @param {number} frame @param {LottieBox} [box] */
  draw(ctx, frame, box) {}
  /** Plays on a canvas, or in an element, which gets a canvas of its size. @param {Element} target @param {LottiePlayOptions} [options] @returns {LottiePlayer} */
  play(target, options) {}
}

/** An animation playing. Out of sight it keeps time and draws nothing. */
class LottiePlayer {
  /** @readonly @type {LottieAnimation} */
  animation;
  /** @readonly @type {HTMLCanvasElement} */
  canvas;
  /** @type {number} */
  speed;
  /** @type {(boolean|number)} */
  loop;
  /** @type {string} */
  fit;
  /** @type {(string|null)} */
  background;
  /** @type {number} */
  currentFrame;
  /** Seconds. @type {number} */
  currentTime;
  /** Of the segment, in seconds. @readonly @type {number} */
  duration;
  /** @readonly @type {boolean} */
  paused;
  /** [first, last]; also takes a marker's name. @type {Array<number>} */
  segment;
  /** From where it is, or from the start once it has ended. @returns {LottiePlayer} */
  play() {}
  /** @returns {LottiePlayer} */
  pause() {}
  /** Pauses at the start. @returns {LottiePlayer} */
  stop() {}
  /** @param {(number|string)} to - a frame, or a marker's name @returns {LottiePlayer} */
  seek(to) {}
  /** @param {(string|Array<number>)} segment @param {(boolean|number)} [loop] @returns {LottiePlayer} */
  playSegment(segment, loop) {}
  /** Draws now rather than at the next frame. */
  draw() {}
  /** The animation's `setColor`. @param {string} where @param {string} color @param {string} [paint] @returns {number} */
  setColor(where, color, paint) {}
  /** @param {string} from @param {string} to @returns {number} */
  swapColor(from, to) {}
  /** @param {string} where @param {string} text @returns {number} */
  setText(where, text) {}
  /**
   * 'frame' (with the frame drawn), 'loop' (with how many so far) and 'complete'.
   * @param {string} type @param {Function} listener
   * @returns {Function} takes the listener away
   */
  on(type, listener) {}
  /** Stops for good, and removes a canvas it made. */
  close() {}
}

/**
 * Reads an animation: a path, JSON text, the parsed object, or a file's bytes.
 * @param {(string|Object|Uint8Array|ArrayBuffer)} source
 * @param {LottieOpenOptions} [options]
 * @returns {LottieAnimation}
 */
bro.lottie.open = function(source, options) {};

/**
 * The same, and from a URL.
 * @param {(string|Object|Uint8Array|ArrayBuffer)} source
 * @param {LottieOpenOptions} [options]
 * @returns {Promise<LottieAnimation>}
 */
bro.lottie.load = function(source, options) {};

/**
 * @typedef {Object} LottieRecordOptions
 * @property {number} [duration] - in seconds, 600 at most; without it, as long as the element's animations take once, or 1
 * @property {number} [frameRate=30]
 * @property {number} [width] - the element's own; needed for a drawing
 * @property {number} [height]
 * @property {string} [name]
 * @property {Function} [step] - fromElement: called as step(seconds, frame) before each frame is read, to change what a script moves
 */

/** What an element or a drawing was written as. */
class LottieRecording {
  /** The Lottie file, as an object. @readonly @type {Object} */
  data;
  /** What was drawn and could not be written, in words. @readonly @type {Array<string>} */
  unsupported;
  /** The file's JSON. @returns {string} */
  toString() {}
  /** @returns {LottieAnimation} */
  open() {}
}

/**
 * Writes an element in the document, with what animates it, as a Lottie
 * animation. Its CSS and Web Animations and its <svg>s' SMIL are taken through
 * their times a frame at a time and put back; what moves evenly gets keyframes
 * only where it turns. The element's place on the page is left out.
 *
 * Written: backgrounds of one colour, borders the same on every side, rounded
 * corners, overflow, text, images, opacity, 2D transforms, blend modes; of SVG,
 * shapes, paths, fills, strokes with dashes, gradients, clip paths, use, text.
 * Not written, and named in `unsupported`: filters, shadows, masks, patterns,
 * markers, background images, text on a path or with strokes, 3D transforms,
 * and what is in a canvas, a video, a form control or an iframe. An opacity over
 * several things is given to each of them.
 * @param {Element} element - an <svg> or an HTML element
 * @param {LottieRecordOptions} [options]
 * @returns {LottieRecording}
 */
bro.lottie.fromElement = function(element, options) {};

/**
 * Writes what a function draws. It is called as draw(ctx, seconds, frame) for
 * every frame, on an empty canvas; `ctx` takes a 2D context's paths, fills,
 * strokes, gradients, clips, transforms, fillText and drawImage of an image.
 * Not written, and named in `unsupported`: Path2D objects, patterns, shadows,
 * filters, strokeText, putImageData, and drawing a canvas or a video.
 *
 * A thing is followed from one frame to the next by its place in the order of
 * drawing, so what is drawn in the same order every frame makes the smallest
 * file.
 * @param {Function} draw
 * @param {LottieRecordOptions} options
 * @returns {LottieRecording}
 */
bro.lottie.fromDrawing = function(draw, options) {};
