// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * =============================================================================
 * Worker - Web Workers Dedicated Background Execution
 * =============================================================================
 *
 * Dedicated background thread running an isolated JavaScript runtime
 * communicating via structured clone postMessage/onmessage.
 *
 * A worker has `bro.dynamics` (worlds of its own, dynamics-api.js),
 * beside `bro.net`, `bro.server`, `bro.motion`, `bro.vision` and the sibling
 * libraries' compute APIs; the engine-bound namespaces (the scene, window,
 * settings, time, audio) are the page's alone.
 *
 * A worker made with `{ type: 'module' }` runs its script as a module: its
 * top-level declarations are its own. Without it the script is a classic
 * script, as on the web: its top-level `var` and function declarations are
 * properties of `self`. `import` / `export` work in either, and top-level
 * `await` works in either (its messages wait until the top level finishes,
 * as in a module worker).
 *
 * `importScripts(...urls)` in a classic worker runs each script in the
 * worker's global scope, in order, before it returns (each a classic
 * script, its top-level `var`s properties of `self`): a path (relative to the
 * worker script's folder), a file: or bro://app/ URL, or a blob: / data: URL.
 * A script that cannot be read throws a NetworkError DOMException; a script's
 * own throw propagates.
 *
 * Event loop: each message, and each due timer, is a task followed by a
 * microtask checkpoint (a promise a timer resolves continues before the next
 * timer runs). `setTimeout(fn, 0)` runs on the worker's next turn - well under
 * a millisecond (50 chained zero timers take ~0-1 ms), so yielding to the loop
 * with `await new Promise(r => setTimeout(r, 0))` is cheap - and an idle
 * worker sleeps until its next timer, message, or `Atomics.notify` wakeup
 * on `Atomics.waitAsync` (and releases idle JS heap / compiled bodies once
 * quiescent). Timers run on real time.
 *
 * Termination & fault isolation: each Worker runs inside an isolated bronze
 * compartment so `worker.terminate()` preempts tight JS loops and blocks on
 * `Atomics.wait` promptly, and any runtime fault terminates only the Worker
 * (delivering an `error` event to the host page). `terminate()`, a reload and
 * the end of the page do not wait for the Worker: one in a long native call (a
 * model loading) ends when the call returns, and nothing it does until then
 * reaches the page. The app quitting gives its Workers a second in all to stop,
 * and then ends without those still in such a call.
 *
 * An error nothing caught in a worker, out of its script, a message handler or a
 * listener, or given to `reportError(e)`, is an `error` event there first. Its
 * `onerror` is called as the window's is, `(message, filename, lineno, colno,
 * error)`, and a listener gets the event, with `error`. Answering true from
 * `onerror`, or `preventDefault()`, ends it there; otherwise the page's Worker
 * hears `error`, with the message and file but not `error` itself.
 *
 * `self.name` is the `name` it was made with, `self.location` (a
 * WorkerLocation) its script's URL: `bro://app/...` for one in the app's folder,
 * with the query and fragment `new Worker` was given, a file: URL for another, or
 * the blob: or data: URL. `self.origin` is 'bro://app'. ErrorEvent, ProgressEvent,
 * PromiseRejectionEvent and DOMException's codes are as on the page.
 *
 * `performance.now()` runs on real time from the worker's start, `timeOrigin`,
 * and so do its timers; the page's follows its frames. `PerformanceObserver`,
 * marks, measures and a `resource` entry for each fetch the worker makes are its
 * own (docs/performance-api.js); a confined worker has marks and measures only.
 *
 * Listeners on either side take `once`, `signal` and objects with
 * `handleEvent`. A message that does not read back in the realm it was sent to
 * is `messageerror`.
 *
 * `process.exit()` in a worker ends that worker, not the app.
 *
 * A worker, and a SharedWorker, can make workers of its own with `new Worker`: a
 * relative path is of the worker script's folder, messages and errors go to the
 * worker that made it, and it ends when that one does. A confined worker and a
 * service worker have no `Worker`.
 *
 * A worker has `navigator.storage` and takes file system handles posted to it;
 * `createSyncAccessHandle` is only here (docs/file-system-api.js).
 *
 * `caches` and `navigator.locks` are the page's own, in a worker too, and a
 * service worker that controls the worker's script answers its fetches
 * (docs/service-worker-api.js, which has SharedWorker as well).
 *
 * Confined workers: `{ confined: true }` is for code the app did not write (a
 * player's, a model's). Such a worker has the language, `postMessage` and
 * `close`, timers, `console`, `URL`, text encoding, base64, random bytes,
 * `AbortController`, `structuredClone`, events, `MessageChannel`, the geometry
 * classes, `ImageBitmap`, and of `bro` only `math`, `mesh`, `rigging`, `ai`,
 * `dynamics` and `creature.flesh`. There is no `fetch`, `require`, `process`, file, socket,
 * database or model in it to find, under any name. What takes a path
 * (`import`, `importScripts`, `Mesh.load`) reads only under the app's folder
 * and its asset mounts, links followed, and nothing is written, whatever
 * permissions the app itself was granted: a refusal is an Error with code
 * 'EACCES'. It holds no limit on time or memory: `terminate()` stops one that
 * runs on, tight loops included.
 *
 * Zero-copy SharedArrayBuffer pipelines: TypedArray views over a
 * `SharedArrayBuffer` pass their backing pointer directly to `WebGL`,
 * `bro.kernel`, `bro.tensor`, `bro.mesh`, and `bro.audio` without copying.
 * Use double-buffered regions with `Atomics.store`/`load`/`waitAsync` to
 * synchronize worker writes before main-thread GPU/audio submissions read.
 * @example
 * const worker = new Worker('worker.js');
 *   worker.onmessage = (e) => console.log('From worker:', e.data);
 *   worker.postMessage({ task: 'compute', count: 1000 });
 *   // Zero-copy shared ring/double-buffer with Atomics.waitAsync:
 *   const sab = new SharedArrayBuffer(4096);
 *   const ctrl = new Int32Array(sab, 0, 4);
 *   const data = new Float32Array(sab, 16);
 *   worker.postMessage({ sab });
 *   const { async, value } = Atomics.waitAsync(ctrl, 0, 0);
 *   if (async) await value; // wakes immediately when worker calls Atomics.notify(ctrl, 0, 1)
 */
