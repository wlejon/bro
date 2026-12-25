// A blob: URL is one name for the page and its workers (docs/file-api.js), and
// Blobs go through a MessageChannel and a BroadcastChannel.
const heard = [];
const w = new Worker('../workers/worker_blob_url.js');
w.onmessage = (e) => heard.push(e.data);
w.onerror = (e) => heard.push({ error: e.message });

function next() {
    assert(waitUntil(() => heard.length > 0, { timeoutMs: 20000, wallMs: 2 }), 'the worker answers');
    return heard.shift();
}
function settled(promise) {
    let end = null;
    promise.then((value) => { end = { value }; }, (error) => { end = { error }; });
    assert(waitUntil(() => end !== null, { timeoutMs: 20000, wallMs: 2 }), 'the promise settles');
    return end;
}
const textAt = (url) => settled(fetch(url).then((r) => r.text()));

const { made } = next();
assert(textAt(made).value === 'made in the worker', 'the page reads the URL of a worker');

const mine = URL.createObjectURL(new Blob(['made in the page']));
w.postMessage({ read: mine });
const read = next();
assert(read.text === 'made in the page', 'a worker reads the URL of the page: ' + JSON.stringify(read));

const script = URL.createObjectURL(new Blob(['self.loadedByBlob = 7;'], { type: 'text/javascript' }));
w.postMessage({ load: script });
const loaded = next();
assert(loaded.loaded === 7, 'importScripts of the URL of the page: ' + JSON.stringify(loaded));

w.postMessage({ revoke: mine });
assert(next().revoked, 'the worker revokes it');
assert(textAt(mine).error instanceof TypeError, 'and it is gone in the page');

w.terminate();
assert(waitUntil(() => textAt(made).error instanceof TypeError, { timeoutMs: 20000, wallMs: 2 }),
       'the URLs of a worker end with it');

// ---- messages that stay in the realm ---------------------------------------

function through(from, to, value) {
    let got = null;
    to.onmessage = (e) => { got = e.data; };
    from.postMessage(value);
    assert(waitUntil(() => got !== null, { timeoutMs: 20000, wallMs: 2 }), 'the message arrives');
    return got;
}
function checkFile(got, how) {
    assert(got.file instanceof File && got.file.name === 'a.txt' && got.file.type === 'text/plain', how + ': a File');
    assert(settled(got.file.text()).value === 'abc', how + ': its text');
    assert(got.blob instanceof Blob && !(got.blob instanceof File) && got.blob.size === 2, how + ': a Blob');
}
const value = { file: new File(['abc'], 'a.txt', { type: 'text/plain' }), blob: new Blob(['de']) };

const { port1, port2 } = new MessageChannel();
checkFile(through(port1, port2, value), 'a MessagePort');
let refused = null;
try { port1.postMessage(new Response('x')); } catch (e) { refused = e; }
assert(refused && refused.name === 'DataCloneError', 'a Response is refused: ' + refused);
port1.close();

const a = new BroadcastChannel('blobs'), b = new BroadcastChannel('blobs');
checkFile(through(a, b, value), 'a BroadcastChannel');
a.close();
b.close();

console.log('blob URLs across workers ok');
