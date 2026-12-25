// A worker makes workers of its own, which answer it and end with it
// (docs/worker-api.js).
const heard = [];
const w = new Worker('../workers/worker_nested.js');
w.onmessage = (e) => heard.push(e.data);
w.onerror = (e) => heard.push({ from: 'page error', message: e.message });

/** The next message sent up as `from`. */
function next(from, what) {
    let found = null;
    assert(waitUntil(() => (found = heard.find((m) => m.from === from)), { timeoutMs: 20000, wallMs: 2 }),
           what + '; heard ' + JSON.stringify(heard));
    heard.splice(heard.indexOf(found), 1);
    return found;
}

// ---- there and back; the child's path is of the worker's folder
w.postMessage({ say: 'hi' });
const hi = next('child', 'the child answers');
assert(hi.isWorker && hi.data.name === 'child' && hi.data.said === 'hi', 'answer: ' + JSON.stringify(hi));

const buffer = new ArrayBuffer(4096);
w.postMessage({ buffer }, [buffer]);
assert(next('child', 'a buffer goes down').data.bytes === 4096 && buffer.byteLength === 0, 'transferred twice');

w.postMessage('byUrl');
const byUrl = next('byUrl', 'a URL made from location');
assert(byUrl.data.name === 'other' && byUrl.data.search === '?second', 'by URL: ' + JSON.stringify(byUrl));

// ---- the child's error is heard by its maker
w.postMessage({ fail: 'broken' });
assert(/broken/.test(next('error', "the child's error").message), 'the message');

// ---- they end with their parent
function endsWith(parent, end, what) {
    const beats = new SharedArrayBuffer(4);
    const view = new Int32Array(beats);
    parent.postMessage({ beats });
    assert(waitUntil(() => Atomics.load(view, 0) > 3, { timeoutMs: 20000, wallMs: 2 }), what + ': the child beats');
    end();
    // Still for 100 ms of real time, at some point.
    let last = -1, since = 0;
    assert(waitUntil(() => {
        const now = Atomics.load(view, 0);
        if (now !== last) { last = now; since = Date.now(); }
        return Date.now() - since > 100;
    }, { timeoutMs: 20000, wallMs: 5 }), what + ': the child ends');
}
endsWith(w, () => w.terminate(), 'terminate');
const closing = new Worker('../workers/worker_nested.js');
endsWith(closing, () => closing.postMessage('close'), 'close');
assert(heard.length === 0, 'nothing else was heard: ' + JSON.stringify(heard));
console.log('nested workers ok');
