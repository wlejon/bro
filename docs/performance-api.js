/**
 * =============================================================================
 * performance - User Timing, PerformanceObserver and the engine's entries
 * =============================================================================
 *
 * `performance.mark` and `measure`, and entries for what the engine measured of
 * the app's page. Times are on performance.now()'s clock, that of rAF
 * timestamps, which goes on while script runs; in headless it stands still
 * between advanceTime() calls. Durations of work are real time.
 *
 *   mark, measure             the page's own
 *   navigation                the page's load, one entry that fills up as it loads
 *   resource                  scripts, stylesheets, images, fonts, media and iframes read
 *                             or fetched, and fetch(); a file of the app is bro://app/...
 *                             (a media file on disk is only opened: it plays from there)
 *   paint                     first-paint, first-contentful-paint
 *   largest-contentful-paint  each larger text block or image shown, until the first input
 *   layout-shift              boxes laid out elsewhere than they were, with up to five sources
 *   longtask                  an event's handlers, or a frame's script, over 50 ms
 *   long-animation-frame      a frame with over 50 ms of work, and its scripts over 5 ms
 *   event, first-input        input whose answer took 16 ms or more, in steps of 8
 *
 * Layout shifts are measured from the first observer that asks for them. Marks
 * and measures work in every realm; the rest is of the app's own page, not of
 * iframes. A worker has PerformanceObserver with `mark`, `measure`, and
 * `resource` for its own fetches, on a clock that runs on real time from its
 * start.
 *
 * @example
 *   new PerformanceObserver((list) => {
 *     for (const e of list.getEntries()) console.log(e.name, e.duration, e.target);
 *   }).observe({ type: 'event', buffered: true, durationThreshold: 40 });
 *
 * @example
 *   performance.mark('load', { detail: { level: 3 } });
 *   performance.measure('loading', 'load').duration;
 */

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * @typedef {Object} PerformanceObserverInit
 * @property {string[]} [entryTypes] - Several types; not with `type`
 * @property {string} [type] - One type; observe() again adds another
 * @property {boolean} [buffered] - With `type`: the entries kept from before, too
 * @property {number} [durationThreshold] - For 'event': the least duration, 104 unless given, at least 16
 */

/**
 * @typedef {Object} PerformanceMeasureOptions
 * @property {any} [detail] - Copied into the entry
 * @property {number|string} [start] - A time or a mark's name; a start or an end is needed
 * @property {number|string} [end]
 * @property {number} [duration]
 */

// ── Classes & Interfaces ─────────────────────────────────────────────────────

/**
 * An entry. Those the engine makes have the members the web platform gives
 * them: PerformanceResourceTiming, PerformanceNavigationTiming,
 * PerformancePaintTiming, LargestContentfulPaint, LayoutShift,
 * PerformanceLongTaskTiming, PerformanceLongAnimationFrameTiming and
 * PerformanceEventTiming.
 */
class PerformanceEntry {

  /** @type {string} */
  name;

  /** @type {string} */
  entryType;

  /** @type {number} */
  startTime;

  /** @type {number} */
  duration;

  /**
   * @returns {Object}
   */
  toJSON() {}

}

/**
 * Hears of entries as they are made.
 */
class PerformanceObserver {

  /** @type {string[]} */
  static supportedEntryTypes;

  /**
   * @param {Function} callback - Called with (list, observer, {droppedEntriesCount}), as a microtask; the count only the first time after an observe()
   */
  constructor(callback) {}

  /**
   * @param {PerformanceObserverInit} options
   */
  observe(options) {}

  /**
   * Stop, dropping what was not delivered.
   */
  disconnect() {}

  /**
   * The entries not delivered yet, which then are not.
   *
   * @returns {PerformanceEntry[]}
   */
  takeRecords() {}

}

/**
 * The global `performance`, an EventTarget.
 */
class Performance {

  /**
   * The page's load in milliseconds since 1970 (navigationStart, responseEnd,
   * loadEventEnd, ...), 0 for what has not been. Its members' names work as
   * marks in measure(), and are no names for a mark.
   *
   * @type {Object}
   */
  timing;

  /**
   * How the page was come to: 0 a navigation, 1 a reload.
   *
   * @type {{type: number, redirectCount: number}}
   */
  navigation;

  /**
   * @param {string} name
   * @param {{startTime?: number, detail?: any}} [options]
   * @returns {PerformanceMark}
   */
  mark(name, options) {}

  /**
   * @param {string} name
   * @param {string|number|PerformanceMeasureOptions} [startOrOptions]
   * @param {string|number} [endMark]
   * @returns {PerformanceMeasure}
   */
  measure(name, startOrOptions, endMark) {}

  /**
   * The marks, measures, resources, paints and the navigation, by start time.
   *
   * @returns {PerformanceEntry[]}
   */
  getEntries() {}

  /**
   * @param {string} type
   * @returns {PerformanceEntry[]}
   */
  getEntriesByType(type) {}

  /**
   * @param {string} name
   * @param {string} [type]
   * @returns {PerformanceEntry[]}
   */
  getEntriesByName(name, type) {}

  /**
   * @param {string} [name] - All of them unless given
   */
  clearMarks(name) {}

  /**
   * @param {string} [name] - All of them unless given
   */
  clearMeasures(name) {}

  /**
   * Drop the resource entries.
   */
  clearResourceTimings() {}

  /**
   * How many resource entries are kept: 250 unless set. A `resourcetimingbufferfull` event comes past it.
   *
   * @param {number} size
   */
  setResourceTimingBufferSize(size) {}

  /**
   * How many events of each type there have been, by type. A read-only Map.
   *
   * @type {EventCounts}
   */
  eventCounts;

  /**
   * Presses of a pointer or a key so far.
   *
   * @type {number}
   */
  interactionCount;

}
