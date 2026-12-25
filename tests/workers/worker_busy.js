// Worker of test_worker_end_busy.js: one native call of about `seconds`, that
// nothing can interrupt. `state` says how far it is: 1 in the call, 2 past it.
const crypto = require('crypto');
onmessage = ({ data }) => {
    if (data.inner) {
        const inner = new Worker('../workers/worker_busy.js');
        inner.onmessage = e => postMessage(e.data);
        inner.postMessage({ ...data, inner: false, port: null });
        return;
    }
    const state = new Int32Array(data.state), tell = new BroadcastChannel('busy');
    const t = performance.now();
    crypto.pbkdf2Sync('a', 'b', 200000, 32, 'sha256');
    const rounds = Math.ceil(200000 * data.seconds * 1000 / Math.max(1, performance.now() - t));
    postMessage('before');
    Atomics.store(state, 0, 1);
    crypto.pbkdf2Sync('a', 'b', rounds, 32, 'sha256');
    postMessage('after'); data.port?.postMessage('after'); tell.postMessage('after');
    Atomics.store(state, 0, 2);
};
