// Listeners on both sides of a Worker (docs/worker-api.js): once, signal,
// handleEvent objects, dispatchEvent, and the worker's own onerror, which is
// called with the message first and stops the page hearing of it by answering
// true.
const w = new Worker(URL.createObjectURL(new Blob([`
    const heard = [];
    const stop = new AbortController();
    addEventListener('message', () => heard.push('once'), { once: true });
    addEventListener('message', { handleEvent() { heard.push('object'); } });
    addEventListener('message', () => heard.push('signal'), { signal: stop.signal });
    addEventListener('mine', (e) => heard.push(e.type + (e.target === self) + e.isTrusted));
    onerror = function (message, file, line, column, error) {
        heard.push(['onerror', typeof message, typeof file, typeof line, typeof column, error && error.message].join());
        return error && error.message === 'kept';
    };
    addEventListener('error', (e) => { if (e.error && e.error.message === 'stopped') e.preventDefault(); });
    onmessage = (e) => {
        if (e.data === 'stop') stop.abort();
        else if (e.data === 'mine') heard.push('answer ' + dispatchEvent(new Event('mine')));
        else if (e.data === 'report') postMessage(heard.splice(0));
        else if (e.data.report) reportError(new Error(e.data.report));
        else if (e.data.listener) {
            const target = new EventTarget();
            target.addEventListener('x', () => { throw new Error(e.data.listener); });
            target.dispatchEvent(new Event('x'));
        }
        else if (e.data.fail) throw new Error(e.data.fail);
    };
`], { type: 'text/javascript' })));

assert(w instanceof EventTarget, 'a Worker is an EventTarget');
assert(w.onmessage === null && w.onerror === null && w.onmessageerror === null, 'handlers start null');

const replies = [];
w.onmessage = function (e) { assert(this === w && e.target === w && e.isTrusted, 'this and target'); replies.push(e.data); };
const ask = (...messages) => {
    const had = replies.length;
    for (const m of [...messages, 'report']) w.postMessage(m);
    assert(waitUntil(() => replies.length > had, { timeoutMs: 20000, wallMs: 2 }), 'the worker answers');
    return replies[had].join(' ');
};
// `report` is taken in onmessage, before its own listeners run.
let got = ask('a', 'b');
assert(got === 'once object signal object signal', got);
got = ask('mine');
assert(got === 'object signal minetruefalse answer true object signal', got);
got = ask('stop', 'c');
assert(got === 'object signal object object', got);

// ---- errors
const errors = [];
const page = { handleEvent(e) { errors.push(e.message); } };
w.addEventListener('error', page);
got = ask({ fail: 'kept' }, { fail: 'stopped' }, { fail: 'told' });
assert(got.includes('onerror,string,string,number,number,kept'), 'what onerror is given: ' + got);
assert(waitUntil(() => errors.length >= 1, { timeoutMs: 20000, wallMs: 2 }), 'the page hears of the one nobody stopped');
assert(errors.length === 1 && errors[0].includes('told'), 'and of no other: ' + errors.join(' | '));
errors.length = 0;
got = ask({ report: 'reported' }, { listener: 'in a listener' });
assert(got.includes('number,reported') && got.includes('number,in a listener'), 'reportError and a listener of an EventTarget: ' + got);
assert(waitUntil(() => errors.length === 2, { timeoutMs: 20000, wallMs: 2 }), 'the page hears of both: ' + errors.join(' | '));

// ---- the page's side
const heard = [];
const fn = () => heard.push('fn');
w.addEventListener('mine', fn);
w.addEventListener('mine', fn);
w.addEventListener('mine', () => heard.push('once'), { once: true });
w.dispatchEvent(new Event('mine'));
w.dispatchEvent(new Event('mine'));
assert(heard.join() === 'fn,once,fn', heard.join());
w.removeEventListener('mine', fn);
w.dispatchEvent(new Event('mine'));
assert(heard.length === 3, 'removed');
let threw = null;
try { w.dispatchEvent({ type: 'mine' }); } catch (e) { threw = e; }
assert(threw instanceof TypeError, 'an Event is wanted');
w.terminate();
console.log('worker listeners ok');
