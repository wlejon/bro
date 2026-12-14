// Preemptible Worker.terminate() (infinite JS loop + Atomics.wait) and
// immediate Atomics.waitAsync idle wakeups (notify + timeout).
function pumpUntil(pred) {
    return !!waitUntil(pred, { wallMs: 2 });
}

// 1. Preempt Worker stuck in an infinite JS loop. The bound is a hang bound:
// without preemption terminate() never returns.
{
    const sab = new SharedArrayBuffer(32);
    const sig = new Int32Array(sab);
    const w = new Worker('../workers/worker_preempt_and_wake.js');
    w.postMessage({ cmd: 'spin', sab });
    assert(pumpUntil(() => Atomics.load(sig, 0) === 1), 'spin worker entered loop');
    const t0 = Date.now();
    w.terminate();
    const elapsed = Date.now() - t0;
    assert(elapsed < 10000, 'terminate() preempted infinite JS loop (' + elapsed + ' ms)');
}

// 2. Preempt Worker blocked indefinitely in Atomics.wait().
{
    const sab = new SharedArrayBuffer(32);
    const sig = new Int32Array(sab);
    const w = new Worker('../workers/worker_preempt_and_wake.js');
    w.postMessage({ cmd: 'wait-forever', sab });
    assert(pumpUntil(() => Atomics.load(sig, 0) === 1), 'wait worker entered Atomics.wait');
    wallSleep(10);
    const t0 = Date.now();
    w.terminate();
    const elapsed = Date.now() - t0;
    assert(elapsed < 10000, 'terminate() woke and joined Atomics.wait worker (' + elapsed + ' ms)');
}

// 3 and 4. An idle Worker awaiting Atomics.waitAsync wakes at once on a
// notify, and at its timeout, rather than at the end of its 500 ms idle sleep.
// Timed over ROUNDS waits, so a stall shows as ROUNDS x 500 ms against a bound
// a loaded machine's scheduling stays far under.
{
    const ROUNDS = 8, BOUND = ROUNDS * 250;
    const sab = new SharedArrayBuffer(32);
    const sig = new Int32Array(sab);
    const w = new Worker('../workers/worker_preempt_and_wake.js');
    const msgs = [];
    w.onmessage = (e) => msgs.push(e.data);
    const got = (cmd, slot) => msgs.find((m) => m.cmd === cmd && m.slot === slot);

    let notifyMs = 0;
    for (let i = 0; i < ROUNDS; i++) {
        msgs.length = 0;
        w.postMessage({ cmd: 'arm-wait-async', sab, slot: 2 });
        assert(pumpUntil(() => got('armed', 2)), 'armed for notify, round ' + i);
        wallSleep(40); // ensure worker has parked in its idle condvar wait

        const t0 = Date.now();
        const woken = Atomics.notify(sig, 2, 1);
        assert(woken === 1, 'notify woke idle async waiter, got ' + woken);
        assert(pumpUntil(() => got('async-done', 2)), 'notified waitAsync settled, round ' + i);
        notifyMs += Date.now() - t0;
        assert(got('async-done', 2).status === 'ok', 'idle waitAsync resolved ok: ' + JSON.stringify(got('async-done', 2)));
    }
    assert(notifyMs < BOUND, 'idle Worker woke on notify without its idle sleep stall (' + ROUNDS + ' wakes in ' +
           notifyMs + ' ms)');

    let timeoutMs = 0;
    for (let i = 0; i < ROUNDS; i++) {
        msgs.length = 0;
        w.postMessage({ cmd: 'arm-wait-async', sab, slot: 3, timeoutMs: 40 });
        assert(pumpUntil(() => got('armed', 3)), 'armed with a timeout, round ' + i);
        const t1 = Date.now();
        assert(pumpUntil(() => got('async-done', 3)), 'timed waitAsync settled, round ' + i);
        timeoutMs += Date.now() - t1;
        assert(got('async-done', 3).status === 'timed-out', 'idle waitAsync timed out: ' + JSON.stringify(got('async-done', 3)));
    }
    assert(timeoutMs < BOUND + ROUNDS * 40, 'idle Worker waitAsync timeout folded into idle wait (' + ROUNDS +
           ' timeouts of 40 ms in ' + timeoutMs + ' ms)');

    w.terminate();
}

console.log('test_worker_preempt_and_wake OK');
