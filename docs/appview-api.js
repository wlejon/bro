/**
 * =============================================================================
 * HTMLAppViewElement (<appview>) - Another App, Running Inline
 * =============================================================================
 *
 * `<appview src="dir">` runs the folder app at `dir` inside this page, the way
 * helm runs its apps. The page hosts it as it hosts an `<iframe>` (its own
 * layer, input routed in, `width` / `height` / `reload()` / `capture()`), but
 * it is ANOTHER APP, a compartment of its own:
 *
 *   - It is who its `bro.json` says. `bro.app` inside it is its own (id, name,
 *     folders), and its grants are its own, settled from its manifest and the
 *     grant store, never this page's: the page's `files` does not pass to it.
 *     They hold for its Workers and for the images its markup and styles name.
 *   - Nothing mutable crosses. The page reaches it by message
 *     (`contentWindow` is a window that carries `postMessage` and `closed`
 *     only; `contentDocument` is null), and the app reaches the page the same
 *     way (`parent`, `top`). Its DOM nodes, canvases and other host objects
 *     are refused by this page's natives, and the page's by its.
 *   - The page may grant it functions: `expose(name, fn)` appears inside as
 *     `bro.app.host[name]`. A call clones its arguments into the page, runs
 *     `fn` there and clones the result back (a promise settles a promise of
 *     the app's). A function passed as an argument becomes a capability the
 *     other way.
 *   - Its permission prompts are the page's to draw: an undecided capability
 *     is a `permissionrequest` event at the element (below). Unhandled, bro's
 *     own dialog asks.
 *   - It cannot stall the page. It runs in time slices (8 ms) on a stack of
 *     its own: a timer, frame callback, message or script that runs longer
 *     yields and finishes over later frames, while the page goes on. Where
 *     the page waits on it (an event dispatched into it, a function it handed
 *     the page), it must finish within a second, or bro stops it and fires
 *     `terminated` at the element with the reason; `start()` runs it again.
 *   - Its mistakes reach the page, not past it. An exception nothing caught
 *     is an `apperror` event and the app runs on, as a web page does. A job
 *     still running after 5 s (yielding all the while) makes `responding`
 *     false and fires `unresponsive`, and `responsive` when it finishes; the
 *     page may `stop()` it. A stopped app's view shows an error card naming
 *     the app, the reason and where it was, unless the page cancels
 *     `terminated` to draw its own; the card goes when the app runs again.
 *   - What it held is let go when it stops (`stop()`, termination, removal):
 *     its timers, Workers, sound, watchers and child processes
 *     (`<terminal>`, `child_process`).
 *
 * Not in an app's view, nor in a frame inside one: `getContext('webgl')`,
 * `getContext('webgl2')`, `getContext('webgpu')`, `getContext('scene')` and
 * `getContext('kernel')` answer null, and there is no `navigator.gpu`.
 *
 * An `<iframe>` of the page's own folder is the page's own app, and reaches
 * and is reached as a same-origin frame is on the web (docs/iframe-api.js).
 *
 * @example
 *   const view = document.createElement('appview');
 *   view.expose('notify', (text) => showToast(text));
 *   view.addEventListener('permissionrequest', (e) => {
 *     e.preventDefault();               // the page asks in its own time
 *     askUser(e.detail).then((yes) => (yes ? e.allow() : e.deny()));
 *   });
 *   view.src = '../music';
 *   document.body.appendChild(view);
 *   // Inside the app: bro.app.host.notify('now playing');
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * An app running inline in this page.
 */
class HTMLAppViewElement extends HTMLIFrameElement {

  /**
   *  The app's folder. Setting it loads that app in place of the running one.
   * @type {string}
   */
  src;

  /**
   *  The app's window as this page may reach it: `postMessage(message,
   *  targetOrigin?, transfer?)` and `closed`; null while it is not running.
   * @readonly
   * @type {{postMessage: function(*, string=, Array=): void, closed: boolean}|null}
   */
  contentWindow;

