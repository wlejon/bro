/**
 * =============================================================================
 * Shared and Service Workers, Caches and Locks - What an app's pages share
 * =============================================================================
 *
 * SharedWorker, navigator.serviceWorker, caches (CacheStorage) and
 * navigator.locks, for one app: its page, its iframes, its windows and their
 * workers.
 *
 * Origin and scope. An app is one origin, `bro://app`, and its folder is
 * `bro://app/`: the file `<app>/js/a.js` is `bro://app/js/a.js`, and the page
 * `index.html` is `bro://app/`. A scope is the start of such a URL, so it names
 * a folder. A worker script controls its own folder and what is below it, by
 * default all of it: `sw.js` beside index.html controls the app, `js/sw.js`
 * only documents under `bro://app/js/`. No header widens that. An <appview> is
 * an app of its own, with its own caches, locks and shared workers, and may not
 * register a service worker.
 *
 * On disk. Registrations and caches are in the app's data folder
 * (bro.app.dataDir), or in the app's own folder when it has none:
 * `.service-workers.json` and `.caches/`. They stay until the app removes them.
 *
 * A service worker's life:
 *   - register() runs the script and fires `install`. The worker then waits
 *     while an older one controls a page, or takes over at once when there is
 *     none or it called skipWaiting(); `activate` follows.
 *   - A page is controlled from its next load on, or at once when the worker
 *     calls clients.claim(). A reload also lets a waiting worker take over.
 *   - After each load of a controlled page its script, and what it brought in
 *     with importScripts, is compared with the files: a changed one is
 *     installed as a new version. register() with the same script and scope
 *     does not compare; `update()` does.
 *   - Its thread starts when an event needs it and ends after 30 seconds
 *     without one, so keep nothing in its globals. An event that has not
 *     settled after 5 minutes ends it.
 *   - An app that has never registered one starts no thread for it and its
 *     loads go straight to the files.
 *
 * What `fetch` sees: fetch() and XMLHttpRequest of controlled pages and their
 * workers, and of the app's page its document, classic and entry module
 * scripts, stylesheets, images, fonts, <video> and <audio>. Not seen: the files
 * a module `import`s, what an iframe or another window loads for itself, files
 * of a mounted folder outside the app loaded by the page, blob: and data: URLs,
 * WebSockets. A load of the page's own that has had no answer in 10 seconds
 * goes on without the worker. An answer is handed over whole once its body
 * has ended.
 *
 * A worker's own fetches go to the files and the network. `console` output of
 * these workers goes to the app's log.
 *
 * @example
 *   // --- index.html: works without the network from the second start --------
 *   await navigator.serviceWorker.register('sw.js');
 *   await navigator.serviceWorker.ready;
 *
 *   // --- sw.js ---------------------------------------------------------------
 *   self.addEventListener('install', (e) => {
 *     e.waitUntil(caches.open('v1').then((c) => c.add('https://example.com/data.json')));
 *   });
 *   self.addEventListener('activate', (e) => e.waitUntil(clients.claim()));
 *   self.addEventListener('fetch', (e) => {
 *     e.respondWith(caches.match(e.request).then((hit) => hit || fetch(e.request)));
 *   });
 *
 * @example
 *   // --- One connection for every window -------------------------------------
 *   const shared = new SharedWorker('hub.js');
 *   shared.port.onmessage = (e) => show(e.data);
 *   shared.port.postMessage('hello');
 *   // hub.js
 *   onconnect = (e) => {
 *     const port = e.ports[0];
 *     port.onmessage = (m) => port.postMessage('got ' + m.data);
 *   };
 *
 * @example
 *   // --- One writer at a time, across windows and workers --------------------
 *   await navigator.locks.request('save', async () => { await writeSave(); });
 */

/**
 * A worker that every document of the app naming the same script and name
 * shares. It ends when the last of them has gone. `error` fires when its
 * script cannot be read or throws; the next `new SharedWorker` starts it anew.
 */
class SharedWorker {

  /**
   * @param {string|URL} url  As for `new Worker` (docs/worker-api.js).
   * @param {string|{name?: string, type?: string}} [options] The name, or
   *   name and type ('classic' or 'module').
   */
  constructor(url, options) {}

  /**
   * The document's end; the worker gets the other as `event.ports[0]` of
   * `connect`. Setting `onmessage` starts it; with addEventListener call
   * `port.start()`.
   * @readonly
   * @type {MessagePort}
   */
  port;

  /**
   * @type {EventHandler}
   */
  onerror;

}

/**
 * `navigator.serviceWorker`, in documents. Events: `controllerchange`,
 * `message` (what a service worker sent with client.postMessage).
 */
