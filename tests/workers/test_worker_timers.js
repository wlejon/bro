// A worker's timers run on its next turn: setTimeout(0) chained from promise
// reactions, a short setInterval, and plain promise turns all complete in a
// few milliseconds rather than waiting out the loop's idle wait (they once
// took ~500 ms per zero timer, because a timer set from a microtask after the
// loop's timer pass was not seen until the idle wait expired). The bounds are
// over many timers, so that stall shows as seconds while a loaded machine's
// scheduling stays far under them.

const w = new Worker('../workers/worker_timers.js');
const replies = {};
w.onmessage = (e) => { replies[e.data.cmd] = e.data; };

function run(msg) {
    delete replies[msg.cmd];
    w.postMessage(msg);
    assert(waitUntil(() => replies[msg.cmd], { stepMs: 1, wallMs: 1 }), msg.cmd + ': worker replied');
    return replies[msg.cmd];
}

// Warm-up: the first command compiles the handler's code paths.
run({ cmd: 'timeouts', n: 2 });

const N = 50;
const t = run({ cmd: 'timeouts', n: N });
console.log('worker setTimeout(0) x' + N + ': ' + t.ms + ' ms');
// The old 500 ms idle wait per timer came to 25 s for these.
assert(t.ms < 5000, N + ' chained setTimeout(0) took ' + t.ms + ' ms');

const iv = run({ cmd: 'interval', n: 20, ms: 1 });
console.log('worker setInterval(1) x20: ' + iv.ms + ' ms');
// And to 10 s for these.
assert(iv.ms < 5000, '20 ticks of a 1 ms interval took ' + iv.ms + ' ms');

const p = run({ cmd: 'promises', n: 10000 });
console.log('worker 10000 promise turns: ' + p.ms + ' ms');

const o = run({ cmd: 'order' });
assert(o.order === 't1,m1,t2', 'a timer\'s microtasks run before the next timer: ' + o.order);

// A single zero timer set from a microtask (the chain above is fifty of them).
const idle = run({ cmd: 'idleThenTimeout' });
console.log('worker setTimeout(0) from a microtask: ' + idle.ms + ' ms');

w.terminate();
