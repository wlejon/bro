/**
 * =============================================================================
 * scheduler - Prioritized Task Scheduling
 * =============================================================================
 *
 * Tasks at one of three priorities, in pages and in workers. A frame runs
 * `user-blocking` tasks before its timers, `user-visible` ones before its
 * requestAnimationFrame callbacks and `background` ones after its observers;
 * each of the three takes tasks for up to 6 ms and always at least one, so a
 * long queue is spread over frames and the page stays responsive. In a worker
 * the highest priority waiting is always next.
 *
 * @example
 *   const total = await scheduler.postTask(() => sum(rows), { priority: 'background' });
 *
 * @example
 *   // Long work that lets input and frames in between its pieces.
 *   for (const row of rows) { draw(row); await scheduler.yield(); }
 *
 * @example
 *   const controller = new TaskController({ priority: 'background' });
 *   scheduler.postTask(load, { signal: controller.signal });
 *   controller.setPriority('user-blocking');   // the user is waiting for it now
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * @typedef {'user-blocking'|'user-visible'|'background'} TaskPriority
 */

/**
 * @typedef {Object} PostTaskOptions
 * @property {TaskPriority} [priority] - Fixed priority; over the signal's
 * @property {AbortSignal|TaskSignal} [signal] - Aborts the task, and with a TaskSignal gives its priority
 * @property {number} [delay] - Least ms before it runs
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * The global `scheduler`.
 */
class Scheduler {

  /**
   * Run a callback as a task of its own.
   *
   * @param {Function} callback - What to run
   * @param {PostTaskOptions} [options]
   * @returns {Promise<any>} What the callback returned; rejects with what it threw, or the signal's abort reason
   */
  postTask(callback, options) {}

  /**
   * Resolves in a later task, before the tasks waiting at the same priority.
   * Inside a postTask callback it keeps that task's priority and signal.
   *
   * @returns {Promise<void>}
   */
  yield() {}

}

/**
 * An AbortController whose signal has a priority.
 */
class TaskController {

  /**
   * @param {{priority?: TaskPriority}} [init] - 'user-visible' unless given
   */
  constructor(init) {}

  /** @type {TaskSignal} */
  signal;

  /**
   * Moves the tasks posted with the signal, and fires `prioritychange` on it.
   *
   * @param {TaskPriority} priority
   */
  setPriority(priority) {}

  /**
   * @param {any} [reason]
   */
  abort(reason) {}

}

/**
 * An AbortSignal with a priority. Fires `prioritychange` (a
 * TaskPriorityChangeEvent, with `previousPriority`).
 */
class TaskSignal {

  /** @type {TaskPriority} */
  priority;

  /**
   * A signal that aborts with any of `signals`.
   *
   * @param {AbortSignal[]} signals
   * @param {{priority?: TaskPriority|TaskSignal}} [init] - A priority, or a signal to follow the priority of
   * @returns {TaskSignal}
   */
  static any(signals, init) {}

}

/**
 * `navigator.scheduling`, in pages.
 */
class Scheduling {

  /**
   * Whether the window system has input waiting that the page has not been
   * given. Answered on Windows and macOS; false on Linux and headless.
   *
   * @param {{includeContinuous?: boolean}} [options] - Count pointer movement and wheels too
   * @returns {boolean}
   */
  isInputPending(options) {}

}
