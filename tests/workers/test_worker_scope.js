// What a worker's global says of itself, its clock, its performance entries and
// its timers (docs/worker-api.js, docs/performance-api.js).
const script = (text) => URL.createObjectURL(new Blob([text], { type: 'text/javascript' }));

/** The worker's first message. */
function ask(text, options) {
    const url = script(text);
    const w = new Worker(url, options);
    let reply = null, error = null;
    w.onmessage = (e) => { reply = e; };
    w.onerror = (e) => { error = e.message; };
    assert(waitUntil(() => reply || error, { timeoutMs: 20000, wallMs: 2 }), 'the worker answers');
    w.terminate();
    assert(!error, 'the worker runs: ' + error);
    return { data: reply.data, url };
}

// ---- name, location, origin, and the classes
const SCOPE = `
const tried = (f) => { try { f(); return 'done'; } catch (e) { return e.name; } };
const { NOT_FOUND_ERR } = DOMException;
postMessage({
    name, href: location.href, text: String(location), protocol: location.protocol, origin,
    tag: Object.prototype.toString.call(location),
    isLocation: location instanceof WorkerLocation,
    makeLocation: tried(() => new WorkerLocation()),
    error: (() => { const e = new ErrorEvent('error', { message: 'm', lineno: 3 }); return [e.message, e.lineno, e.error, e instanceof Event]; })(),
    progress: new ProgressEvent('progress', { loaded: 2, total: 4 }).total,
    rejection: tried(() => new PromiseRejectionEvent('x', {})),
    code: new DOMException('', 'NotFoundError').code, NOT_FOUND_ERR,
});`;
const plain = ask(SCOPE + 'if (!(navigator instanceof WorkerNavigator)) throw new Error("no WorkerNavigator");', { name: 'counter' });
for (const r of [plain, ask(SCOPE, { name: 'counter', confined: true })]) {
    const d = r.data;
    assert(d.name === 'counter' && d.origin === 'bro://app', 'name and origin: ' + d.name + ' ' + d.origin);
    assert(d.href === r.url && d.text === r.url && d.protocol === 'blob:', 'location: ' + d.href);
    assert(d.tag === '[object WorkerLocation]' && d.isLocation && d.makeLocation === 'TypeError', 'WorkerLocation');
    assert(d.error.join() === 'm,3,,true' && d.progress === 4 && d.rejection === 'TypeError', 'the event classes');
    assert(d.code === 8 && d.NOT_FOUND_ERR === 8, "DOMException's codes");
}
assert(ask('postMessage(name)').data === '', 'a worker with no name');

// ---- a clock of its own
const clock = ask(`
const from = performance.now();
setTimeout(() => {
    const took = performance.now() - from;
    postMessage({ from, took, late: Math.abs(performance.timeOrigin + performance.now() - Date.now()) });
}, 30);`).data;
assert(clock.from >= 0 && clock.took >= 29, 'it runs between timers: ' + clock.took);
assert(clock.late < 1000, 'timeOrigin is on the wall clock: ' + clock.late);

// ---- performance entries
const entries = ask(`
const seen = [];
new PerformanceObserver((list) => {
    seen.push(...list.getEntries());
    if (seen.length < 2) return;
    postMessage({
        types: seen.map((e) => e.entryType + ' ' + e.name).join(),
        classes: seen[0] instanceof PerformanceMark && seen[1] instanceof PerformanceMeasure,
        detail: seen[0].detail, listed: performance.getEntriesByName('m', 'measure').length,
        supported: PerformanceObserver.supportedEntryTypes.join(),
        page: 'timing' in performance || 'eventCounts' in performance || typeof LayoutShift !== 'undefined',
        json: Object.keys(performance.toJSON()).join(),
    });
}).observe({ entryTypes: ['mark', 'measure'] });
performance.mark('a', { detail: { n: 1 } });
performance.measure('m', 'a');`).data;
assert(entries.types === 'mark a,measure m' && entries.classes, 'observed: ' + entries.types);
assert(entries.detail.n === 1 && entries.listed === 1, 'detail, and the list');
assert(entries.supported === 'mark,measure,resource', 'supported: ' + entries.supported);
assert(!entries.page && entries.json === 'timeOrigin', "nothing of a page's: " + entries.json);

// ---- timers
const timers = ask(`
const log = [];
onerror = (message, file, line, column, error) => { log.push('error ' + error.message); return true; };
setTimeout(() => { throw new Error('late'); }, 0);
setTimeout(() => log.push('text'), '5');
setTimeout(() => log.push('none'), 'soon');
setTimeout(() => { log.push('last'); postMessage(log.join()); }, 60);`).data;
assert(timers === 'error late,none,text,last', 'a throw is an error, a delay a number: ' + timers);
console.log('worker scope ok');
