/**
 * =============================================================================
 * Fullscreen - one element over the whole screen
 * =============================================================================
 *
 * `element.requestFullscreen()` shows an element over everything else of the
 * page, and makes the window fullscreen. It can be asked at any time, not only
 * from a click. The element is in the top layer, matches `:fullscreen`, and is
 * sized to the window whatever the page's CSS says; its `::backdrop` is black.
 * What is inside it is the page's to lay out.
 *
 * Escape ends it (unless the page prevents the keydown), and so does whatever
 * else takes the window out of fullscreen. A window that was fullscreen before
 * stays so. An element removed from the page is not fullscreen any more.
 *
 * Several can be fullscreen, each over the one before; `exitFullscreen()` takes
 * the last away.
 *
 * An element of an `<iframe>` takes the frame with it: the page's
 * `fullscreenElement` is the `<iframe>`. An `<appview>` needs the
 * `allowfullscreen` attribute, or `allow="fullscreen"`.
 *
 * `bro.window.fullscreen` (docs/window-api.js) is the window alone, with the
 * page as it is.
 *
 * Events, at the element and bubbling to its document (at the document when the
 * element has left it): `fullscreenchange`, `fullscreenerror`. They come before
 * the promise settles, `fullscreenElement` changes at once.
 *
 * @example
 *   button.onclick = () => document.fullscreenElement
 *       ? document.exitFullscreen()
 *       : player.requestFullscreen();
 *   document.addEventListener('fullscreenchange', () => {
 *     button.textContent = document.fullscreenElement ? 'Leave' : 'Fullscreen';
 *   });
 */

/**
 * Rejects with a TypeError for an element that is not in a document, a
 * `<dialog>`, an open popover, and where fullscreen is not allowed.
 * @returns {Promise<void>}
 */
Element.prototype.requestFullscreen = function() {};

/**
 * Rejects with a TypeError when nothing is fullscreen.
 * @returns {Promise<void>}
 */
document.exitFullscreen = function() {};

/**
 * The last element shown fullscreen, or null.
 * @readonly
 * @type {Element|null}
 */
document.fullscreenElement;

/**
 * False in an `<appview>` that was not allowed it.
 * @readonly
 * @type {boolean}
 */
document.fullscreenEnabled;
