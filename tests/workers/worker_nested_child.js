// The worker worker_nested.js makes.
onmessage = (e) => {
    const { say, buffer, fail, beats } = e.data;
    if (fail) throw new Error(fail);
    if (beats) {
        const view = new Int32Array(beats);
        setInterval(() => Atomics.add(view, 0, 1), 1);
        return;
    }
    postMessage({ name, said: say, bytes: buffer ? buffer.byteLength : 0, search: location.search });
};
