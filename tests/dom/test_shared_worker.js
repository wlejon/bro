// SharedWorker, MessagePorts sent between threads, caches and navigator.locks
// (docs/service-worker-api.js).
const until = (pred, ms = 15000) => {
    const end = Date.now() + ms;
    while (!pred() && Date.now() < end) { advanceTime(16); wallSleep(2); }
    return pred();
};
const settle = (promise, what) => {
    let out = null;
    promise.then((value) => { out = { value }; }, (error) => { out = { error }; });
    assert(until(() => out), what + ' settles');
    return out;
};
const get = (promise, what) => {
    const r = settle(promise, what);
    assert(!('error' in r), what + ': ' + (r.error && r.error.name + ' ' + r.error.message));
    return r.value;
};
const refused = (promise, name, what) => {
    const r = settle(promise, what);
    assert(r.error && r.error.name === name, what + ' is a ' + name + ', got ' +
           (r.error ? r.error.name + ' ' + r.error.message : 'success'));
};
const script = (text) => URL.createObjectURL(new Blob([text], { type: 'text/javascript' }));

// ---- one worker, two ports
const hub = script(`let count = 0;
onconnect = (e) => {
    const port = e.ports[0];
    count++;
    port.onmessage = async (m) => {
        if (m.data === 'lock') {
            const got = await navigator.locks.request('shared-test', { ifAvailable: true }, (lock) => lock !== null);
            port.postMessage({ got });
        } else if (m.data === 'cache') {
            const hit = await caches.match('https://example.com/a?x=1');
            port.postMessage({ text: hit && await hit.text() });
        } else if (m.ports.length) m.ports[0].postMessage('straight through');
        else port.postMessage({ count, name, echo: m.data });
    };
};`);
const listen = (port) => {
    const heard = [];
    port.onmessage = (e) => heard.push(e.data);
    return heard;
};
const one = new SharedWorker(hub, 'hub');
const two = new SharedWorker(hub, { name: 'hub' });
const oneHeard = listen(one.port);
const twoHeard = listen(two.port);
one.port.postMessage(new Map([['a', 1]]));
assert(until(() => oneHeard.length === 1), 'the first port answers');
two.port.postMessage('b');
assert(until(() => twoHeard.length === 1), 'the second port answers');
assert(oneHeard[0].echo.get('a') === 1 && oneHeard[0].name === 'hub', 'a clone and the name');
assert(twoHeard[0].count === 2 && twoHeard[0].echo === 'b' && oneHeard.length === 1, 'one worker for both');

const other = new SharedWorker(hub, 'another');
const otherHeard = listen(other.port);
other.port.postMessage('c');
assert(until(() => otherHeard.length === 1) && otherHeard[0].count === 1, 'another name is another worker');

const channel = new MessageChannel();
const direct = listen(channel.port1);
one.port.postMessage('take this', [channel.port2]);
assert(until(() => direct.length === 1) && direct[0] === 'straight through', 'a port sent through a port');
let name = '';
try { one.port.postMessage(0, [channel.port2]); } catch (e) { name = e.name; }
assert(name === 'DataCloneError', 'a port goes once: ' + name);

const bad = new SharedWorker(script('throw new Error("on purpose")'));
let failed = null;
bad.onerror = (e) => { failed = e; };
assert(until(() => failed) && failed.message.includes('on purpose'), 'a script that throws is an error');

// ---- `connect` as any other event of its global
const events = script(`const log = [], born = crypto.randomUUID();
addEventListener('connect', () => log.push('once'), { once: true });
const gone = new AbortController();
addEventListener('connect', () => log.push('never'), { signal: gone.signal });
gone.abort();
onerror = (message) => { log.push('error ' + /thrown/.test(message)); return true; };
onconnect = (e) => {
    e.ports[0].onmessage = (m) => m.data === 'close' ? close() : e.ports[0].postMessage(m.data === 'who' ? born : log);
    log.push('on ' + (e.source === e.ports[0]) + ' ' + location.protocol);
    throw new Error('thrown');
};`);
const first = new SharedWorker(events, 'events');
const firstHeard = listen(first.port);
first.port.postMessage('');
assert(until(() => firstHeard.length === 1) && firstHeard[0].join() === 'on true blob:,error true,once',
       'listeners, and a throw is an error there: ' + firstHeard[0]);
