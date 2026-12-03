// Nodes freed in an iframe's document are destroyed, not kept forever.
//
// Document::freeNode() queues a subtree until the document has laid out
// again, and the frame then drains the queue. Only the app's own document
// used to be drained: an iframe's (and a window host's, and a system
// panel's) queue grew for the life of the frame, so a page in an iframe that
// rebuilt its DOM kept every node it had ever thrown away.
//
// insertAdjacentHTML frees the container it parses into, one queued free a
// call, which makes the count exact.

const el = document.createElement('iframe');
el.setAttribute('src', 'iframe_child');
el.style.width = '200px';
el.style.height = '120px';
document.body.appendChild(el);
flush();

const cw = el.contentWindow;
assert(cw && cw.document, 'the iframe has a document');
advanceTime(50);
const base = __host.pendingDocumentFrees();

const N = 200;
for (let i = 0; i < N; i++)
    cw.document.body.insertAdjacentHTML('beforeend', '<b>' + i + '</b>');
const queued = __host.pendingDocumentFrees();
assert(queued >= base + N,
       'each insertAdjacentHTML queues its container in the iframe document: ' +
       queued + ' queued, ' + base + ' before');

advanceTime(50);
advanceTime(50);
const after = __host.pendingDocumentFrees();
assert(after <= base,
       'the iframe document drains what it freed once it has laid out: ' +
       after + ' still queued, ' + base + ' before');

console.log('test_subdoc_pending_frees OK');
