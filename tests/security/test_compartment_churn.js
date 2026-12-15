// Compartment churn stress test: rapidly creates, runs, and tears down child
// <appview> compartments with GC cycles between rounds to catch leaked
// Persistents, immortal wrapper cycles, or BrokitPumps/dynamic-function leaks.

const fs = require('fs');
const path = require('path');

const appSrc = 'appview_busy';
const ROUNDS = 6;

for (let i = 0; i < ROUNDS; ++i) {
    const messages = [];
    const onMsg = (e) => messages.push(e.data);
    window.addEventListener('message', onMsg);

    const av = document.createElement('appview');
    av.setAttribute('src', appSrc);
    av.style.cssText = 'position: absolute; left: 0; top: 0; width: 120px; height: 80px';
    document.body.appendChild(av);
    flush();

    const ready = waitUntil(() => av.running && messages.some((m) => m && m.ready),
                            { step: () => runFrames(1), wallMs: 5000 });
    assert(ready, `round ${i}: appview started`);

    av.stop();
    av.remove();
    window.removeEventListener('message', onMsg);
    flush();
    runFrames(1);
    if (typeof gc === 'function') gc();
}

// Host page must still function cleanly after repeated child compartment teardown.
let timerFired = false;
setTimeout(() => { timerFired = true; }, 10);
assert(waitUntil(() => timerFired, { step: () => { advanceTime(16); runFrames(1); }, wallMs: 2000 }),
       'host timers and brokit pumps remain healthy after compartment churn');

console.log('test_compartment_churn OK');
