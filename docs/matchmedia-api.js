/**
 * =============================================================================
 * window.matchMedia(), MediaQueryList (CSSOM View subset)
 * =============================================================================
 *
 * Programmatic media-query evaluation that reuses the exact same evaluator
 * and MediaContext that filter the document's @media blocks (htmlayout), so
 * matchMedia and CSS can never disagree. Every realm, the app document, every
 * <iframe> sub-document, every secondary window opened with bro.window.open,
 * and every system panel: has its own matchMedia evaluating against ITS
 * document's context.
 *
 * @example
 *   const mql = window.matchMedia('(max-width: 600px)');
 *   console.log('Matches:', mql.matches, 'Media:', mql.media);
 *
 * Media features: width/height (min-/max- and range syntax), orientation,
 * prefers-color-scheme, and resolution (min-/max-, dppx / x / dpi / dpcm,
 * plus the -webkit-(min-|max-)device-pixel-ratio spellings) against
 * window.devicePixelRatio. A change of display scale (a window dragged
 * between a Retina and a 1x display) delivers `change` to resolution lists.
 *
 * @example
 *   const retina = matchMedia('(min-resolution: 2dppx)');
 *   retina.addEventListener('change', (ev) => redrawCanvases(ev.matches));
 *
 * @example
 *   const dark = matchMedia('(prefers-color-scheme: dark)');
 *   dark.addEventListener('change', (ev) => {
 *     console.log('dark mode:', ev.matches, 'query:', ev.media);
 *   });
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * The event a MediaQueryList dispatches when its query starts or stops
 * matching: a real Event (every Event member works, `target` and
 * `currentTarget` are the list), constructible as
 * `new MediaQueryListEvent('change', {matches, media})`.
 */
class MediaQueryListEvent extends Event {
  /** Whether the query matches now. @readonly @type {boolean} */
  matches;
  /** The serialized media query string. @readonly @type {string} */
  media;
}

/**
 * Stores information on a media query applied to a document, with support for
 * real-time listener updates. An EventTarget: addEventListener's options
 * (once, signal, capture) and dispatchEvent are EventTarget's own.
 */
class MediaQueryList extends EventTarget {

  /**
   * Evaluates if the current document media context matches the media query.
   * @readonly
   * @type {boolean}
   */
  matches;

  /**
   * The serialized media query string.
   * @readonly
   * @type {string}
   */
  media;

  /**
   * Event handler called when the matching status changes. Registered as a
   * listener the first time it is set, so it runs in that place among the
   * addEventListener listeners.
   * @type {EventHandler}
   */
  onchange;

  /**
   * Adds an event listener callback for media query changes.
   *
   * @param {string} type - Event type string ("change")
   * @param {EventListener} listener - Callback function
   * @param {*} [options] - Optional options object or capture boolean
   */
  addEventListener(type, listener, options) {}

  /**
   * Removes a previously registered media query change event listener.
   *
   * @param {string} type - Event type string ("change")
   * @param {EventListener} listener - Callback function to remove
   * @param {*} [options] - Optional options object or capture boolean
   */
  removeEventListener(type, listener, options) {}

  /**
   * Legacy alias for adding a change listener.
   *
   * @param {EventListener} listener - Callback function
   */
  addListener(listener) {}

  /**
   * Legacy alias for removing a change listener.
   *
   * @param {EventListener} listener - Callback function to remove
   */
  removeListener(listener) {}

}

/**
 * Evaluates a CSS media query string against the current document's media context
 * and returns a live `MediaQueryList`. Also exposed as `window.matchMedia(query)`.
 *
 * @param {string} query - Media query string (e.g. `'(prefers-color-scheme: dark)'`)
 * @returns {MediaQueryList}
 */
function matchMedia(query) {}


