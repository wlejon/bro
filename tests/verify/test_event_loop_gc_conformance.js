// M48 Track 4B: Real-code Event-Loop, Microtask, Timer, rAF, Observer, Fiber &
// Full Moving-GC Host-Binding Rooting Conformance Oracle (src/bronze_host/ + src/engine/).
//
// Verifies against the real bro-headless runtime:
//   1. Exact hostFrame seam ordering (src/bronze_host/dom_globals.cpp):
//      - Synchronous -> Promise.then / queueMicrotask FIFO & nested drain before timers/rAF
//      - Within a single frame seam: timers (step 4) -> rAF (step 5) -> microtasks &
//        MutationObserver (step 6) -> ResizeObserver with measured new size (step 6b)
//      - Timer ordering: earlier delay before later, equal delays FIFO, clearTimeout before
//        due, sibling clearTimeout from inside an earlier due timer, self-clearTimeout,
//        setTimeout extra-argument forwarding, no early firing of nested timers, setInterval
//      - rAF timestamp contract: numeric, agrees with performance.now() in same frame,
//        strictly monotonic across frames, active-batch cancelAnimationFrame
//      - Fault isolation + window 'error' & 'unhandledrejection'/'rejectionhandled' events
//   2. Concurrent <appview> compartment scheduling fairness & fault/stop isolation:
//      - Two concurrent <appview> compartments interleaved with host timers both progress;
//        uncaught exception in childA does not disturb childB or host; avA.stop() revokes
//        childA's pending timers/rAF while childB continues cleanly
//   3. Real full moving-GC stress (`__host.gc()` + `__host.domSweep()` + `mem --trim`):
//      - Verifies collection actually reclaims unreferenced JS objects & detached DOM nodes
//        (via WeakRef) while preserving ALL rooted live handles across 4 full GC cycles:
//        DOM Elements, detached-then-reattached subtree, event listeners, Canvas2D + Path2D +
//        CanvasGradient + ImageData, TypedArrays, pending setTimeout (+ args) / rAF /
//        microtask / MutationObserver closures, and real bro.* HostClass handles
//        (`bro.table.create` + `TableSnapshot`, `bro.tensor.createTensor`, `bro.image.gradient`,
//        `TextEncoder`).

const fs = require('fs');
const os = require('os');
const path = require('path');

function trimHeap() {
    const id = controlCommand('mem', '--trim');
    for (let i = 0; i < 60; i++) {
        const r = controlResult(id);
        if (r) {
            assert(r.ok, 'mem --trim succeeded: ' + r.payload);
            return r.payload;
        }
        advanceTime(16);
    }
    throw new Error('mem --trim timed out');
}

function fullGcAndSweep() {
    assert(__host && typeof __host.gc === 'function' && typeof __host.domSweep === 'function',
           '__host.gc and __host.domSweep hooks must be available in bro-headless');
    __host.gc();
    __host.domSweep();
    __host.gc();
}

function allocChurn(rounds) {
    let sink = 0;
    for (let r = 0; r < rounds; r++) {
        const arr = new Array(256);
        for (let i = 0; i < 256; i++) {
            arr[i] = { k: 's_' + r + '_' + i, v: (r * 31 + i) | 0, nested: [i, r] };
        }
        const buf = new Float32Array(128);
        buf[0] = r;
        buf[127] = r * 0.5;
        sink += arr[r & 255].v + buf[127];
    }
    return sink;
}