class Worker extends EventTarget {

  /**
   * @param {string|URL} url  a path relative to the app directory
   *   ('sim/worker.js') or under a mount ('/lib/worker.js'), or a URL: the
   *   standard module form
   *   `new Worker(new URL('./worker.js', import.meta.url), { type: 'module' })`
   *   (a file: URL, since import.meta.url is the module's file URL), a
   *   `bro://app/...` URL, or a `blob:` URL (`URL.createObjectURL(new
   *   Blob([source]))`, classic or `{ type: 'module' }`) or `data:` URL
   *   carrying the script itself, whose imports resolve from the page's
   *   folder. A revoked object URL and other schemes throw a TypeError.
   * @param {Object} [options]
   * @param {'classic'|'module'} [options.type='classic']
   * @param {string} [options.name='']  its `self.name`
   * @param {boolean} [options.confined=false]  nothing in it reaches outside
   *   the worker but reading the app's own folder (above)
   */
  constructor(url, options) {}

  /**
   * @type {EventHandler}
   */
  onmessage;

  /**
   * @type {EventHandler}
   */
  onerror;

  /**
   * @type {EventHandler}
   */
  onmessageerror;

  /**
   * Structured clone. Cost is roughly proportional to the bytes sent:
   * objects sharing a shape send their keys once per message (a Map of 10k
   * small records clones in ~2 ms and rebuilds in ~4 ms). ArrayBuffer bytes
   * of 4 KB or more are copied ONCE, out of band, and the receiver adopts
   * that block without a second copy; a buffer in `transfer` is copied once
   * the same way and detached on the sender. A `SharedArrayBuffer` shares
   * backing memory directly across main and Worker threads without copying
   * (supporting `Atomics.wait`/`notify`/`waitAsync`); listing one in
   * `transfer` throws a DataCloneError, as does a function, a DOM node or
   * anything else that cannot be cloned. A Blob or a File arrives as one that
   * shares its bytes, whatever their size (a file still on the disk is not
   * read for it, and `path` stays behind); a confined worker cannot receive
   * one. A blob: URL made in the page or in any worker is good in all of them
   * until it is revoked or the page or worker that made it ends. Transferring an ImageBitmap moves its
   * pixels; a Mesh must be transferred (it moves by pointer). A MessagePort
   * must be transferred too: it keeps its other end wherever that is, and the
   * event's `ports` lists those that came.
   * @param {*} message
   * @param {Array<Object>} [transfer]  ArrayBuffers, ImageBitmaps, Meshes,
   *   MessagePorts
   */
  postMessage(message, transfer) {}

  /** Ends the worker, without waiting for it. No message of its comes after. */
  terminate() {}

}

