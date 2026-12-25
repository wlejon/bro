/**
 * =============================================================================
 * BroadcastChannel - One message to every page and worker of the app
 * =============================================================================
 *
 * Channels of one name hear each other wherever they are in the running app:
 * the page, its iframes, its windows, and their workers. An <appview> is an app
 * of its own. Messages are cloned as postMessage's are; a channel does not hear
 * its own.
 *
 * @example
 *   const channel = new BroadcastChannel('settings');
 *   channel.onmessage = (e) => apply(e.data);
 *   channel.postMessage({ theme: 'dark' });     // to all the others
 *   channel.close();
 */

/**
 * Events: `message`, and `messageerror` for one that could not be read here.
 */
class BroadcastChannel {

  /**
   * @param {string} name
   */
  constructor(name) {}

  /**
   * @readonly
   * @type {string}
   */
  name;

  /**
   * Throws an InvalidStateError once closed, a DataCloneError for what cannot
   * be cloned.
   * @param {*} message
   */
  postMessage(message) {}

  /**
   * Hear no more, and let the channel go. An open one is kept until its page or
   * worker ends.
   */
  close() {}

  /**
   * @type {EventHandler}
   */
  onmessage;

  /**
   * @type {EventHandler}
   */
  onmessageerror;

}