// ============================================================================
// 1. Event-Loop, Microtask, Timer, rAF & Observer Ordering Conformance
// ============================================================================
function checkEventLoopAndMicrotaskOrdering() {
    // Prepare ResizeObserver target and settle its initial 40x20 observation BEFORE the test frame
    // so step-6b ResizeObserver ONLY fires in response to raf1's width change to 120px!
    const obsTarget = document.createElement('div');
    obsTarget.style.width = '40px';
    obsTarget.style.height = '20px';
    document.body.appendChild(obsTarget);
    flush();

    const log = [];
    let initialRoSeen = false;
    let measuredRoWidth = -1;
    const ro = new ResizeObserver((entries) => {
        const w = entries && entries.length > 0 && entries[0].contentRect ? entries[0].contentRect.width : -1;
        if (!initialRoSeen) {
            initialRoSeen = true;
            assert(Math.abs(w - 40) < 1, 'initial ResizeObserver observed 40px, got ' + w);
            return;
        }
        measuredRoWidth = w;
        log.push('ro:step6b');
    });
    ro.observe(obsTarget);
    advanceTime(16);
    assert(initialRoSeen, 'initial ResizeObserver baseline settled before ordering frame');

    let timerNestedFired = false;
    let rafSiblingRan = false;
    let cancelledTimerRan = false;
    let siblingCancelledTimerRan = false;
    let selfCancelCount = 0;
    let forwardedArgOk = false;

    // 1a. Step-1 microtask FIFO interleaving (Promise.then + queueMicrotask) + nested drain.
    Promise.resolve().then(() => {
        log.push('mt:p1');
        queueMicrotask(() => log.push('mt:nested_from_p1'));
    });
    queueMicrotask(() => {
        log.push('mt:q1');
        Promise.resolve().then(() => log.push('mt:nested_from_q1'));
    });
    Promise.resolve().then(() => log.push('mt:p2'));

    // 1b. Timers: delay ordering, FIFO ties, pre-due cancel, in-batch sibling cancel,
    //     self-cancel, extra argument forwarding, and non-early nested timer.
    const tCancel = setTimeout(() => { cancelledTimerRan = true; log.push('timer:CANCELLED'); }, 5);
    clearTimeout(tCancel);

    let tSiblingCancelId = 0;
    let tSelfId = 0;
    setTimeout(() => log.push('timer:12ms'), 12);
    setTimeout((obj, n) => {
        log.push('timer:5ms');
        forwardedArgOk = Boolean(obj && obj.tag === 'arg-fwd' && n === 42);
        clearTimeout(tSiblingCancelId);
        queueMicrotask(() => log.push('mt:from_timer_5ms'));
        setTimeout(() => {
            timerNestedFired = true;
            log.push('timer:nested_+20ms');
        }, 20);
    }, 5, { tag: 'arg-fwd' }, 42);
    tSiblingCancelId = setTimeout(() => {
        siblingCancelledTimerRan = true;
        log.push('timer:SIBLING_CANCELLED');
    }, 8);
    tSelfId = setTimeout(() => {
        selfCancelCount++;
        clearTimeout(tSelfId);
        log.push('timer:10ms_a');
    }, 10);
    setTimeout(() => log.push('timer:10ms_b'), 10);

    // 1c. MutationObserver + rAF active-batch cancel + rAF timestamp agreement & monotonicity.
    const mo = new MutationObserver(() => log.push('mo:from_raf1'));
    mo.observe(obsTarget, { attributes: true });

    let raf2Id = 0;
    let rafTs1 = -1;
    let rafPerfNow1 = -1;
    let rafTs3 = -1;
    requestAnimationFrame((ts) => {
        rafTs1 = ts;
        rafPerfNow1 = performance.now();
        log.push('raf:1');
        cancelAnimationFrame(raf2Id);
        obsTarget.setAttribute('data-tick', '1');
        obsTarget.style.width = '120px';
        queueMicrotask(() => log.push('mt:from_raf1'));
    });
    raf2Id = requestAnimationFrame(() => {
        rafSiblingRan = true;
        log.push('raf:2_SHOULD_BE_CANCELLED');
    });
    requestAnimationFrame((ts) => {
        rafTs3 = ts;
        log.push('raf:3');
    });

    advanceTime(16);

    assert(!cancelledTimerRan, 'clearTimeout prevented pre-due timer');
    assert(!siblingCancelledTimerRan, 'clearTimeout inside earlier due timer cancelled same-batch sibling');
    assert(selfCancelCount === 1, 'self-cancelling timer ran exactly once');
    assert(forwardedArgOk, 'setTimeout forwarded extra arguments accurately');
    assert(!rafSiblingRan, 'cancelAnimationFrame inside raf1 cancelled active-batch sibling raf2');
    assert(!timerNestedFired, 'nested +20ms timer did not fire prematurely');
    assert(typeof rafTs1 === 'number' && Number.isFinite(rafTs1) && rafTs1 === rafTs3 &&
           Math.abs(rafTs1 - rafPerfNow1) < 1e-6,
           'rAF callbacks in same frame receive numeric ts agreeing with performance.now(): ' +
           rafTs1 + ' vs ' + rafPerfNow1);

    // Verify exact step-1 -> step-4 -> step-5 -> step-6 -> step-6b ordering.
    const expectedPrefix = ['mt:p1', 'mt:q1', 'mt:p2', 'mt:nested_from_p1', 'mt:nested_from_q1'];
    assert(JSON.stringify(log.slice(0, expectedPrefix.length)) === JSON.stringify(expectedPrefix),
           'step-1 microtask FIFO + nested drain mismatch: ' + JSON.stringify(log));

    const idxT5 = log.indexOf('timer:5ms');
    const idxT10a = log.indexOf('timer:10ms_a');
    const idxT10b = log.indexOf('timer:10ms_b');
    const idxT12 = log.indexOf('timer:12ms');
    const idxRaf1 = log.indexOf('raf:1');
    const idxRaf3 = log.indexOf('raf:3');
    const idxMtTimer = log.indexOf('mt:from_timer_5ms');
    const idxMtRaf = log.indexOf('mt:from_raf1');
    const idxMo = log.indexOf('mo:from_raf1');
    const idxRo = log.indexOf('ro:step6b');

    assert(idxT5 > 4 && idxT5 < idxT10a && idxT10a < idxT10b && idxT10b < idxT12,
           'timers fire in (dueTime, FIFO) order: ' + JSON.stringify(log));
    assert(idxT12 < idxRaf1 && idxRaf1 < idxRaf3,
           'step-4 timers fire before step-5 rAF: ' + JSON.stringify(log));
    // The animation update between timers and rAF has a microtask checkpoint of its own.
    assert(idxT5 < idxMtTimer && idxMtTimer < idxRaf1,
           'microtasks of step-4 timers drain before step-5 rAF: ' + JSON.stringify(log));
    // Each callback is a task's script: what it queued runs before the next one, the
    // observer's microtask (queued by the attribute) ahead of the callback's own.
    assert(idxRaf1 < idxMo && idxMo < idxMtRaf && idxMtRaf < idxRaf3,
           'microtasks and MutationObserver drain after each rAF callback, in FIFO order: ' + JSON.stringify(log));
    assert(idxRo > idxMtRaf && idxRo > idxMo && Math.abs(measuredRoWidth - 120) < 1,
           'step-6b ResizeObserver fires after step-6 with updated 120px width (got ' + measuredRoWidth + '): ' +
           JSON.stringify(log));

    // Verify strict rAF timestamp monotonicity across frames & nested +20ms timer firing.
    // advanceTime(24) steps in 16ms frame ticks, so rAF fires on the first +16ms tick.
    let rafTsNext = -1;
    requestAnimationFrame((ts) => { rafTsNext = ts; });
    advanceTime(24);
    assert(rafTsNext > rafTs1 && Math.abs((rafTsNext - rafTs1) - 16) < 1e-3,
           'rAF timestamp strictly monotonic (+16ms frame tick): ' + rafTs1 + ' -> ' + rafTsNext);
    assert(timerNestedFired && log.includes('timer:nested_+20ms'),
           'nested +20ms timer fires once virtual clock passes due time');

    mo.disconnect();
    ro.disconnect();
    obsTarget.remove();

    // 1d. setInterval cadence & clearInterval stop guarantee.
    let ticks = 0;
    const iv = setInterval(() => {
        ticks++;
        if (ticks === 3) clearInterval(iv);
    }, 10);
    for (let i = 0; i < 6; i++) advanceTime(10);
    assert(ticks === 3, 'setInterval fired exactly 3 times and stopped on clearInterval, got ' + ticks);

    // 1e. Fault isolation + window 'error' and 'unhandledrejection'/'rejectionhandled' integrity.
    const seenErrors = [];
    const onError = (ev) => { seenErrors.push(String(ev && ev.message || '')); };
    window.addEventListener('error', onError);

    let unhandledReason = null;
    let handledLate = false;
    const onUnhandled = (ev) => {
        unhandledReason = ev && ev.reason;
        if (ev && typeof ev.preventDefault === 'function') ev.preventDefault();
    };
    const onHandled = () => { handledLate = true; };
    window.addEventListener('unhandledrejection', onUnhandled);
    window.addEventListener('rejectionhandled', onHandled);

    let survivedMt = false;
    let survivedTimer = false;
    let survivedRaf = false;
    queueMicrotask(() => { throw new Error('expected_microtask_fault'); });
    queueMicrotask(() => { survivedMt = true; });
    setTimeout(() => { throw new Error('expected_timer_fault'); }, 4);
    setTimeout(() => { survivedTimer = true; }, 4);
    requestAnimationFrame(() => { throw new Error('expected_raf_fault'); });
    requestAnimationFrame(() => { survivedRaf = true; });

    const lateRej = Promise.reject(new Error('expected_late_rejection'));
    advanceTime(16);

    assert(survivedMt && survivedTimer && survivedRaf,
           'callback faults must not poison sibling microtask/timer/rAF queues');
    assert(seenErrors.some((m) => m.includes('expected_microtask_fault')) &&
           seenErrors.some((m) => m.includes('expected_timer_fault')) &&
           seenErrors.some((m) => m.includes('expected_raf_fault')),
           'window error events preserve thrown Error messages: ' + JSON.stringify(seenErrors));
    assert(unhandledReason && String(unhandledReason.message || unhandledReason).includes('expected_late_rejection'),
           'unhandledrejection delivered rejected Error reason');

    lateRej.catch(() => {});
    advanceTime(16);
    assert(handledLate, 'rejectionhandled fired after late .catch() attachment');

    window.removeEventListener('error', onError);
    window.removeEventListener('unhandledrejection', onUnhandled);
    window.removeEventListener('rejectionhandled', onHandled);
}

