// A Blob and a File go to a worker and come back as what they were
// (docs/worker-api.js).
const heard = [];
const w = new Worker('../workers/worker_blob_message.js');
w.onmessage = (e) => heard.push(e.data);
w.onerror = (e) => heard.push({ error: e.message });

function there(blob) {
    w.postMessage({ blob, again: blob });
    assert(waitUntil(() => heard.length > 0, { timeoutMs: 20000, wallMs: 2 }), 'the worker answers');
    const said = heard.shift();
    assert(!said.error, 'the worker failed: ' + said.error);
    return said;
}

function textOf(blob) {
    let text = null;
    blob.text().then((t) => { text = t; });
    assert(waitUntil(() => text !== null), 'the text is read');
    return text;
}

const blob = there(new Blob(['h\u00e9llo ', new Uint8Array([119, 111])], { type: 'text/plain' }));
assert(blob.isBlob && !blob.isFile && blob.size === 9 && blob.type === 'text/plain', 'a Blob: ' + JSON.stringify(blob));
assert(blob.text === 'h\u00e9llo wo', 'its text: ' + blob.text);
assert(blob.same, 'one Blob named twice arrives as one');
assert(blob.back instanceof Blob && !(blob.back instanceof File), 'a Blob comes back');
assert(textOf(blob.back) === 'h\u00e9llo wo', 'with its bytes');

const file = there(new File(['x,y'], 'p\u00f6ints.csv', { type: 'text/csv', lastModified: 1234 }));
assert(file.isFile && file.name === 'p\u00f6ints.csv' && file.lastModified === 1234 && file.type === 'text/csv',
       'a File: ' + JSON.stringify(file));
assert(file.back instanceof File && file.back.name === 'p\u00f6ints.csv' && textOf(file.back) === 'x,y', 'a File comes back');

const none = there(new Blob([]));
assert(none.isBlob && none.size === 0 && none.text === '', 'an empty Blob: ' + JSON.stringify(none));

w.terminate();
console.log('blobs in messages ok');
