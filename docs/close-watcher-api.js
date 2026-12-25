/**
 * =============================================================================
 * CloseWatcher - Escape for a component of the page's own
 * =============================================================================
 *
 * Escape goes to the newest thing it can close: a popover, a dialog, or a
 * CloseWatcher. A listener that cancels the keydown keeps it from all of them.
 *
 * <dialog closedby>: "any" is closed by Escape and by a press outside it,
 * "closerequest" by Escape alone, "none" by neither. Without the attribute a
 * modal dialog is "closerequest" and another "none". Each way is requestClose():
 * a `cancel` that can be prevented, then `close`.
 *
 * @example
 *   const watcher = new CloseWatcher();
 *   watcher.oncancel = (e) => { if (unsaved()) e.preventDefault(); };
 *   watcher.onclose = () => sidebar.classList.remove('open');
 *   closeButton.onclick = () => watcher.requestClose();
 */

/**
 * Events: `cancel`, which can be prevented, and `close`, once. Watches until it
 * is closed or destroyed.
 */
class CloseWatcher {

  /**
   * @param {Object} [options]
   * @param {AbortSignal} [options.signal]  destroys it
   */
  constructor(options) {}

  /**
   * What Escape does: `cancel`, and unless that is prevented, close().
   */
  requestClose() {}

  /**
   * Fires `close` with no `cancel` before it.
   */
  close() {}

  /**
   * Watches no longer, and fires nothing.
   */
  destroy() {}

  /**
   * @type {EventHandler}
   */
  oncancel;

  /**
   * @type {EventHandler}
   */
  onclose;

}