// ============================================================================
// 2. Concurrent <appview> Compartment Fairness, Fault Isolation & Stop Revocation
// ============================================================================
function checkMultiCompartmentSchedulingFairness() {
    const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'bro_evloop_fiber_'));
    try {
        const makeChild = (name, extraScript) => {
            const dir = path.join(tmpRoot, name);
            fs.mkdirSync(dir, { recursive: true });
            fs.writeFileSync(path.join(dir, 'bro.json'), JSON.stringify({
                id: 'org.bro.test.EvLoop_' + name,
                name,
            }));
            fs.writeFileSync(path.join(dir, 'index.html'),
                '<!doctype html><html><body><script>\n' +
                'const trace = [];\n' +
                'Promise.resolve().then(() => trace.push("mt1"));\n' +
                'queueMicrotask(() => trace.push("mt2"));\n' +
                extraScript + '\n' +
                'setTimeout(() => {\n' +
                '  trace.push("t1");\n' +
                '  requestAnimationFrame(() => {\n' +
                '    trace.push("raf1");\n' +
                '    parent.postMessage({ child: ' + JSON.stringify(name) + ', stage: "done", trace }, "*");\n' +
                '  });\n' +
                '}, 8);\n' +
                '</script></body></html>\n');
            return dir;
        };

        // childA throws an uncaught timer error AND schedules a late 80ms timer that MUST be revoked on stop().
        const dirA = makeChild('childA',
            'setTimeout(() => { throw new Error("childA_isolated_fault"); }, 4);\n' +
            'setTimeout(() => { parent.postMessage({ child: "childA", stage: "revoked_late" }, "*"); }, 80);\n');
        const dirB = makeChild('childB',
            'setTimeout(() => { parent.postMessage({ child: "childB", stage: "late_ok" }, "*"); }, 80);\n');

        const received = {};
        let childALateFired = false;
        let childBLateFired = false;
        const onMsg = (e) => {
            if (!e.data || !e.data.child) return;
            if (e.data.stage === 'done') received[e.data.child] = e.data.trace;
            if (e.data.child === 'childA' && e.data.stage === 'revoked_late') childALateFired = true;
            if (e.data.child === 'childB' && e.data.stage === 'late_ok') childBLateFired = true;
        };
        window.addEventListener('message', onMsg);

        const avA = document.createElement('appview');
        const avB = document.createElement('appview');
        avA.style.width = '64px'; avA.style.height = '32px';
        avB.style.width = '64px'; avB.style.height = '32px';
        avA.setAttribute('src', dirA);
        avB.setAttribute('src', dirB);
        document.body.appendChild(avA);
        document.body.appendChild(avB);

        let hostTicks = 0;
        const hostIv = setInterval(() => { hostTicks++; }, 16);

        assert(waitUntil(() => received.childA && received.childB, {
            timeoutMs: 3000,
            step: () => advanceTime(16),
        }), 'both concurrent <appview> compartments completed despite childA uncaught fault');
        assert(hostTicks >= 1, 'host event loop was not starved by concurrent <appview> compartments');
        assert(JSON.stringify(received.childA) === JSON.stringify(['mt1', 'mt2', 't1', 'raf1']),
               'childA event-loop order exact: ' + JSON.stringify(received.childA));
        assert(JSON.stringify(received.childB) === JSON.stringify(['mt1', 'mt2', 't1', 'raf1']),
               'childB event-loop order exact: ' + JSON.stringify(received.childB));

        // Stop ONLY childA before t=80ms: childA's pending 80ms timer MUST NOT fire, while childB's MUST!
        avA.stop();
        assert(waitUntil(() => childBLateFired, {
            timeoutMs: 3000,
            step: () => advanceTime(16),
        }), 'childB continued executing pending timers cleanly after avA.stop()');
        assert(!childALateFired, 'avA.stop() revoked childA pending timers without affecting childB');

        clearInterval(hostIv);
        avB.stop();
        avA.remove();
        avB.remove();
        window.removeEventListener('message', onMsg);
        advanceTime(16);
    } finally {
        fs.rmSync(tmpRoot, { recursive: true, force: true });
    }
}

