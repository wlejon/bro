// bro.window.captureWindows() and captureScreen({ window }): other apps' top-level windows,
// and one window's own picture whatever covers it (Windows: PrintWindow). It captures a
// window only where BRO_TEST_CAPTURE_TITLE names one; else, or with no backend (macOS,
// Wayland), the capture is checked as refused.

assert(typeof bro.window.captureWindows === 'function', 'bro.window.captureWindows exists');

const list = bro.window.captureWindows();
assert(Array.isArray(list), 'captureWindows() is an array');
for (const w of list) {
    for (const k of ['id', 'pid', 'x', 'y', 'width', 'height'])
        assert(typeof w[k] === 'number', 'window.' + k + ' is a number: ' + JSON.stringify(w));
    assert(typeof w.title === 'string' && w.title.length > 0, 'a listed window has a title: ' + JSON.stringify(w));
    assert(typeof w.app === 'string' && typeof w.minimized === 'boolean', 'window app/minimized: ' + JSON.stringify(w));
}

let done = false;
let failure = null;

(async () => {
    let bad = null;
    try { await bro.window.captureScreen({ window: 'notepad' }); } catch (e) { bad = e; }
    assert(bad && bad.code === 'EINVAL', 'a window that is not an id is EINVAL: ' + (bad && bad.message));

    // Only a window named for it: PrintWindow makes a program draw, and whatever
    // else is open on the machine is someone's work.
    const named = process.env.BRO_TEST_CAPTURE_TITLE;
    const target = named && list.find((w) => w.title === named && !w.minimized);
    if (!target) {
        bad = null;
        try { await bro.window.captureScreen({ window: 1 }); } catch (e) { bad = e; }
        assert(bad && ['EIO', 'ENOTSUP'].includes(bad.code), 'no such window is refused: ' + (bad && bad.code));
        skipTest('test_capture_windows: no window to capture (' + list.length + ' listed)');
        return;
    }
    const r = await bro.window.captureScreen({ window: target.id });
    assert(r.window === target.id && r.display === -1 && r.backend === 'printwindow', 'a window capture says so: ' + JSON.stringify({ window: r.window, backend: r.backend }));
    assert(Math.abs(r.width - target.width) <= 2 && Math.abs(r.height - target.height) <= 2,
           'it is the window\'s visible frame: ' + r.width + 'x' + r.height + ' vs ' + target.width + 'x' + target.height);
    assert(r.pixels instanceof Uint8Array && r.pixels.length === r.width * r.height * 4, 'RGBA pixels of the size');
    let alpha = true;
    for (let i = 3; i < r.pixels.length; i += 4 * 97) if (r.pixels[i] !== 255) { alpha = false; break; }
    assert(alpha, 'the pixels are opaque');
    const none = await bro.window.captureScreen({ window: target.id, pixels: false });
    assert(none.pixels === undefined, 'pixels:false leaves them out');
    console.log('test_capture_windows: ' + list.length + ' window(s); ' + target.app + ' at ' + r.width + 'x' + r.height);
})().then(() => { done = true; }, (e) => { failure = e; done = true; });

// A window capture is taken on a thread and settles in a later frame.
assert(waitUntil(() => done, 20000), 'the captures settled');
if (failure) throw failure;

// The `screen` capability covers the list too: titles say what someone is doing.
{
    const cp = require('child_process');
    const fs = require('fs');
    const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
    const probe = 'try { bro.window.captureWindows(); console.log("LIST:ok"); } catch (e) { console.log("LIST:" + e.code); }';
    const r = cp.spawnSync(headless, ['--no-splash', bro.app.dir, '-e', probe], { encoding: 'utf8', timeout: 120000 });
    const out = (r.stdout || '') + (r.stderr || '');
    assert(/LIST:EACCES/.test(out), 'captureWindows without `screen` is refused with EACCES: ' + out.slice(-400));
}
console.log('test_capture_windows OK');