const second = new SharedWorker(events, 'events');
const secondHeard = listen(second.port);
second.port.postMessage('');
assert(until(() => secondHeard.length === 1) && secondHeard[0].length === 5, 'once was once: ' + secondHeard[0]);
// One that closed itself takes no more: the next of its name is a new one.
first.port.postMessage('who');
assert(until(() => firstHeard.length === 2), 'it says which it is');
first.port.postMessage('close');
let fresh = null;
assert(until(() => {
    // (What reaches the old one as it closes is never answered.)
    if (!fresh || (fresh.heard.length ? fresh.heard[0] === firstHeard[1] : performance.now() - fresh.at > 1000)) {
        const port = new SharedWorker(events, 'events').port;
        fresh = { heard: listen(port), at: performance.now() };
        port.postMessage('who');
    }
    return fresh.heard.length && fresh.heard[0] !== firstHeard[1];
}), 'a new worker after close()');

// ---- locks, held against the worker
const locks = navigator.locks;
let release = null;
const held = locks.request('shared-test', (lock) => {
    assert(lock instanceof Lock && lock.name === 'shared-test' && lock.mode === 'exclusive', 'the lock');
    return new Promise((resolve) => { release = resolve; });
});
assert(until(() => release), 'granted');
const abort = new AbortController();
const waiting = locks.request('shared-test', { signal: abort.signal }, () => 'never');
const state = get(locks.query(), 'query');
assert(state.held.some((l) => l.name === 'shared-test') && state.pending.length === 1, JSON.stringify(state));
abort.abort();
refused(waiting, 'AbortError', 'a request given up');
one.port.postMessage('lock');
assert(until(() => oneHeard.length === 2) && oneHeard[1].got === false, 'the worker cannot have it');
release('done');
assert(get(held, 'the holder') === 'done', "the callback's value");
one.port.postMessage('lock');
assert(until(() => oneHeard.length === 3) && oneHeard[2].got === true, 'and then it can');
const both = [];
get(Promise.all([1, 2].map((n) => locks.request('s', { mode: 'shared' }, async () => {
    both.push(n);
    while (both.length < 2) await new Promise((r) => setTimeout(r, 1));
}))), 'two shared holders at once');
refused(locks.request('-x', () => {}), 'NotSupportedError', 'a reserved name');

// ---- caches, seen by the worker
get(caches.delete('shared-test'), 'clear');
const cache = get(caches.open('shared-test'), 'open');
const url = 'https://example.com/a?x=1';
get(cache.put(url, new Response('first', { status: 203, headers: { 'x-a': 'b' } })), 'put');
get(cache.put(url, new Response('second', { status: 203, headers: { 'x-a': 'b' } })), 'put again');
const hit = get(cache.match(new Request(url)), 'match');
assert(hit.status === 203 && hit.headers.get('x-a') === 'b' && get(hit.text(), 'text') === 'second', 'the later one');
assert(get(cache.match('https://example.com/a'), 'match') === undefined, 'the query counts');
assert(get(cache.match('https://example.com/a', { ignoreSearch: true }), 'match'), 'unless it is ignored');
assert(get(cache.keys(), 'keys').map((r) => r.url).join() === url, 'one entry');
refused(cache.put(new Request(url, { method: 'POST', body: 'x' }), new Response('')), 'TypeError', 'a POST');
one.port.postMessage('cache');
assert(until(() => oneHeard.length === 4) && oneHeard[3].text === 'second', 'the worker reads it');
assert(get(cache.delete(url), 'delete') === true && get(cache.delete(url), 'delete') === false, 'deleted once');
assert(get(caches.has('shared-test'), 'has') && get(caches.delete('shared-test'), 'delete') &&
       !get(caches.has('shared-test'), 'has'), 'the cache goes');
console.log('shared worker ok');
