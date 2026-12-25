// BaseAudioContext is an EventTarget: addEventListener / removeEventListener /
// dispatchEvent and `onstatechange`, with 'statechange' fired on the tick after
// suspend(), resume() or close() changes `state` (Web Audio 1.0, as Chromium
// has it). Tone.js's Context subscribes to it while it is built, so a missing
// addEventListener stopped Tone.js at load.

const ctx = new AudioContext();
assert(typeof ctx.addEventListener === 'function', 'AudioContext.addEventListener exists');
assert(typeof ctx.removeEventListener === 'function', 'removeEventListener exists');
assert(typeof ctx.dispatchEvent === 'function', 'dispatchEvent exists');
assert(ctx.onstatechange === null, 'onstatechange starts null');

const seen = [];
const listener = (e) => seen.push('listener:' + e.type + ':' + ctx.state);
ctx.addEventListener('statechange', listener);
ctx.onstatechange = (e) => seen.push('handler:' + e.type);

assert(ctx.state === 'suspended', 'a new context is not running yet');
advanceTime(60);
assert(ctx.state === 'running' && seen.join() === 'handler:statechange,listener:statechange:running',
       'it is on the next tick, and says so, got ' + seen.join());
seen.length = 0;

ctx.suspend();
assert(ctx.state === 'running' && seen.length === 0, 'suspend() is done on the tick, not inside the call');
advanceTime(60);
assert(ctx.state === 'suspended', 'suspend() suspends');
assert(seen.join() === 'handler:statechange,listener:statechange:suspended',
       'statechange fires on the tick, got ' + seen.join());

seen.length = 0;
ctx.suspend();
advanceTime(60);
assert(seen.length === 0, 'suspend() of a suspended context changes nothing and fires nothing');

ctx.removeEventListener('statechange', listener);
ctx.resume();
advanceTime(60);
assert(ctx.state === 'running' && seen.join() === 'handler:statechange',
       'a removed listener is not called, got ' + seen.join());

seen.length = 0;
let once = 0;
ctx.addEventListener('ping', () => once++, { once: true });
assert(ctx.dispatchEvent(new Event('ping')) === true, 'dispatchEvent answers true for an uncancelled event');
ctx.dispatchEvent(new Event('ping'));
assert(once === 1, 'a once listener runs once, got ' + once);

ctx.close();
advanceTime(60);
assert(ctx.state === 'closed' && seen.join() === 'handler:statechange', 'close() fires statechange, got ' + seen.join());

// Each context stops and goes on by itself.
{
    const a = new AudioContext(), b = new AudioContext();
    let order = '';
    a.suspend().then(() => { order += 'suspended:' + a.state + ' '; });
    a.resume().then(() => { order += 'resumed:' + a.state + ' '; });
    a.suspend();
    const at = a.currentTime, from = b.currentTime;
    advanceTime(200);
    assert(a.state === 'suspended' && a.currentTime === at, 'the suspended one stands still');
    assert(b.state === 'running' && b.currentTime > from + 0.1, 'the other one runs on, by ' + (b.currentTime - from));
    assert(order.split(' ').length === 3, 'each promise settles, got ' + order);
    a.resume();
    advanceTime(200);
    assert(a.currentTime > at + 0.1 && a.currentTime < b.currentTime - 0.1, 'and goes on from where it stood');
    a.close();
    b.close();
}

console.log('test_context_statechange: OK');
