// The entries the engine makes (host_performance_entries.cpp).
const types = PerformanceObserver.supportedEntryTypes;
for (const t of ['event', 'first-input', 'largest-contentful-paint', 'layout-shift', 'long-animation-frame', 'longtask', 'mark', 'measure', 'navigation', 'paint', 'resource']) assert(types.includes(t), t);
const seen = {};
const watch = (type, options = {}) => { seen[type] = []; const o = new PerformanceObserver((l) => seen[type].push(...l.getEntries())); o.observe({ type, buffered: true, ...options }); return o; };
for (const t of ['paint', 'largest-contentful-paint', 'layout-shift', 'longtask', 'long-animation-frame', 'first-input']) watch(t);
watch('event', { durationThreshold: 16 });

document.body.innerHTML = '<div id=top style="height:20px"></div><button id=b style="display:block;width:300px;height:80px">Words to paint</button>';
flush(); advanceTime(16); advanceTime(16);
assert(waitUntil(() => seen.paint.length === 2), 'painted: ' + seen.paint.map((e) => e.name));
assert(seen.paint.map((e) => e.name).sort().join() === 'first-contentful-paint,first-paint', 'both paints');
const lcp = seen['largest-contentful-paint'];
assert(waitUntil(() => lcp.length) && lcp.at(-1).size > 0 && lcp.at(-1).renderTime === lcp.at(-1).startTime, 'a largest paint');

// Something above grows, and the button moves down.
document.getElementById('top').style.height = '120px';
flush(); advanceTime(16);
const shifts = seen['layout-shift'];
assert(waitUntil(() => shifts.length), 'a shift');
const s = shifts[0];
assert(s.value > 0 && s.value < 1 && !s.hadRecentInput, 'its score: ' + s.value);
assert(s.sources.some((a) => a.node && a.node.id === 'b' && Math.round(a.currentRect.y - a.previousRect.y) === 100), 'and what moved');

// A slow handler: an event, the first input, a long task.
const spin = (ms) => { const end = Date.now() + ms; while (Date.now() < end); };
const b = document.getElementById('b');
b.addEventListener('keydown', () => spin(70));
b.focus(); keyDown('a'); keyUp('a');
assert(waitUntil(() => seen.event.some((e) => e.name === 'keydown')), 'the event');
const k = seen.event.find((e) => e.name === 'keydown');
assert(k.duration >= 64 && k.duration % 8 === 0 && k.target === b && k.interactionId > 0, 'its entry: ' + JSON.stringify(k));
assert(seen['first-input'].length === 1 && performance.eventCounts.get('keydown') === 1 && performance.interactionCount === 1, 'counted');
assert(seen.longtask.length > 0 && seen.longtask[0].attribution[0].containerType === 'window', 'a long task');

let ran = false;
setTimeout(() => { spin(80); ran = true; }, 1);
assert(waitUntil(() => ran && seen['long-animation-frame'].some((f) => f.scripts.length)), 'a long frame');
const frame = seen['long-animation-frame'].find((f) => f.scripts.length);
// (Date.now() is whole milliseconds, so spin(80) may be done after 79 and a bit.)
assert(frame.duration >= 79 &&frame.blockingDuration >= 25 && frame.scripts[0].invoker === 'TimerHandler', JSON.stringify(frame));

const nav = performance.getEntriesByType('navigation');
assert(nav.length === 1 && nav[0].type === 'navigate' && nav[0].loadEventEnd >= nav[0].domInteractive && nav[0].name === location.href, JSON.stringify(nav[0]));
const e = performance.mark('m', { startTime: 5, detail: { a: 1 } });
assert(e instanceof PerformanceMark && e instanceof PerformanceEntry && e.startTime === 5 && e.toJSON().detail.a === 1, 'marks');
let bad = ''; try { performance.measure('x', 'none'); } catch (err) { bad = err.name; }
assert(bad === 'SyntaxError', bad);
console.log('performance entries ok');
