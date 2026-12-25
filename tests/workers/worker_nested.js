// A worker with workers of its own (test_nested_workers.js): the page's messages
// go down to the child, and what it answers comes back up.
const child = new Worker('worker_nested_child.js', { name: 'child' });
child.onmessage = (e) => postMessage({ from: 'child', data: e.data, isWorker: e.target === child });
child.addEventListener('error', (e) => postMessage({ from: 'error', message: e.message }));
onmessage = (e) => {
    if (e.data === 'byUrl') {
        const other = new Worker(new URL('worker_nested_child.js?second', location.href), { name: 'other' });
        other.onmessage = (m) => { postMessage({ from: 'byUrl', data: m.data }); other.terminate(); };
        other.postMessage({ say: 'hello' });
    } else if (e.data === 'close') {
        close();
    } else {
        child.postMessage(e.data, e.data.buffer ? [e.data.buffer] : []);
    }
};
