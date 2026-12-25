/**
 * =============================================================================
 * Cookies - document.cookie and cookieStore
 * =============================================================================
 *
 * An app's own cookies, kept with its localStorage: those with an expiry are in
 * `.cookies.json` there and outlast the run, the others go when bro does. They
 * belong to the app (`bro://app`); an <appview> has its own.
 *
 * No request carries them. A server's Set-Cookie answers to fetch() are not put
 * here, and these are not sent to it. For what an app keeps for itself,
 * localStorage or IndexedDB holds more and says so when it fails.
 *
 * A cookie's `path` is a folder of the app: a document sees those of its own
 * folder and of the ones above. No cookie lives longer than 400 days.
 *
 * @example
 *   document.cookie = 'theme=dark; max-age=2592000; path=/';
 *   document.cookie;                                    // 'theme=dark'
 *
 * @example
 *   await cookieStore.set({ name: 'theme', value: 'dark', expires: Date.now() + 86400000 });
 *   (await cookieStore.get('theme')).value;             // 'dark'
 *   cookieStore.onchange = (e) => { for (const c of e.changed) apply(c.name, c.value); };
 */

/**
 * `cookieStore`, in documents. Events: `change`, for the cookies this document
 * can see, whoever set them.
 */
class CookieStore {

  /**
   * @param {string|{name?: string, url?: string}} name  `url` can only be this
   *   document's own.
   * @returns {Promise<{name: string, value: string}|null>}
   */
  get(name) {}

  /**
   * All with that name, or all there are; the longest path first.
   * @param {string|{name?: string, url?: string}} [name]
   * @returns {Promise<Array<{name: string, value: string}>>}
   */
  getAll(name) {}

  /**
   * Rejects with a TypeError for what no cookie may be: a `;` or a control
   * character, `=` in the name, over 4096 bytes, another host's domain.
   * @param {string|{name: string, value: string, expires?: number, maxAge?: number, domain?: string, path?: string, sameSite?: string}} name
   *   expires: ms since 1970; maxAge: seconds from now (one of the two; with
   *   neither it goes when bro does). path: '/' by default.
   * @param {string} [value]
   * @returns {Promise<void>}
   */
  set(name, value) {}

  /**
   * @param {string|{name: string, domain?: string, path?: string}} name
   * @returns {Promise<void>}
   */
  delete(name) {}

  /**
   * @type {EventHandler}
   */
  onchange;

}

/**
 * The event of cookieStore's `change`.
 */
class CookieChangeEvent {

  /**
   * The cookies set: `{ name, value }`.
   * @readonly
   * @type {Array<Object>}
   */
  changed;

  /**
   * The cookies deleted: `{ name }`.
   * @readonly
   * @type {Array<Object>}
   */
  deleted;

}
