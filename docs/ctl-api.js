/**
 * bro.ctl: first-class agent-control IPC from JavaScript (docs/agent-view.md).
 *
 * Speaks the same brolink control protocol as `bro-ctl`, supporting persistent
 * pipelined connections (`connect` + `batchSync`), structured JSON `@view`
 * queries (`view --json`), causal actor tags (`--actor` / `--exclude-actor`),
 * and non-blocking long-poll watches (`view --wait` via `watch()`).
 *
 * Works in both windowed `bro` (helm / desktop agents) and `bro-headless`.
 * Reaching another engine's control socket requires the `spawn` or `net`
 * permission in windowed apps (docs/apps.md, Permissions).
 *
 * Main realm only. Reading `bro.ctl` the first time compiles it.
 */

/**
 * @typedef {Object} CtlViewWindow
 * @property {string} handle      window handle (`w0`, `w1`, ...)
 * @property {string} appId       app id
 * @property {string} title       window title
 * @property {string} flags       raw flag string (`*` focused)
 * @property {boolean} focused    true if this window has keyboard focus
 * @property {string} [extra]     window notes (e.g. `min`, `no view`)
 * @property {{x:number,y:number,w:number,h:number}} [rect]
 */

/**
 * @typedef {Object} CtlViewItem
 * @property {string} handle      element handle (`0.12`, `3.6`, ...)
 * @property {number} depth       nesting depth under its window
 * @property {string} role        ARIA / semantic role (`button`, `textbox`, `dialog`, ...)
 * @property {string} flags       raw flag string (`*`, `!`, `@`, `^`)
 * @property {'main'|'dialog'|'toast'} scope  modal containment scope
 * @property {boolean} inDialog   true if inside a `dialog`
 * @property {boolean} enabled    false when disabled (`!`)
 * @property {boolean} selected   true when checked / selected / pressed / current (`*`)
 * @property {boolean} focused    true when element has keyboard focus (`@`)
 * @property {boolean} expanded   true when expanded (`^`)
 * @property {string} name        accessible name
 * @property {string|null} value  field value when present, else null
 * @property {string} [extra]     paging / state notes
 * @property {{x:number,y:number,w:number,h:number}} [rect]  present when `--rects` was passed
 */

/**
 * @typedef {Object} CtlViewSnapshot
 * @property {string} rev         revision tag (`r1`, `r2`, ...)
 * @property {boolean} unchanged  true when nothing changed since `--since`
 * @property {boolean} [excludedSelf]  true when all changes since `--since` came from `--exclude-actor`
 * @property {string} [since]     base revision when diffing (`rN`)
 * @property {boolean} [full]     true when `--since` expired and a full snapshot was returned
 * @property {string} [actor]     causal actor tag of the latest revision
 * @property {CtlViewWindow[]} [windows]
 * @property {CtlViewItem[]} [items]
 * @property {CtlViewItem[]} [added]
 * @property {string[]} [removed]
 * @property {CtlViewItem[]} [changed]
 */

/**
 * Persistent local brolink control socket handle returned by `bro.ctl.connect()`.
 */
class CtlClient {
  /** Resolved local socket path. @type {string} */
  get endpoint() { return ''; }

  /** True once `close()` has been called or the peer disconnected. @type {boolean} */
  get closed() { return false; }

  /**
   * Synchronously send one control command (as an argv array or varargs) and
   * return the raw reply string. Throws on transport or command error.
   * @param {string[]|string} argv
   * @returns {string}
   */
  callSync(argv) { return ''; }

  /** Close the underlying socket. */
  close() {}
}

/** True when `bro.ctl` is available in this runtime. */
bro.ctl.available = true;

/**
 * List local control endpoint names currently listening (e.g. `['display', 'calculator-1234']`).
 * @returns {string[]}
 */
bro.ctl.list();

/**
 * Resolve an endpoint name (`''` for session display, `'self'` for in-process,
 * `'calculator-1234'`, or a full socket path) to its local socket address (or `''`
 * when resolved in-process).
 * @param {string} [nameOrPath]
 * @returns {string}
 */
bro.ctl.resolve('display');

/**
 * Open a persistent `CtlClient` to an endpoint name or socket path.
 * Returns `null` if the endpoint is unreachable or resolves in-process.
 * @param {string} nameOrPath
 * @returns {CtlClient|null}
 */
const client = bro.ctl.connect('calculator-1234');
const viewJson = JSON.parse(client.callSync(['view', '--json']));
client.callSync(['set', '0.6', '19*7', '--submit', '--if-changed', '--actor=agent']);
client.close();

/**
 * Pipeline one command onto each `CtlClient` in `clients` in parallel (writes all
 * requests first, then collects every reply in order). Ideal for multi-window ticks.
 * @param {CtlClient[]} clients
 * @param {string[][]} argvs
 * @returns {string[]}
 */
bro.ctl.batchSync([client], [['view', '--since=r1', '--exclude-actor=agent', '--json']]);

/**
 * Run a control command asynchronously without blocking the frame loop.
 * Supports long-poll commands such as `['view', '--since=r4', '--wait=10', '--json']`.
 * @param {string[]} argv
 * @param {{endpoint?: string}} [options]
 * @returns {Promise<string>}
 */
bro.ctl.call(['view', '--json'], { endpoint: '' });

/**
 * Push-style observer built on `view --since=rN --wait=<secs>`. Invokes `fn` on
 * each non-empty change (parsed `CtlViewSnapshot` when `json !== false`, or raw
 * `@view` text when `json: false`) until `stop()` is called.
 * @param {(snapshot: CtlViewSnapshot|string) => void} fn
 * @param {{endpoint?: string, wait?: number, json?: boolean, excludeActor?: string, since?: string}} [options]
 * @returns {{stop(): void}}
 */
const watcher = bro.ctl.watch((snap) => console.log(snap.rev), {
  endpoint: '',
  wait: 5,
  json: true,
  excludeActor: 'clockwork',
});
watcher.stop();