class ServiceWorkerContainer {

  /**
   * The worker that controls this document, or null.
   * @readonly
   * @type {ServiceWorker|null}
   */
  controller;

  /**
   * The registration this document is in the scope of, once it has an active
   * worker.
   * @readonly
   * @type {Promise<ServiceWorkerRegistration>}
   */
  ready;

  /**
   * Resolves once the script has run and `install` is about to fire. Rejects
   * with a TypeError when the script cannot be read or throws, and with a
   * SecurityError for a file outside the app, a scope outside the script's
   * folder, or a call from an appview.
   * @param {string|URL} url  Relative to the document.
   * @param {{scope?: string, type?: string, updateViaCache?: string}} [options]
   *   type: 'classic' (default) or 'module'. updateViaCache is kept and
   *   reported; the files are always read afresh.
   * @returns {Promise<ServiceWorkerRegistration>}
   */
  register(url, options) {}

  /**
   * @param {string|URL} [url]  This document when left out.
   * @returns {Promise<ServiceWorkerRegistration|undefined>} The one with the
   *   longest scope the URL is in.
   */
  getRegistration(url) {}

  /**
   * @returns {Promise<ServiceWorkerRegistration[]>}
   */
  getRegistrations() {}

  /**
   * Have messages delivered before the document has been parsed; setting
   * `onmessage` does it too.
   */
  startMessages() {}

}

/**
 * Events: `updatefound`, as a new version begins to install.
 */
class ServiceWorkerRegistration {

  /**
   * @readonly
   * @type {string}
   */
  scope;

  /**
   * @readonly
   * @type {string}
   */
  updateViaCache;

  /**
   * @readonly
   * @type {ServiceWorker|null}
   */
  installing;

  /**
   * @readonly
   * @type {ServiceWorker|null}
   */
  waiting;

  /**
   * @readonly
   * @type {ServiceWorker|null}
   */
  active;

  /**
   * Compare the script and its imports with the files, and install them when
   * they have changed.
   * @returns {Promise<ServiceWorkerRegistration>}
   */
  update() {}

  /**
   * Remove it: at once, or when the last document it controls has gone.
   * @returns {Promise<boolean>} false when it was removed already.
   */
  unregister() {}

}

/**
 * One version of a service worker. Events: `statechange`.
 */
class ServiceWorker {

  /**
   * @readonly
   * @type {string}
   */
  scriptURL;

  /**
   * 'parsed', 'installing', 'installed', 'activating', 'activated' or
   * 'redundant'.
   * @readonly
   * @type {string}
   */
  state;

  /**
   * Fires `message` in the worker, starting it if need be.
   * @param {*} message
   * @param {Array<Object>|{transfer: Array<Object>}} [transfer]
   */
  postMessage(message, transfer) {}

}

/**
 * A service worker's global, `self`. It has what a Worker has but
 * `postMessage`, and `registration`, `serviceWorker`, `clients`, `caches`.
 * Events: `install`, `activate`, `fetch`, `message`; each can be extended with
 * `event.waitUntil(promise)`.
 */
class ServiceWorkerGlobalScope {

  /**
   * Take over without waiting for the older version's pages to go.
   * @returns {Promise<void>}
   */
  skipWaiting() {}

}

/**
 * `fetch` in a service worker. Without respondWith() the load goes on as if
 * there were no worker.
 */
class FetchEvent {

  /**
   * `destination` is 'document', 'script', 'style', 'image', 'font' or 'video'
   * for the page's own loads, '' for fetch() and XMLHttpRequest.
   * @readonly
   * @type {Request}
   */
  request;

  /**
   * @readonly
   * @type {string}
   */
  clientId;

  /**
   * Settles once the answer has been given.
   * @readonly
   * @type {Promise<void>}
   */
  handled;

  /**
   * To be called while the event is dispatched. A rejected promise, or
   * anything but a Response, fails the load.
   * @param {Response|Promise<Response>} response
   */
  respondWith(response) {}

  /**
   * Keep the worker running until `promise` settles.
   * @param {Promise} promise
   */
  waitUntil(promise) {}

}

/**
 * `clients`, in a service worker.
 */
class Clients {

  /**
   * @param {string} id
   * @returns {Promise<Client|undefined>}
   */
  get(id) {}

  /**
   * The documents, the focused one first, or with `type` the workers.
   * @param {{includeUncontrolled?: boolean, type?: string}} [options] type:
   *   'window' (default), 'worker', 'sharedworker' or 'all'
   * @returns {Promise<Client[]>}
   */
  matchAll(options) {}

  /**
   * Control every document in the scope now.
   * @returns {Promise<void>}
   */
  claim() {}