// ============================================================================
// 3. Real Full Moving-GC Stress (`__host.gc()` + `__host.domSweep()` + `mem --trim`)
//    & HostClass / DOM / Canvas2D / Closure Rooting Conformance
// ============================================================================
function checkGcStressAndHostRooting() {
    // 3a. Non-vacuous reclamation proof: unreferenced JS objects & detached DOM nodes
    //     MUST actually be reclaimed by __host.gc() + __host.domSweep()!
    let weakObjRef = null;
    let weakDomRef = null;
    (() => {
        const ephemeralObj = { payload: 'reclaim-me', arr: new Uint8Array(1024) };
        const ephemeralDiv = document.createElement('div');
        ephemeralDiv.textContent = 'reclaim-dom-me';
        weakObjRef = new WeakRef(ephemeralObj);
        weakDomRef = new WeakRef(ephemeralDiv);
    })();
    fullGcAndSweep();
    advanceTime(16);
    fullGcAndSweep();
    assert(weakObjRef.deref() === undefined, '__host.gc() actually collected unreferenced JS object (non-vacuous)');
    assert(weakDomRef.deref() === undefined, '__host.domSweep() + __host.gc() actually collected detached DOM node');

    // 3b. Rooted DOM subtrees (attached AND detached-then-reattached) + event listeners.
    const rootDiv = document.createElement('div');
    rootDiv.id = 'gc-root-container';
    document.body.appendChild(rootDiv);

    const liveNodes = [];
    const listenerHits = new Int32Array(24);
    for (let i = 0; i < 24; i++) {
        const el = document.createElement('div');
        el.id = 'live-node-' + i;
        el.setAttribute('data-idx', String(i));
        el.textContent = 'payload_' + i;
        el.classList.add('cls-' + i);
        const secretClosure = { tag: 'secret_' + i, expected: i * 17 + 3 };
        el.addEventListener('custom-gc-ping', () => {
            assert(secretClosure.tag === 'secret_' + i && secretClosure.expected === i * 17 + 3,
                   'closure captured in DOM event listener survived full GC intact');
            listenerHits[i]++;
        });
        rootDiv.appendChild(el);
        liveNodes.push(el);
    }

    const detachedSubtree = document.createElement('section');
    const detachedChild = document.createElement('span');
    detachedChild.textContent = 'detached-survivor';
    detachedSubtree.appendChild(detachedChild);

    // 3c. Rooted Canvas2D + Path2D + CanvasGradient + ImageData + TypedArray.
    const canvas = document.createElement('canvas');
    canvas.width = 32;
    canvas.height = 32;
    document.body.appendChild(canvas);
    const ctx = canvas.getContext('2d');
    assert(ctx, 'Canvas2D context created');
    const path2d = new Path2D();
    path2d.rect(4, 4, 24, 24);
    const grad = ctx.createLinearGradient(0, 0, 32, 0);
    grad.addColorStop(0, '#ff2040');
    grad.addColorStop(1, '#2060ff');
    const imgData = ctx.createImageData(8, 8);
    for (let i = 0; i < imgData.data.length; i += 4) {
        imgData.data[i] = 17; imgData.data[i + 1] = 143; imgData.data[i + 2] = 221; imgData.data[i + 3] = 255;
    }
    const rootedTyped = new Int32Array(64);
    for (let i = 0; i < 64; i++) rootedTyped[i] = i * 13 - 7;

    // 3d. Real bro.* HostClass handles rooted across full moving GCs:
    //     bro.table (Table + COW TableSnapshot), bro.tensor (CPU GpuTensor), bro.image (gradient LUT), TextEncoder.
    const tbl = bro.table.create({ id: 'i32', hp: 'f32', name: 'string' });
    tbl.insert({ id: 7, hp: 99.5, name: 'rooted-hero' });
    tbl.insert({ id: 13, hp: 42.25, name: 'rooted-mage' });
    const tblSnap = tbl.snapshot();

    const tensor = bro.tensor.createTensor(2, 4, 'fp32', 'cpu');
    assert(tensor instanceof bro.tensor.GpuTensor, 'GpuTensor HostClass branded instance');
    const srcF32 = new Float32Array([1.5, -2.25, 3.75, 4.0, 5.5, -6.0, 7.25, 8.5]);
    tensor.upload(srcF32);

    const imgLut = bro.image.gradient([[0.0, 10, 20, 30], [1.0, 200, 210, 220]]);
    const encoder = new TextEncoder();

    // 3e. Rooted pending timer (+ arg object), pending rAF, pending microtask, & MutationObserver closures!
    let rootedTimerOk = false;
    let rootedRafOk = false;
    let rootedMtOk = false;
    let rootedMoHits = 0;
    const moToken = { label: 'mo-rooted-token', count: 0 };
    const mo = new MutationObserver(() => { moToken.count++; rootedMoHits++; });
    mo.observe(liveNodes[0], { attributes: true });

    const timerPayload = { k: 'timer-gc-survivor', arr: [11, 22, 33] };
    setTimeout((forwarded) => {
        assert(timerPayload.k === 'timer-gc-survivor' && timerPayload.arr[2] === 33 &&
               forwarded && forwarded.fromArg === 77,
               'timer closure + forwarded arg object survived full moving GCs intact');
        rootedTimerOk = true;
    }, 80, { fromArg: 77 });

    const rafPayload = { tag: 'raf-gc-survivor', v: 909 };
    requestAnimationFrame(() => {
        assert(rafPayload.tag === 'raf-gc-survivor' && rafPayload.v === 909,
               'pending rAF closure survived full moving GC intact');
        rootedRafOk = true;
    });

    const mtPayload = { tag: 'mt-gc-survivor', v: 505 };
    queueMicrotask(() => {
        assert(mtPayload.tag === 'mt-gc-survivor' && mtPayload.v === 505,
               'pending microtask closure survived full moving GC intact');
        rootedMtOk = true;
    });

    // Run full GC BEFORE advancing time so pending rAF + microtask + timer closures all cross a real full GC!
    fullGcAndSweep();

    // 3f. Interleave heavy allocation churn + 2,000 detached DOM/listener/timer churn + 4 full GC/sweep/trim cycles!
    for (let cycle = 0; cycle < 4; cycle++) {
        allocChurn(40);
        for (let j = 0; j < 500; j++) {
            const junk = document.createElement('div');
            junk.setAttribute('data-junk', 'j_' + cycle + '_' + j);
            junk.textContent = 'ephemeral_' + j;
            junk.addEventListener('click', () => j);
            const tid = setTimeout(() => { throw new Error('cancelled junk timer fired'); }, 200);
            clearTimeout(tid);
        }
        fullGcAndSweep();
        trimHeap();
        advanceTime(16);
    }

    // 3g. Verify EVERY rooted handle, DOM node, listener, Canvas2D, HostClass, and async closure survived intact!
    for (let i = 0; i < liveNodes.length; i++) {
        const el = liveNodes[i];
        assert(el.id === 'live-node-' + i && el.getAttribute('data-idx') === String(i) &&
               el.textContent === 'payload_' + i && el.classList.contains('cls-' + i),
               'rooted DOM element properties intact after 4 full GC + sweep + trim cycles');
        el.dispatchEvent(new Event('custom-gc-ping'));
        assert(listenerHits[i] === 1, 'rooted DOM event listener fired cleanly after full GCs');
    }

    rootDiv.appendChild(detachedSubtree);
    assert(detachedSubtree.firstChild === detachedChild && detachedChild.textContent === 'detached-survivor',
           'JS-rooted detached DOM subtree survived 4 full GC + domSweep cycles intact');

    ctx.fillStyle = grad;
    ctx.fill(path2d);
    const pxCenter = ctx.getImageData(16, 16, 1, 1).data;
    assert(pxCenter[3] === 255 && (pxCenter[0] > 40 || pxCenter[2] > 40),
           'Canvas2D + Path2D + Gradient intact after 4 full GCs: ' + Array.from(pxCenter));
    ctx.putImageData(imgData, 0, 0);
    const pxPut = ctx.getImageData(2, 2, 1, 1).data;
    assert(pxPut[0] === 17 && pxPut[1] === 143 && pxPut[2] === 221 && pxPut[3] === 255,
           'ImageData backing store intact after 4 full GCs');

    for (let i = 0; i < 64; i++) assert(rootedTyped[i] === i * 13 - 7, 'TypedArray values intact after 4 full GCs');

    // Verify bro.table, TableSnapshot, bro.tensor GpuTensor, bro.image gradient LUT, and TextEncoder handles.
    const rows = tbl.query().orderBy('id', 'asc').toArray();
    assert(rows.length === 2 && rows[0].id === 7 && rows[0].hp === 99.5 && rows[0].name === 'rooted-hero' &&
           rows[1].id === 13 && rows[1].name === 'rooted-mage',
           'bro.table HostClass handle survived 4 full GCs intact: ' + JSON.stringify(rows));
    assert(tblSnap && typeof tblSnap.rowCount === 'number' ? tblSnap.rowCount === 2 : Boolean(tblSnap),
           'bro.table snapshot survived 4 full GCs intact');

    assert(tensor instanceof bro.tensor.GpuTensor && !tensor.disposed && tensor.rows === 2 && tensor.cols === 4,
           'bro.tensor GpuTensor HostClass handle intact after 4 full GCs');
    const outF32 = tensor.download();
    for (let i = 0; i < srcF32.length; i++) {
        assert(outF32[i] === srcF32[i], 'GpuTensor element ' + i + ' preserved across 4 full GCs');
    }
    tensor.dispose();

    assert(imgLut && imgLut.length >= 256 && imgLut[0] === 10 && imgLut[1] === 20 && imgLut[2] === 30,
           'bro.image.gradient LUT intact after 4 full GCs');
    const encBytes = encoder.encode('gc-ok');
    assert(encBytes.length === 5 && encBytes[0] === 103 && encBytes[4] === 107,
           'TextEncoder HostClass survived 4 full GCs intact');

    liveNodes[0].setAttribute('data-after-gc', 'yes');
    advanceTime(32);
    assert(rootedMoHits >= 1 && moToken.count >= 1, 'MutationObserver survived 4 full GCs and delivered records');
    assert(rootedMtOk, 'pending microtask closure survived pre-frame full GC');
    assert(rootedRafOk, 'pending rAF closure survived pre-frame full GC');
    assert(rootedTimerOk, 'pending setTimeout (+ arg object) survived 4 full GCs and fired intact');

    mo.disconnect();
    rootDiv.remove();
    canvas.remove();
    fullGcAndSweep();
    advanceTime(16);
}

checkEventLoopAndMicrotaskOrdering();
checkMultiCompartmentSchedulingFairness();
checkGcStressAndHostRooting();
console.log('[event-loop-gc-oracle] verified hostFrame ordering, rAF/timer/observer/error contracts, multi-<appview> isolation & full moving-GC HostClass rooting');
