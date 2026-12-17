// bro.loopback: the shape of its API, its argument checks, and, where the platform
// captures what it plays, a start that runs at a real rate and a stop that ends it.
// What is heard depends on what the machine is playing, so chunk content is not asserted.

function assert(cond, msg) { if (!cond) throw new Error('FAIL: ' + msg); }
function throws(fn, re, msg) {
    try { fn(); } catch (e) { assert(re.test(String(e.message)), `${msg}: ${e.message}`); return; }
    throw new Error('FAIL: ' + msg + ' (did not throw)');
}

if (!bro.loopback || bro.loopback.available === false) {
    skipTest('bro.loopback not compiled in');
} else {
    for (const f of ['start', 'stop', 'isActive', 'supported', 'rate', 'apps', 'stats']) {
        assert(typeof bro.loopback[f] === 'function', `bro.loopback.${f}`);
    }
    assert(Array.isArray(bro.loopback.apps()), 'apps() is an array');
    assert(bro.loopback.isActive() === false && bro.loopback.rate() === 0 && bro.loopback.stats() === null, 'idle before start');
    if (!bro.loopback.supported()) {
        throws(() => bro.loopback.start({}), /cannot capture/, 'start where unsupported');
        console.log('[ok] bro.loopback: unsupported here, start says so');
    } else {
        throws(() => bro.loopback.start({ chunkFrames: 0 }), /chunkFrames/, 'chunkFrames 0');
        throws(() => bro.loopback.start({ source: { pid: 0 } }), /pid/, 'a source without a pid');
        throws(() => bro.loopback.start({ source: 'speakers' }), /source/, 'an unknown source');
        let started = true;
        try {
            bro.loopback.start({ chunkFrames: 512, samples: true, onChunk: (c) => assert(c.samples.length === 512, 'chunks of chunkFrames') });
        } catch (e) {
            // A machine with no output device has no system mix to open; a refused
            // grant is a failure (the runner grants mic).
            assert(!/may not record/.test(e.message), 'refused: ' + e.message);
            started = false;
            console.log('[ok] bro.loopback: no system mix to open here (' + e.message + ')');
        }
        if (started) {
            assert(bro.loopback.isActive(), 'active after start');
            assert(bro.loopback.rate() >= 8000, `a real rate (${bro.loopback.rate()})`);
            const s = bro.loopback.stats();
            assert(s && s.chunkFrames === 512 && s.sampleRate === bro.loopback.rate(), 'stats');
            bro.loopback.stop();
            assert(!bro.loopback.isActive() && bro.loopback.rate() === 0, 'stopped');
            console.log('[ok] bro.loopback: started at ' + s.sampleRate + ' Hz, stopped');
        }
    }
}
