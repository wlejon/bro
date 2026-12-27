// performance.now() goes on within a frame when time is real: a script that
// works for some milliseconds and then gives way (React's scheduler, a map
// made in steps) would else never give way, and do all of it in one frame.
// It agrees with rAF timestamps, never goes back, and stands while paused.

const busy = (ms) => { const from = Date.now(); while (Date.now() - from < ms); };
const frame = () => new Promise(requestAnimationFrame);
const took = (ms) => { const from = performance.now(); busy(ms); return performance.now() - from; };
const near = (got, want, what) => assert(got >= want - 2 && got < want + 200, `${what}: ${got.toFixed(1)} ms for ${want}`);

near(took(60), 60, 'before the first frame');
const top = performance.now();
let last = top, back = 0, ahead = 0;
const read = () => { const t = performance.now(); if (t < last) back++; last = t; return t; };

async function run() {
    let at = await frame();
    assert(at >= top - 1, `the first frame (${at}) is not before what the page's script read (${top})`);
    near(took(60), 60, 'in a frame');
    await frame();
    for (let i = 0; i < 60; i++) {
        at = await frame();
        if (at > read()) ahead++;
        busy(i % 5 * 4);
        read();
    }
    assert(back === 0, `it went back ${back} times`);
    assert(ahead === 0, `a frame's timestamp was ahead of it ${ahead} times`);

    // Work in steps: a frame is drawn between them.
    let frames = 0, going = true;
    const count = () => { if (going) { frames++; requestAnimationFrame(count); } };
    requestAnimationFrame(count);
    let since = performance.now();
    for (let i = 0; i < 100; i++) { busy(3); if (performance.now() - since > 20) { await frame(); since = performance.now(); } }
    going = false;
    assert(frames >= 8, `300 ms of work in steps of 20 gave way ${frames} times`);

    // A timer set late in a long frame does not come at once.
    busy(150);
    const set = performance.now();
    await new Promise((done) => setTimeout(done, 100));
    near(performance.now() - set, 100, 'a timer set at the end of a long frame');

    await frame();
    bro.time.paused = true;
    const held = performance.now();
    busy(80);
    assert(performance.now() === held, 'paused, it stands still');
    bro.time.paused = false;
    const gone = performance.now() - held;
    assert(gone < 40, `the pause is not counted (${gone.toFixed(1)} ms)`);
    near(took(40), 40, 'after the pause');
}
const watchdog = setTimeout(() => {
    assert(false, 'windowed page clock test timed out');
    window.close();
}, 30000);
run().catch((e) => assert(false, 'uncaught: ' + e)).finally(() => {
    clearTimeout(watchdog);
    window.close();
});