  /**
   * Opens a folder of the app as a window, as window.open does.
   * @param {string|URL} url
   * @returns {Promise<null>} null: the new window is not waited for; find it
   *   with matchAll().
   */
  openWindow(url) {}

}

/**
 * A document (a WindowClient) or worker of the app.
 */
class Client {

  /**
   * @readonly
   * @type {string}
   */
  id;

  /**
   * @readonly
   * @type {string}
   */
  url;

  /**
   * 'window', 'worker' or 'sharedworker'.
   * @readonly
   * @type {string}
   */
  type;

  /**
   * 'top-level', 'nested' (an iframe), 'auxiliary' (another window) or 'none'.
   * @readonly
   * @type {string}
   */
  frameType;

  /**
   * Fires `message` at the document's navigator.serviceWorker. A worker has
   * none to hear it.
   * @param {*} message
   * @param {Array<Object>|{transfer: Array<Object>}} [transfer]
   */
  postMessage(message, transfer) {}

}

/**
 * A Client that is a document.
 */
class WindowClient extends Client {

  /**
   * @readonly
   * @type {string}
   */
  visibilityState;

  /**
   * @readonly
   * @type {boolean}
   */
  focused;

  /**
   * @returns {Promise<WindowClient>}
   */
  focus() {}

  /**
   * @param {string|URL} url  In the app; another resolves to null and does nothing.
   * @returns {Promise<null>}
   */
  navigate(url) {}

}

/**
 * `caches`, in documents and workers: named stores of responses.
 */
class CacheStorage {

  /**
   * @param {string} name  Made when there is none.
   * @returns {Promise<Cache>}
   */
  open(name) {}

  /**
   * @param {string} name
   * @returns {Promise<boolean>}
   */
  has(name) {}

  /**
   * @param {string} name
   * @returns {Promise<boolean>} Whether there was one.
   */
  delete(name) {}

  /**
   * @returns {Promise<string[]>} In the order they were made.
   */
  keys() {}

  /**
   * The first match in any cache.
   * @param {Request|string|URL} request
   * @param {Object} [options] As for Cache.match, and `cacheName` to look in one.
   * @returns {Promise<Response|undefined>}
   */
  match(request, options) {}

}

/**
 * One store. Only GET requests for http(s) and bro://app/ URLs are kept. A
 * write the disk has no room for rejects with a QuotaExceededError.
 */
class Cache {

  /**
   * @param {Request|string|URL} request
   * @param {{ignoreSearch?: boolean, ignoreMethod?: boolean, ignoreVary?: boolean}} [options]
   * @returns {Promise<Response|undefined>}
   */
  match(request, options) {}

  /**
   * @param {Request|string|URL} [request]  Everything when left out.
   * @param {Object} [options]
   * @returns {Promise<Response[]>}
   */
  matchAll(request, options) {}

  /**
   * Keep `response`, in place of what matched. Its body is read.
   * @param {Request|string|URL} request
   * @param {Response} response  Not a 206, and not one with `Vary: *`.
   * @returns {Promise<void>}
   */
  put(request, response) {}

  /**
   * Fetch and keep. Rejects when the answer is not a 2xx.
   * @param {Request|string|URL} request
   * @returns {Promise<void>}
   */
  add(request) {}

  /**
   * The same for several; none is kept unless all arrive.
   * @param {Array<Request|string|URL>} requests
   * @returns {Promise<void>}
   */
  addAll(requests) {}

  /**
   * @param {Request|string|URL} request
   * @param {Object} [options]
   * @returns {Promise<boolean>} Whether there was one.
   */
  delete(request, options) {}

  /**
   * @param {Request|string|URL} [request]
   * @param {Object} [options]
   * @returns {Promise<Request[]>} Oldest first.
   */
  keys(request, options) {}

}

/**
 * `navigator.locks`, in documents and workers. A lock is let go when what the
 * callback returned settles, or when its document or worker goes. Locks are
 * within the running app, not between two runs of it.
 */
class LockManager {

  /**
   * @param {string} name  Not starting with '-'.
   * @param {{mode?: string, ifAvailable?: boolean, steal?: boolean, signal?: AbortSignal}} [options]
   *   mode: 'exclusive' (default) or 'shared'. ifAvailable: call back with null
   *   rather than wait. steal: take it from whoever holds it, whose request
   *   rejects with an AbortError. signal: stop waiting.
   * @param {function((Lock|null)): *} callback
   * @returns {Promise<*>} What the callback returned.
   */
  request(name, options, callback) {}

  /**
   * @returns {Promise<{held: Object[], pending: Object[]}>} Each
   *   `{ name, mode, clientId }`.
   */
  query() {}

}
