// performance.mark and measure, the entry list, PerformanceObserver and the
// entry classes. Marks and measures are made here; everything else is what
// host_performance_entries.cpp measured. See docs/performance-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_performance;
    if (!native) return;

    const performance = g.performance;
    const construction = {};
    const records = new WeakMap();  // an entry -> what it says

    // ---- the classes ------------------------------------------------------

    // Read-only accessors over the record; toJSON gives them all, a parent
    // class's first.
    const fieldsOf = new Map();
    function fields(Class, defaults) {
        const names = Object.keys(defaults);
        const parent = fieldsOf.get(Object.getPrototypeOf(Class)) || [];
        fieldsOf.set(Class, parent.concat(names));
        for (const name of names) {
            Object.defineProperty(Class.prototype, name, {
                get() {
                    const value = records.get(this)[name];
                    return value === undefined ? defaults[name] : value;
                },
                enumerable: true, configurable: true,
            });
        }
        Object.defineProperty(Class.prototype, Symbol.toStringTag, { value: Class.name, configurable: true });
    }

    function make(Class, record) {
        const entry = Object.create(Class.prototype);
        records.set(entry, record);
        return entry;
    }

    class PerformanceEntry {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
        toJSON() {
            const out = {};
            for (const name of fieldsOf.get(this.constructor) || []) {
                const value = this[name];
                out[name] = value && value.nodeType ? undefined : value;
            }
            return out;
        }
    }
    fields(PerformanceEntry, { name: '', entryType: '', startTime: 0, duration: 0 });

    const copied = (detail) => (detail === undefined || detail === null ? null : g.structuredClone(detail));

    // ---- performance.timing: the navigation in milliseconds since 1970 -------

    // Whether this is the app's page, whose load was measured.
    const isPage = native.navigation() !== null;
    const TIMING = ['navigationStart', 'unloadEventStart', 'unloadEventEnd', 'redirectStart', 'redirectEnd', 'fetchStart',
                    'domainLookupStart', 'domainLookupEnd', 'connectStart', 'connectEnd', 'secureConnectionStart',
                    'requestStart', 'responseStart', 'responseEnd', 'domLoading', 'domInteractive',
                    'domContentLoadedEventStart', 'domContentLoadedEventEnd', 'domComplete', 'loadEventStart', 'loadEventEnd'];
    // Those that are the navigation's start where nothing was measured; the
    // others are 0.
    const AT_START = ['navigationStart', 'fetchStart', 'domainLookupStart', 'domainLookupEnd', 'connectStart', 'connectEnd',
                      'requestStart'];
    function timingOf(name) {
        const record = native.navigation() || { startTime: 0 };
        const at = record[name === 'domLoading' ? 'responseEnd' : name];
        if (at > 0) return Math.round(performance.timeOrigin + at);
        return AT_START.includes(name) ? Math.round(performance.timeOrigin + record.startTime) : 0;
    }
    const isTimingName = (name) => isPage && TIMING.includes(name);
    const timing = {
        toJSON() {
            const out = {};
            for (const name of TIMING) out[name] = timingOf(name);
            return out;
        },
    };
    for (const name of TIMING) {
        Object.defineProperty(timing, name, { get: () => timingOf(name), enumerable: true, configurable: true });
    }
    const TYPES = { navigate: 0, reload: 1, back_forward: 2 };
    const pageNavigation = {
        get type() { return TYPES[(native.navigation() || { type: 'navigate' }).type] || 0; },
        get redirectCount() { return 0; },
        toJSON() { return { type: this.type, redirectCount: 0 }; },
    };

    class PerformanceMark extends PerformanceEntry {
        constructor(name, options) {
            super(construction);
            if (arguments.length < 1) throw new TypeError('PerformanceMark: a name is required');
            name = `${name}`;
            if (options !== undefined && options !== null && typeof options !== 'object' && typeof options !== 'function') {
                throw new TypeError('PerformanceMark: the options are not an object');
            }
            if (isTimingName(name)) {
                throw new g.DOMException(`PerformanceMark: '${name}' is a member of performance.timing`, 'SyntaxError');
            }
            const { startTime, detail } = options || {};
            const at = startTime === undefined ? performance.now() : Number(startTime);
            if (!(Number.isFinite(at) && at >= 0)) throw new TypeError('PerformanceMark: startTime is not a time');
            records.set(this, { name, entryType: 'mark', startTime: at, duration: 0, detail: copied(detail) });
        }
    }
    fields(PerformanceMark, { detail: null });

    class PerformanceMeasure extends PerformanceEntry {}
    fields(PerformanceMeasure, { detail: null });

    class PerformanceResourceTiming extends PerformanceEntry {
        get serverTiming() { return []; }
    }
    // Where nothing was measured, the phases of a local read are its start.
    fields(PerformanceResourceTiming, {
        initiatorType: '', nextHopProtocol: '', deliveryType: '', renderBlockingStatus: 'non-blocking',
        workerStart: 0, redirectStart: 0, redirectEnd: 0, secureConnectionStart: 0, responseStart: 0, responseEnd: 0,
        transferSize: 0, encodedBodySize: 0, decodedBodySize: 0, responseStatus: 0,
    });
    for (const name of ['fetchStart', 'domainLookupStart', 'domainLookupEnd', 'connectStart', 'connectEnd', 'requestStart']) {
        Object.defineProperty(PerformanceResourceTiming.prototype, name, {
            get() { return records.get(this)[name] || this.startTime; }, enumerable: true, configurable: true,
        });
        fieldsOf.get(PerformanceResourceTiming).push(name);
    }

    class PerformanceNavigationTiming extends PerformanceResourceTiming {}
    fields(PerformanceNavigationTiming, {
        type: 'navigate', redirectCount: 0, unloadEventStart: 0, unloadEventEnd: 0, activationStart: 0,
        domInteractive: 0, domContentLoadedEventStart: 0, domContentLoadedEventEnd: 0, domComplete: 0,
        loadEventStart: 0, loadEventEnd: 0,
    });

    class PerformancePaintTiming extends PerformanceEntry {}
    fields(PerformancePaintTiming, {});
    class LargestContentfulPaint extends PerformanceEntry {}
    fields(LargestContentfulPaint, { renderTime: 0, loadTime: 0, size: 0, id: '', url: '', element: null });

    class TaskAttributionTiming extends PerformanceEntry {}
    fields(TaskAttributionTiming, { containerType: 'window', containerSrc: '', containerId: '', containerName: '' });
    class PerformanceLongTaskTiming extends PerformanceEntry {
        get attribution() { return [make(TaskAttributionTiming, { name: 'unknown', entryType: 'taskattribution' })]; }
    }
    fields(PerformanceLongTaskTiming, {});

    class PerformanceScriptTiming extends PerformanceEntry {
        get window() { return g.window; }
    }
    fields(PerformanceScriptTiming, {
        invoker: '', invokerType: '', windowAttribution: 'self', executionStart: 0, forcedStyleAndLayoutDuration: 0,
        pauseDuration: 0, sourceURL: '', sourceFunctionName: '', sourceCharPosition: -1,
    });
    class PerformanceLongAnimationFrameTiming extends PerformanceEntry {}
    fields(PerformanceLongAnimationFrameTiming, {
        renderStart: 0, styleAndLayoutStart: 0, blockingDuration: 0, firstUIEventTimestamp: 0, scripts: [],
    });

    class PerformanceEventTiming extends PerformanceEntry {}
    fields(PerformanceEventTiming, {
        processingStart: 0, processingEnd: 0, cancelable: false, target: null, interactionId: 0,
    });

    class LayoutShiftAttribution {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
    }
    fields(LayoutShiftAttribution, { node: null, previousRect: null, currentRect: null });
    class LayoutShift extends PerformanceEntry {}
    fields(LayoutShift, { value: 0, hadRecentInput: false, lastInputTime: 0, sources: [] });

    const classes = {
        resource: PerformanceResourceTiming,
        navigation: PerformanceNavigationTiming,
        paint: PerformancePaintTiming,
        'largest-contentful-paint': LargestContentfulPaint,
        longtask: PerformanceLongTaskTiming,
        'long-animation-frame': PerformanceLongAnimationFrameTiming,
        event: PerformanceEventTiming,
        'first-input': PerformanceEventTiming,
        'layout-shift': LayoutShift,
    };
    const ENTRY_TYPES = Object.freeze(native.worker ? ['mark', 'measure', 'resource'] : [
        'event', 'first-input', 'largest-contentful-paint', 'layout-shift', 'long-animation-frame', 'longtask',
        'mark', 'measure', 'navigation', 'paint', 'resource',
    ]);

    function entryOf(record) {
        if (record.sources) {
            const rect = (r) => new g.DOMRectReadOnly(r.x, r.y, r.width, r.height);
            record.sources = Object.freeze(record.sources.map((s) => make(LayoutShiftAttribution, {
                node: s.node, previousRect: rect(s.previousRect), currentRect: rect(s.currentRect),
            })));
        }
        if (record.scripts) {
            record.scripts = Object.freeze(record.scripts.map((s) => {
                s.name = 'script';
                s.entryType = 'script';
                return make(PerformanceScriptTiming, s);
            }));
        }
        return make(classes[record.entryType], record);
    }

    // ---- the entries --------------------------------------------------------

    // Of each kind the page did not make itself, so many are kept for
    // `buffered` and getEntries.
    const LIMITS = { event: 150, 'first-input': 1, 'layout-shift': 150, 'largest-contentful-paint': 150,
                     longtask: 200, 'long-animation-frame': 200, paint: 2, navigation: 1, resource: 250 };
    const TIMELINE = new Set(['mark', 'measure', 'navigation', 'paint', 'resource']);
    let entries = [];
    let navigation = null;
    let navigationTold = false;
    const observers = new Set();
    let dropped = {};  // type -> how many were not kept, the limit reached

    function publish(entry) {
        const type = entry.entryType;
        const limit = LIMITS[type];
        const full = limit !== undefined && entries.filter((e) => e.entryType === type).length >= limit;
        if (!full) {
            entries.push(entry);
        } else {
            dropped[type] = (dropped[type] || 0) + 1;
        }
        if (full && type === 'resource') {
            const event = new g.Event('resourcetimingbufferfull');
            if (typeof performance.onresourcetimingbufferfull === 'function') performance.onresourcetimingbufferfull(event);
            performance.dispatchEvent(event);
        }
        for (const observer of observers) observer.__take(entry, false);
    }

    // The page's one navigation entry fills up as the page loads.
    function readNavigation() {
        const record = native.navigation();
        if (!record) return null;
        record.entryType = 'navigation';
        record.initiatorType = 'navigation';
        if (!navigation) {
            navigation = make(PerformanceNavigationTiming, record);
            entries.push(navigation);
        } else {
            records.set(navigation, record);
        }
        if (record.loaded && !navigationTold) {
            navigationTold = true;
            for (const observer of observers) observer.__take(navigation, false);
        }
        return navigation;
    }

    function collect() {
        readNavigation();
        for (const record of native.take()) publish(entryOf(record));
    }

    function select(name, type) {
        collect();
        const out = entries.filter((e) => TIMELINE.has(e.entryType) &&
            (name === undefined || e.name === name) && (type === undefined || e.entryType === type));
        return out.sort((a, b) => a.startTime - b.startTime);
    }

    function clear(type, name) {
        entries = entries.filter((e) => e.entryType !== type || (name !== undefined && e.name !== String(name)));
    }

    function timeOfMark(value) {
        if (typeof value === 'number') {
            if (!(value >= 0)) throw new TypeError('performance.measure: not a time');
            return value;
        }
        const name = `${value}`;
        if (isTimingName(name)) {
            const at = timingOf(name);
            if (at === 0) throw new g.DOMException(`performance.measure: ${name} has not been`, 'InvalidAccessError');
            return at - timingOf('navigationStart') + native.navigation().startTime;
        }
        for (let i = entries.length - 1; i >= 0; i--) {
            if (entries[i].entryType === 'mark' && entries[i].name === name) return entries[i].startTime;
        }
        throw new g.DOMException('performance.measure: no mark named ' + name, 'SyntaxError');
    }

    const own = {
        mark(name, options) {
            if (arguments.length < 1) throw new TypeError('performance.mark: a name is required');
            const entry = new PerformanceMark(name, options);
            publish(entry);
            return entry;
        },
        measure(name, startOrOptions, endMark) {
            if (arguments.length < 1) throw new TypeError('performance.measure: a name is required');
            const isOptions = startOrOptions !== null && typeof startOrOptions === 'object';
            const given = (v) => v !== undefined;
            // (A number that is not in options is a mark's name.)
            const o = isOptions ? startOrOptions : { start: startOrOptions === undefined || startOrOptions === null ? undefined : `${startOrOptions}` };
            const { start: from, end: to, duration, detail } = o;
            if (isOptions && (given(from) || given(to) || given(duration) || given(detail))) {
                if (given(endMark)) throw new TypeError('performance.measure: options and an end mark cannot both be given');
                if (!given(from) && !given(to)) throw new TypeError('performance.measure: the options need a start or an end');
                if (given(from) && given(to) && given(duration)) {
                    throw new TypeError('performance.measure: start, end and duration cannot all be given');
                }
            }
            let end;
            if (given(endMark)) end = timeOfMark(`${endMark}`);
            else if (given(to)) end = timeOfMark(to);
            else if (given(from) && given(duration)) end = timeOfMark(from) + Number(duration);
            else end = performance.now();
            let start = 0;
            if (given(from)) start = timeOfMark(from);
            else if (given(duration)) start = end - Number(duration);
            const entry = make(PerformanceMeasure, {
                name: `${name}`, entryType: 'measure', startTime: start, duration: end - start, detail: copied(detail),
            });
            publish(entry);
            return entry;
        },
        getEntries() { return select(); },
        getEntriesByType(type) { return select(undefined, String(type)); },
        getEntriesByName(name, type) { return select(String(name), type === undefined ? undefined : String(type)); },
        clearMarks(name) { clear('mark', name); },
        clearMeasures(name) { clear('measure', name); },
        clearResourceTimings() {
            collect();
            clear('resource');
        },
        setResourceTimingBufferSize(size) { LIMITS.resource = Math.max(0, Number(size) || 0); },
        timing,
        navigation: pageNavigation,
        toJSON() {
            return { timeOrigin: performance.timeOrigin, timing: timing.toJSON(), navigation: pageNavigation.toJSON() };
        },
    };
    if (native.worker) {
        // No document, and so nothing of one's loading.
        delete own.timing;
        delete own.navigation;
        own.toJSON = function toJSON() { return { timeOrigin: performance.timeOrigin }; };
    }
    for (const name of Object.keys(own)) performance[name] = own[name];
    performance.onresourcetimingbufferfull = null;

    class EventCounts {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
        get size() { return Object.keys(native.eventCounts()).length; }
        get(type) { return native.eventCounts()[type]; }
        has(type) { return type in native.eventCounts(); }
        keys() { return Object.keys(native.eventCounts()).values(); }
        values() { return Object.values(native.eventCounts()).values(); }
        entries() { return Object.entries(native.eventCounts()).values(); }
        forEach(fn, self) {
            for (const [type, count] of this.entries()) fn.call(self, count, type, this);
        }
        [Symbol.iterator]() { return this.entries(); }
        get [Symbol.toStringTag]() { return 'EventCounts'; }
    }
    if (!native.worker) {
        const counts = new EventCounts(construction);
        Object.defineProperty(performance, 'eventCounts', { value: counts, enumerable: true, configurable: true });
        Object.defineProperty(performance, 'interactionCount', {
            get() { return native.interactions(); }, enumerable: true, configurable: true,
        });
    }

    // ---- the observer ---------------------------------------------------------

    class PerformanceObserverEntryList {
        #entries;
        constructor(key, list) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#entries = list;
        }
        getEntries() { return this.#entries.slice(); }
        getEntriesByType(type) { return this.#entries.filter((e) => e.entryType === type); }
        getEntriesByName(name, type) {
            return this.#entries.filter((e) => e.name === name && (type === undefined || e.entryType === type));
        }
        get [Symbol.toStringTag]() { return 'PerformanceObserverEntryList'; }
    }

    class PerformanceObserver {
        #callback;
        #types = new Map();  // type -> the least duration of an 'event' wanted
        #mode = '';
        #records = [];
        #queued = false;
        #tellDropped = false;  // the next callback says how many were dropped
        static get supportedEntryTypes() { return ENTRY_TYPES; }
        constructor(callback) {
            if (typeof callback !== 'function') throw new TypeError('PerformanceObserver: the callback must be a function');
            this.#callback = callback;
        }
        observe(options) {
            const { entryTypes, type, buffered, durationThreshold } = options || {};
            if (entryTypes === undefined && type === undefined) {
                throw new TypeError('PerformanceObserver.observe: entryTypes or type is needed');
            }
            if (entryTypes !== undefined && type !== undefined) {
                throw new TypeError('PerformanceObserver.observe: entryTypes and type cannot both be given');
            }
            const mode = type === undefined ? 'multiple' : 'single';
            if (this.#mode && this.#mode !== mode) {
                throw new g.DOMException('PerformanceObserver.observe: this observer uses the other of entryTypes and type',
                                         'InvalidModificationError');
            }
            if (mode === 'multiple' && (entryTypes === null || typeof entryTypes !== 'object')) {
                throw new TypeError('PerformanceObserver.observe: entryTypes is not a sequence');
            }
            const wanted = mode === 'single' ? [String(type)] : [...entryTypes].map(String);
            this.#mode = mode;
            const known = wanted.filter((t) => ENTRY_TYPES.includes(t));
            if (known.length < wanted.length) {
                console.warn('PerformanceObserver.observe: there are no entries of type ' +
                             wanted.filter((t) => !known.includes(t)).join(', '));
            }
            if (!known.length) return;
            this.#tellDropped = true;
            if (mode === 'multiple') this.#types.clear();
            const least = Math.max(16, durationThreshold === undefined ? 104 : Number(durationThreshold) || 0);
            for (const t of known) this.#types.set(t, least);
            if (known.includes('layout-shift')) native.watchShifts();
            // What was measured until now is `buffered`'s, not this observer's.
            collect();
            observers.add(this);
            if (buffered && mode === 'single') {
                for (const e of entries) {
                    if (e.entryType === type && (type !== 'navigation' || navigationTold)) this.__take(e, true);
                }
            }
        }
        disconnect() {
            observers.delete(this);
            this.#records = [];
            this.#types.clear();
            this.#mode = '';
        }
        takeRecords() {
            const list = this.#records;
            this.#records = [];
            return list;
        }
        __take(entry) {
            const least = this.#types.get(entry.entryType);
            if (least === undefined || (entry.entryType === 'event' && entry.duration < least)) return;
            this.#records.push(entry);
            if (this.#queued) return;
            this.#queued = true;
            g.queueMicrotask(() => {
                this.#queued = false;
                const list = this.takeRecords();
                if (!list.length) return;
                const options = {};
                if (this.#tellDropped) {
                    this.#tellDropped = false;
                    options.droppedEntriesCount = 0;
                    for (const t of this.#types.keys()) options.droppedEntriesCount += dropped[t] || 0;
                }
                this.#callback.call(this, new PerformanceObserverEntryList(construction, list), this, options);
            });
        }
        get [Symbol.toStringTag]() { return 'PerformanceObserver'; }
    }
    Object.defineProperty(PerformanceObserver.prototype, '__take', { enumerable: false });

    native.on((what) => {
        if (what === 'reset') {
            entries = [];
            dropped = {};
            observers.clear();
            navigation = null;
            navigationTold = false;
            return;
        }
        collect();
    });
    collect();

    Object.assign(g, {
        PerformanceObserver, PerformanceObserverEntryList, PerformanceEntry, PerformanceMark, PerformanceMeasure,
        PerformanceResourceTiming,
    });
    if (native.worker) return;
    Object.assign(g, {
        PerformanceNavigationTiming, PerformancePaintTiming, LargestContentfulPaint,
        PerformanceLongTaskTiming, TaskAttributionTiming, PerformanceLongAnimationFrameTiming, PerformanceScriptTiming,
        PerformanceEventTiming, LayoutShift, LayoutShiftAttribution, EventCounts,
    });
})();
