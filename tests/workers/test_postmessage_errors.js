// Error paths of the structured-clone serializer (message serializer)
// via the Worker postMessage surface. The bro.net sendClone surface exercises
// the same paths in tests/net/test_net_channels_clone.js; this covers the
// worker channel and the worker-side (worker -> main) writer.
//
// The serializer caps recursion at depth 64 (both writer and reader, a
// TypeError) and rejects functions with a DataCloneError.
// Circular references clone as cycles, as structuredClone's do.

const workerPath = '../workers/worker_clone_errors.js';
const w = new Worker(workerPath);

let got = null;
w.onmessage = (e) => { got = e.data; };

function waitReply(what) {
    // advanceTime() delivers queued replies, wallSleep() gives the worker's
    // real thread CPU time; the budget is wall-clock so a loaded machine
    // (e.g. the parallel test runner) can't starve the worker out of a
    // virtual-time budget.
    const deadline = Date.now() + 15000;
    while (got === null && Date.now() < deadline) { advanceTime(16); wallSleep(2); }
    assert(got !== null, 'reply received for ' + what);
    const r = got;
    got = null;
    return r;
}

function expectTypeError(fn, what) {
    let threw = null;
    try { fn(); } catch (e) { threw = e; }
    assert(threw instanceof TypeError,
           what + ' rejected with TypeError (got ' + threw + ')');
    return threw;
}

// =========================================================================
// main -> worker: function anywhere in the graph throws DataCloneError
// =========================================================================
function expectCloneError(fn, what) {
    let threw = null;
    try { fn(); } catch (e) { threw = e; }
    assert(threw instanceof DOMException && threw.name === 'DataCloneError',
           what + ' rejected with DataCloneError (got ' + threw + ')');
}
expectCloneError(() => w.postMessage(() => 1), 'bare function');
expectCloneError(() => w.postMessage({ fn: () => 1 }), 'function in object');
expectCloneError(() => w.postMessage({ arr: [1, { deep: () => 1 }] }), 'function nested in array');
expectCloneError(() => w.postMessage(Symbol('s')), 'symbol');
expectCloneError(() => w.postMessage(document.body), 'DOM node');

// =========================================================================
// main -> worker: nesting beyond the depth limit throws TypeError
// =========================================================================
{
    let deep = { leaf: true };
    for (let i = 0; i < 100; i++) deep = { next: deep };
    const err = expectTypeError(() => w.postMessage(deep), 'over-deep object nesting');
    assert(/deeply nested/.test(err.message),
           'depth error names the nesting cause (' + err.message + ')');
}
{
    let deep = [true];
    for (let i = 0; i < 100; i++) deep = [deep];
    expectTypeError(() => w.postMessage(deep), 'over-deep array nesting');
}

// =========================================================================
// Circular references are not errors: they clone as cycles (the memory
// sends a repeat as a reference), and never trip the depth cap
// (test_postmessage_object_identity covers identity in full).
// =========================================================================
{
    const x = { name: 'x' }, y = { name: 'y', x };
    x.y = y;  // two-object cycle
    w.postMessage({ cmd: 'echo', payload: x });
    const r = waitReply('two-object cycle echo');
    assert(r.echo.y.x === r.echo && r.echo.y.name === 'y', 'a two-object cycle round-trips');
}

// =========================================================================
// Depth just under the limit round-trips main -> worker -> main intact
// =========================================================================
{
    let ok = { leaf: 60 };
    for (let i = 0; i < 60; i++) ok = { next: ok };
    w.postMessage({ cmd: 'echo', payload: ok });
    const r = waitReply('depth-60 echo');
    assert(r.depth === 60, 'worker saw 60 nesting hops (got ' + r.depth + ')');
    let cur = r.echo, hops = 0;
    while (cur && cur.next) { cur = cur.next; hops++; }
    assert(hops === 60 && cur.leaf === 60,
           'depth-60 payload round-trips intact (hops=' + hops + ')');
}

// =========================================================================
// worker -> main: the worker-side serializer rejects the same way
// =========================================================================
{
    w.postMessage({ cmd: 'postFunction' });
    const r = waitReply('worker-side function post');
    assert(r.result === 'threw', 'worker postMessage(function) threw (got ' + r.result + ')');
    assert(r.name === 'DataCloneError', 'worker-side rejection is a DataCloneError (got ' + r.name + ')');
}
{
    w.postMessage({ cmd: 'postDeep', depth: 100 });
    const r = waitReply('worker-side deep post');
    assert(r.result === 'threw', 'worker postMessage(100-deep) threw (got ' + r.result + ')');
    assert(r.name === 'TypeError', 'worker-side depth rejection is a TypeError (got ' + r.name + ')');
    assert(/deeply nested/.test(r.message),
           'worker-side depth error names the cause (' + r.message + ')');
}

// The channel is still healthy after all the rejected posts.
{
    w.postMessage({ cmd: 'echo', payload: { fine: 1 } });
    const r = waitReply('post-rejection echo');
    assert(r.echo && r.echo.fine === 1, 'worker channel still works after rejections');
}

w.terminate();
console.log('postmessage error-path tests passed');
