/**
 * =============================================================================
 * Navigation API - Hearing of, and answering, every navigation of a document
 * =============================================================================
 *
 * `navigation` is the document's session history with events. A `navigate` event
 * comes before anything that would take the document elsewhere: a link, a form,
 * `location`, `history`, or a method here. Cancelling it leaves the document
 * where it is, and `event.intercept({ handler })` has the page show the new URL
 * itself: the URL and the entry change, nothing is loaded, and the navigation is
 * done when the handler's promise is. Pages of the app (bro://app/) can be
 * intercepted, others cannot.
 *
 * Then follow `currententrychange` (on any change of entry), and in the end
 * `navigatesuccess`, or `navigateerror` when a handler failed or another
 * navigation began meanwhile, which also aborts `event.signal`.
 *
 * An entry's state is cloned as it is set and as it is read. Loading another
 * page of the app begins a new history. A frame keeps its entries over the pages
 * it shows, though not the states given here; going to one of another page loads
 * that page, and cannot be intercepted. Every navigate event can be cancelled, a traversal's
 * too; `formData`, `downloadRequest` and `navigation.activation` are null.
 *
 * @example
 *   navigation.addEventListener('navigate', (e) => {
 *       if (!e.canIntercept) return;
 *       e.intercept({ async handler() { show(await load(e.destination.url, { signal: e.signal })); } });
 *   });
 *   await navigation.navigate('/orders?page=2', { state: { page: 2 } }).finished;
 *   navigation.currentEntry.getState().page;   // 2
 *   await navigation.back().finished;
 */

/**
 * What navigate(), reload() and the traversals answer: `committed` once the
 * document is at the entry, `finished` once its handlers are done.
 * @typedef {Object} NavigationResult
 * @property {Promise<NavigationHistoryEntry>} committed
 * @property {Promise<NavigationHistoryEntry>} finished
 */

/**
 * `navigation`. Events: `navigate`, `navigatesuccess`, `navigateerror`,
 * `currententrychange`.
 */
class Navigation {

  /**
   * @returns {NavigationHistoryEntry[]}
   */
  entries() {}

  /**
   * @readonly
   * @type {NavigationHistoryEntry}
   */
  currentEntry;

  /**
   * The intercepted navigation whose handlers run now.
   * @readonly
   * @type {NavigationTransition|null}
   */
  transition;

  /**
   * @readonly
   * @type {boolean}
   */
  canGoBack;

  /**
   * @readonly
   * @type {boolean}
   */
  canGoForward;

  /**
   * @param {string} url
   * @param {Object} [options]
   * @param {*} [options.state]  the new entry's
   * @param {*} [options.info]   the navigate event's
   * @param {"auto"|"push"|"replace"} [options.history="auto"]
   * @returns {NavigationResult}
   */
  navigate(url, options) {}

  /**
   * @param {Object} [options]
   * @param {*} [options.state]
   * @param {*} [options.info]
   * @returns {NavigationResult}
   */
  reload(options) {}

  /**
   * To the entry with this key. Rejects with an InvalidStateError for none.
   * @param {string} key
   * @param {Object} [options]
   * @param {*} [options.info]
   * @returns {NavigationResult}
   */
  traverseTo(key, options) {}

  /**
   * @param {Object} [options]
   * @param {*} [options.info]
   * @returns {NavigationResult}
   */
  back(options) {}

  /**
   * @param {Object} [options]
   * @param {*} [options.info]
   * @returns {NavigationResult}
   */
  forward(options) {}

  /**
   * Gives the current entry a state, with no navigation.
   * @param {Object} options
   * @param {*} options.state
   */
  updateCurrentEntry(options) {}

}

/**
 * Event: `dispose`, once the history no longer has it.
 */
class NavigationHistoryEntry {

  /**
   * @readonly
   * @type {string}
   */
  url;

  /**
   * The place in the history: kept when the entry there is replaced.
   * @readonly
   * @type {string}
   */
  key;

  /**
   * @readonly
   * @type {string}
   */
  id;

  /**
   * -1 once it is disposed of.
   * @readonly
   * @type {number}
   */
  index;

  /**
   * @readonly
   * @type {boolean}
   */
  sameDocument;

  /**
   * @returns {*}
   */
  getState() {}

}

/**
 * `navigate`.
 */
class NavigateEvent {

  /**
   * @readonly
   * @type {"push"|"replace"|"reload"|"traverse"}
   */
  navigationType;

  /**
   * `url`, `key`, `id`, `index`, `sameDocument` and `getState()` of where it goes.
   * @readonly
   * @type {NavigationDestination}
   */
  destination;

  /**
   * @readonly
   * @type {boolean}
   */
  canIntercept;

  /**
   * A link that was clicked.
   * @readonly
   * @type {boolean}
   */
  userInitiated;

  /**
   * @readonly
   * @type {boolean}
   */
  hashChange;

  /**
   * Aborted when the navigation is cancelled, fails or is overtaken.
   * @readonly
   * @type {AbortSignal}
   */
  signal;

  /**
   * What the method that began it was given.
   * @readonly
   * @type {*}
   */
  info;

  /**
   * The link, or null.
   * @readonly
   * @type {Element|null}
   */
  sourceElement;

  /**
   * The page shows the URL itself. Afterwards the focus goes to the element with
   * `autofocus` or the body, and the page scrolls to the URL's fragment or the
   * top, unless these are "manual". May be called more than once.
   * @param {Object} [options]
   * @param {function(): (Promise<void>|void)} [options.handler]
   * @param {"after-transition"|"manual"} [options.focusReset]
   * @param {"after-transition"|"manual"} [options.scroll]
   */
  intercept(options) {}

  /**
   * Scrolls now instead of at the end; in a handler, once.
   */
  scroll() {}

}
