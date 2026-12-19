// An error made in a Worker says where, in compiled code as in interpreted.
// A Worker's code runs on its compartment's own stack: a walk kept to the
// thread's found none of its compiled frames, so a Worker served from the
// native code cache, or whose functions had got hot, threw errors with no
// frames at all.

const src = `
let n = 0;
function inner(a) {
    n += a.at ? 1 : 2;
    return a.missing.deep;
}
function outer(a) { return inner(a); }
onmessage = () => {
    // (Hot, so that what throws at the last is compiled.)
    const full = { at: 1, missing: { deep: 1 } };
    for (let i = 0; i < 300000; i++) outer(full);
    try { outer({ at: 1 }); } catch (e) { postMessage(String(e.stack)); }
};`;

function pumpUntil(pred, ms) {
    const deadline = Date.now() + (ms || 15000);
    while (!pred() && Date.now() < deadline) { advanceTime(16); wallSleep(2); }
}

for (let i = 0; i < 2; i++) {
    const w = new Worker(URL.createObjectURL(new Blob([src], { type: 'text/javascript' })), { type: 'module' });
    let got = null;
    w.onmessage = (e) => { got = e.data; };
    w.onerror = (e) => { got = 'error: ' + e.message; };
    w.postMessage(1);
    pumpUntil(() => got !== null);
    w.terminate();
    assert(got !== null, 'the worker answered');
    assert(/blob-worker-\d+\.js:5:\d+/.test(got), 'the line that threw: ' + got);
    assert(/at outer .*blob-worker-\d+\.js:7:\d+/.test(got), 'its caller: ' + got);
}
