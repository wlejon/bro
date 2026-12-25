/**
 * =============================================================================
 * View Transitions API Reference - document.startViewTransition
 * =============================================================================
 *
 * A change of the page, animated (CSS View Transitions 1, and the types and
 * classes of 2): the page is captured as it is, a callback changes it, and
 * the old pictures cross-fade to the new, each named element moving from
 * where it was to where it is.
 *
 * WHAT IS CAPTURED: every rendered element with a `view-transition-name`. The
 * UA sheet names the root `root`, so by default the whole page cross-fades.
 *   - A name is any identifier; `auto` makes one from the element's id, or
 *     from the element itself when it has none; `match-element` always from
 *     the element itself. Two elements with one name skip the transition
 *     (`ready` rejects with InvalidStateError).
 *   - A captured element is lifted out of the picture it is in: it is in no
 *     clip, opacity or filter of its ancestors' while the transition runs.
 *   - The old picture is what was painted, a canvas, a 3D scene, an iframe
 *     or a video in it as it was. The new one is live: the page goes on
 *     changing and drawing in it.
 *
 * THE PSEUDO-ELEMENTS, on the root element while it runs:
 *   ::view-transition                          over the page, the viewport's size
 *     ::view-transition-group(name)            moves and resizes from old to new
 *       ::view-transition-image-pair(name)
 *         ::view-transition-old(name)          fades out
 *         ::view-transition-new(name)          fades in
 *       ::view-transition-group-children(name) the groups in this one, if any
 *   Every group is in ::view-transition itself unless `view-transition-group`
 *   puts it in another's: `nearest` in that of the nearest named element
 *   around its own, a name in that one's, and `contain` keeps those of the
 *   element's named descendants in its own. A group in another moves with it,
 *   and is clipped where ::view-transition-group-children() clips.
 *   Style them as any others; `*` names all, `.class` those whose element has
 *   that `view-transition-class` (`card.tile` asks for both), `:only-child` an
 *   old or new picture without the other. The default is 0.25 s, ease; the
 *   duration, delay, timing function and fill mode given to a group reach its
 *   pictures. A group takes its element's mix-blend-mode and backdrop-filter.
 *   Groups are painted in the order of the elements, or by their z-index.
 *   :active-view-transition and :active-view-transition-type(a, b) match the
 *   root from startViewTransition until the end.
 *
 * IT ENDS when no animation of the pseudo-elements is running or paused and
 * every promise given to waitUntil() has settled. It
 * is skipped (the page is changed all the same, `ready` rejects, `finished`
 * resolves) by skipTransition() and by another startViewTransition
 * (AbortError), when the viewport changes size, the window loses the focus
 * (document.hidden), the root element is replaced or a captured element stops
 * being rendered (InvalidStateError), and when the callback's promise takes
 * more than 4 seconds (TimeoutError). The page stays as captured, and is not
 * redrawn, until the callback is done.
 *
 * LIMITS: only the page of the main window is animated; in an iframe, an
 * appview or a secondary window the callback runs and the transition is
 * skipped. Input goes to the page beneath as ever. There are no transitions of
 * one element (element.startViewTransition) and none between documents
 * (@view-transition).
 *
 * Headless: advanceTime(ms) drives it; it is captured at the next flush.
 *
 * @example
 *   // --- Cross-fade to another view -----------------------------------------
 *   document.startViewTransition(() => { showPage('settings'); });
 *
 * @example
 *   // --- A thumbnail that grows into the picture ----------------------------
 *   thumb.style.viewTransitionName = 'photo';
 *   const t = document.startViewTransition(() => {
 *     thumb.style.viewTransitionName = '';
 *     openViewer(photo);                    // whose <img> is named `photo`
 *   });
 *   await t.finished;
 *
 * @example
 *   // --- A direction, by type -----------------------------------------------
 *   // :root:active-view-transition-type(back)::view-transition-new(root) {
 *   //   animation-name: from-left;
 *   // }
 *   document.startViewTransition({ update: goBack, types: ['back'] });
 *
 * @example
 *   // --- A circular reveal, by script ---------------------------------------
 *   // ::view-transition-old(root), ::view-transition-new(root) {
 *   //   animation: none; mix-blend-mode: normal;
 *   // }
 *   await document.startViewTransition(toggleTheme).ready;
 *   document.documentElement.animate(
 *     { clipPath: ['circle(0px at 50% 50%)', 'circle(100% at 50% 50%)'] },
 *     { duration: 400, easing: 'ease-in', pseudoElement: '::view-transition-new(root)' });
 */

/**
 * Animate a change of the page. The callback is called later, in a task of
 * its own, once the page has been captured; always once, whatever becomes of
 * the transition.
 * @param {(() => any)|{update?: (() => any)|null, types?: Iterable<string>|null}} [options]
 *   the function that changes the page (the promise it returns is waited for),
 *   or that and the transition's types.
 * @returns {ViewTransition}
 * @throws {TypeError} when it is neither.
 */
document.startViewTransition = function(options) {};

/** The transition that is on, or null. @readonly @type {ViewTransition|null} */
document.activeViewTransition = null;

/**
 * One view transition; made by startViewTransition.
 * @class
 */
function ViewTransition() {}

/**
 * Fulfilled when the pseudo-elements are there and their animations about to
 * begin: the time to animate them from script. Rejected when the transition
 * is skipped before that, or the callback fails. A rejection nobody handles
 * is not reported.
 * @readonly @type {Promise<void>}
 */
ViewTransition.prototype.ready = null;

/**
 * Settled as the callback is: rejected with what it threw.
 * @readonly @type {Promise<void>}
 */
ViewTransition.prototype.updateCallbackDone = null;

/**
 * Fulfilled when the page is shown as it is now, the animation over or
 * skipped; rejected only when the callback fails.
 * @readonly @type {Promise<void>}
 */
ViewTransition.prototype.finished = null;

/**
 * What :active-view-transition-type() matches: a Set of strings, live.
 * @readonly @type {Set<string>}
 */
ViewTransition.prototype.types = null;

/** Go to the end at once. The callback is still called, if it has not been. */
ViewTransition.prototype.skipTransition = function() {};

/**
 * Keep the transition, its last frame showing, until the promise settles
 * either way: `finished` waits for every promise given and for the animations.
 * @param {Promise<any>} promise
 */
ViewTransition.prototype.waitUntil = function(promise) {};