  /**
   *  Always null: another app's document is not this page's to reach.
   * @readonly
   * @type {null}
   */
  contentDocument;

  /**
   *  Whether the app is running (loaded and not stopped).
   * @readonly
   * @type {boolean}
   */
  running;

  /**
   *  False while one job of the app's has run 5 s without finishing (it
   *  yields, so the page goes on; `unresponsive` fired), true otherwise;
   *  null while it is not running.
   * @readonly
   * @type {boolean|null}
   */
  responding;

  /**
   *  The app's id (its manifest's, else its canonical folder's); null while
   *  it is not running.
   * @readonly
   * @type {string|null}
   */
  appId;

  /**
   *  The app's name; null while it is not running.
   * @readonly
   * @type {string|null}
   */
  appName;

  /**
   *  What the app declares and holds, or null while it is not running.
   * @readonly
   * @type {{declared: string[], granted: string[], denied: string[], undecided: string[]}|null}
   */
  permissions;

  /**
   *  Slice overrun telemetry for this app compartment, or null while it is not running.
   * @readonly
   * @type {{running: boolean, responding: boolean, overruns: number, longestOverrunMs: number, longestOverrunSite: string}|null}
   */
  stats;

  /**
   *  Starts the app after `stop()`.
   */
  start() {}

  /**
   *  Stops the app: what it holds open is closed, its realm goes, and its
   *  window reads `closed`. What the page exposed stays for its next start.
   */
  stop() {}

  /**
   *  Records the user's answer about one of the app's capabilities, from a
   *  prompt the page drew itself, as bro's own dialog's answer is recorded.
   * @param {string} capability e.g. 'files', 'net', 'sys.audio'
   * @param {boolean} allow
   */
  decide(capability, allow) {}

  /**
   *  Grants the app a function of this page's, as `bro.app.host[name]`
   *  inside it, called across the membrane. Exposing a name again replaces
   *  the function. Kept across `stop()` / `start()` and `reload()`.
   * @param {string} name
   * @param {Function} fn
   */
  expose(name, fn) {}
}

/**
 * Dispatched at the `<appview>` (in this page) when bro stopped the app: it
 * did not return within a second where the page waits on it, or its stack
 * ended on a host error. The view is stopped (`running` false); `start()`
 * runs the app again. Cancelable: unless the page calls `preventDefault()`,
 * the view shows bro's error card (the app's name, the reason, the site)
 * until the app runs again.
 *
 * @example
 *   view.addEventListener('terminated', (e) => {
 *     e.preventDefault();               // the page draws its own
 *     showErrorCard(`${view.appName} was stopped: ${e.detail.reason}`, e.detail.site);
 *   });
 */
class AppViewTerminatedEvent extends CustomEvent {
  /**
   * `site`: where the app was when it was stopped, innermost frame first (one
   * per line), or "".
   * @type {{reason: string, site: string}}
   */
  detail;
}

/**
 * Dispatched at the `<appview>` (in this page) for each exception of the
 * app's that nothing caught (its own `error` listeners did not handle it).
 * The app runs on.
 */
class AppViewErrorEvent extends CustomEvent {
  /** @type {{error: string}} the error as an uncaught error prints */
  detail;
}

/**
 * `unresponsive` / `responsive` (CustomEvent, no detail): one job of the
 * app's has run 5 s without finishing, and later did. See `responding`.
 */

/**
 * Dispatched at the `<appview>` (in this page) when the app uses a
 * capability it declared and the user has not decided. Answered in the
 * listener with `allow()` or `deny()`, that is the user's answer. With
 * `preventDefault()` and no answer, the page asks in its own time: the use is
 * refused meanwhile, and a later `allow()` / `deny()` is recorded. With no
 * listener answering, bro's own dialog asks.
 */
class AppViewPermissionRequestEvent extends CustomEvent {
  /**
   * @type {{capability: string, question: string, what: string, app: string}}
   */
  detail;

  /** The user allows it. */
  allow() {}

  /** The user refuses it. */
  deny() {}
}
