// Ending a Worker that is in a long native call waits for nothing: not
// terminate(), not a reload, not the end of the run. The thread ends when its
// call comes back, and what it would say by then is not heard.
const cp = require('child_process'), fs = require('fs'), os = require('os'), path = require('path');

const heard = [];
const channel = new BroadcastChannel('busy');
channel.onmessage = e => heard.push('channel ' + e.data);
function busy(seconds, inner = false) {
    const state = new Int32Array(new SharedArrayBuffer(4)), ends = new MessageChannel();
    const worker = new Worker('../workers/worker_busy.js');
    worker.onmessage = e => heard.push(e.data);
    worker.onerror = e => heard.push('error ' + e.message);
    ends.port1.onmessage = e => heard.push('port ' + e.data);
    worker.postMessage({ state: state.buffer, seconds, inner, port: ends.port2 }, [ends.port2]);
    assert(waitUntil(() => Atomics.load(state, 0) === 1, { timeoutMs: 60000, wallMs: 2 }), 'the worker is in its call');
    return { worker, state };
}
function forSeconds(s) { const until = perf.now() + s * 1000; waitUntil(() => perf.now() > until, { timeoutMs: 1e7, wallMs: 5 }); }

for (const inner of [false, true]) {
    const { worker, state } = busy(2, inner);
    assert(waitUntil(() => heard.length === 1 && heard[0] === 'before', { wallMs: 2 }), 'what it says before is heard: ' + heard);
    const t = perf.now();
    worker.terminate();
    const took = perf.now() - t;
    assert(Atomics.load(state, 0) === 1, 'it is still in the call');
    assert(took < 500, `terminate() returns at once: ${took.toFixed(0)} ms${inner ? ', of a worker whose own is busy' : ''}`);
    worker.terminate(); worker.postMessage('nobody');
    __host.gc();  // (the Worker object goes while its thread is in the call)
    forSeconds(4);
    assert(heard.join() === 'before', 'and nothing comes after: ' + heard);
    heard.length = 0;
}

// Sent, and not yet delivered when it is ended: gone too.
{
    const { worker } = busy(0.2);
    worker.terminate(); forSeconds(0.5);
    assert(!heard.includes('after'), 'nothing after the end: ' + heard);
}
channel.close();

// A run that ends, or reloads, with one in a call of a minute.
const app = path.join(os.tmpdir(), 'bro-busy-worker-' + process.pid + '-' + Date.now());
fs.mkdirSync(app);
fs.copyFileSync(path.join(process.env.BRO_APP_DIR, '..', 'workers', 'worker_busy.js'), path.join(app, 'busy.js'));
fs.writeFileSync(path.join(app, 'index.html'), '<!DOCTYPE html><script src="main.js"></' + 'script>');
fs.writeFileSync(path.join(app, 'main.js'), `
    globalThis.boot = Number(localStorage.getItem('boot') || 0) + 1; localStorage.setItem('boot', boot);
    globalThis.start = (seconds) => {
        const state = globalThis.state = new Int32Array(new SharedArrayBuffer(4));
        const w = globalThis.w = new Worker('busy.js');
        w.onmessage = e => console.log('HEARD ' + e.data);
        w.postMessage({ state: state.buffer, seconds });
        assert(waitUntil(() => Atomics.load(state, 0) === 1, { timeoutMs: 60000, wallMs: 2 }), 'in its call');
    };
    addEventListener('pagehide', () => { require('fs').appendFileSync('kept.txt', 'boot ' + boot + ';'); });
`);
function run(...steps) {
    const kept = path.join(app, 'kept.txt');
    if (fs.existsSync(kept)) fs.unlinkSync(kept);
    const t = perf.now();
    const r = cp.spawnSync(process.execPath, [app, '-e', steps.join('; ')], { encoding: 'utf8', cwd: app, timeout: 55000 });
    return { status: r.status, out: String(r.stdout) + String(r.stderr), seconds: (perf.now() - t) / 1000,
             kept: fs.existsSync(kept) ? fs.readFileSync(kept, 'utf8') : '' };
}
{
    const r = run('start(60)', 'console.log("END")');
    assert(r.status === 0 && /END/.test(r.out), 'a run ends well with a worker in a call: ' + r.status + '\n' + r.out.slice(-2000));
    assert(r.seconds < 40, 'without waiting for it: ' + r.seconds.toFixed(1) + ' s');
    assert(/boot \d+;/.test(r.kept), 'and the page was told: ' + r.kept);
}
{
    const r = run('start(60)', 'assert(false, "as it is")');
    assert(r.status === 1, 'its exit code is the one it would have had: ' + r.status + '\n' + r.out.slice(-2000));
}
{
    const r = run('start(2)', 'const t = perf.now()', 'location.reload()', 'runFrames(3, { stepMs: 16 })', 'console.log("RELOAD " + Math.round(perf.now() - t))',
        'const u = perf.now() + 3500', 'waitUntil(() => perf.now() > u, { timeoutMs: 1e7, wallMs: 5 })', 'console.log("LAST")');
    const ms = Number(r.out.match(/RELOAD (\d+)/)?.[1]);
    assert(r.status === 0 && /LAST/.test(r.out), 'a reload with one: ' + r.status + '\n' + r.out.slice(-2000));
    assert(ms < 1500, 'which waits for nothing: ' + ms + ' ms');
    assert(!/HEARD after/.test(r.out), 'and hears nothing of it');
}
console.log('PASS');
