/**
 * =============================================================================
 * Popovers and interest invokers
 * =============================================================================
 *
 * An element with `popover` is shown in the top layer by showPopover(), by a
 * button (`popovertarget`, or `commandfor` with `command`: form-controls-api.js),
 * or by interest. "auto" closes at a press outside it, at Escape, and when
 * another auto popover opens that is not inside it; "hint" does too, but opening
 * one leaves the auto popovers open and closes only other hints; "manual" is
 * closed by the page alone. `beforetoggle` comes before either change, `toggle`
 * after it, :popover-open matches meanwhile.
 *
 * `interestfor="id"` on a button, <a> or <area>: once the pointer has rested on
 * it, or it has had the focus from the keyboard, the element with that id gets
 * an `interest` event, and is shown if it is a popover. Once neither the
 * invoker nor that element has had either for a while it gets `loseinterest`,
 * and is hidden. Both are InterestEvents, whose `source` is the invoker, and
 * preventing one leaves things as they are. How long it takes is the invoker's
 * CSS `interest-delay-start` and `interest-delay-end`, or both as
 * `interest-delay`: a time, or `normal`, half a second.
 *
 * @example
 *   <button interestfor="tip" style="interest-delay: .2s">Save</button>
 *   <div id="tip" popover="hint">Writes the file</div>
 *   tip.addEventListener('interest', (e) => { tip.textContent = e.source.dataset.tip; });
 */

/**
 * What every HTML element has.
 */
class PopoverElement {

  /**
   * @type {"auto"|"hint"|"manual"|null}
   */
  popover;

  /**
   * Throws a NotSupportedError without the attribute, an InvalidStateError for
   * an element that is not in the page.
   * @param {Object} [options]
   * @param {HTMLElement} [options.source]  what it is nested in, as a button that opens it is
   */
  showPopover(options) {}

  hidePopover() {}

  /**
   * @param {boolean|{force?: boolean, source?: HTMLElement}} [options]
   * @returns {boolean} whether it is open now
   */
  togglePopover(options) {}

}

/**
 * On a button, a link and an <area>.
 */
class InterestInvokerElement {

  /**
   * The element `interestfor` names.
   * @type {Element|null}
   */
  interestForElement;

}
