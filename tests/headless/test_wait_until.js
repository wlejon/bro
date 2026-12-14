// waitUntil (docs/headless.md, Waiting in scripts): frames until a condition
// holds, returning its value; false at the wall-time limit; a step of the
// caller's own; and a predicate's throw passes through.

let n = 0;
assert(waitUntil(() => ++n >= 5 && 'done') === 'done' && n === 5, 'returns the truthy value, at the frame it came: ' + n);

// The clock moves a step a frame.
let fired = false;
setTimeout(() => { fired = true; }, 100);
assert(waitUntil(() => fired), 'a timer fires while it waits');

const t0 = Date.now();
assert(waitUntil(() => false, 200) === false, 'false at the limit');
const took = Date.now() - t0;
assert(took >= 200 && took < 2000, 'the limit is wall time: ' + took + ' ms');

let k = 0;
waitUntil(() => k >= 3, { step: () => { k++; } });
assert(k === 3, 'a step of its own is the frame: ' + k);

let threw = null;
try { waitUntil(() => { throw new Error('from pred'); }); } catch (e) { threw = e.message; }
assert(threw === 'from pred', 'the predicate\'s throw passes through: ' + threw);

let bad = false;
try { waitUntil(5); } catch (e) { bad = e instanceof TypeError; }
assert(bad, 'no function is a TypeError');

console.log('PASS test_wait_until');
