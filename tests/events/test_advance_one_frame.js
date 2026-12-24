// advanceTime(1000 / 60), one frame of a 60 Hz loop, is one step: split as
// 16 + 0.67 ms it called the page's frame callbacks, and drew its scenes, twice.
let frames = 0, last = 0;
const tick = (t) => { frames++; last = t; requestAnimationFrame(tick); };
requestAnimationFrame(tick);
advanceTime(16);
const count = (ms) => { const was = frames, from = last; advanceTime(ms); return { frames: frames - was, ms: last - from }; };

for (let i = 0; i < 30; i++) {
    const c = count(1000 / 60);
    assert(c.frames === 1 && Math.abs(c.ms - 1000 / 60) < 1e-6, 'a 60 Hz frame is one step: ' + JSON.stringify(c));
}
assert(count(16).frames === 1, '16 ms is one step');
assert(count(100).frames === 7, '100 ms goes in steps of 16 and the rest');
const c = count(33);
assert(c.frames === 2 && Math.abs(c.ms - 33) < 1e-6, '33 ms is 16 and 17: ' + JSON.stringify(c));
console.log('PASS test_advance_one_frame');
