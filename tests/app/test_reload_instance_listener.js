// A reload ends the page's bro.app `instance` listeners with it: a launch
// handed over after the reload reaches the new page only. The listeners were
// process-wide and outlived the page, so a second launch after a hot reload (a
// source change, or F5) called the old realm's function and the window died
// with a SIGSEGV in deliverInstanceEvent (ffmpeg-bro, 2026-12-07).
//
// An inner bro-headless boots a generated app that listens for `instance`
// (addEventListener and oninstance both) and logs each with its boot number.
// One launch before the reload reaches the first page; the one after reaches
// the second page only, and the process exits cleanly.

const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const root = path.join(os.tmpdir(), 'bro-reload-instance-' + process.pid);
const app = path.join(root, 'app');
fs.rmSync(root, { recursive: true, force: true });
fs.mkdirSync(app, { recursive: true });
fs.writeFileSync(path.join(app, 'index.html'),
    '<!DOCTYPE html><html><body><script type="module" src="main.js"></script></body></html>');
fs.writeFileSync(path.join(app, 'main.js'),
    'const boot = Number(process.env.RI_BOOT || 0) + 1;\n' +
    'process.env.RI_BOOT = String(boot);\n' +
    'bro.app.addEventListener("instance", (e) => {\n' +
    '  process.env.RI_SEEN = e.argv.join(",");\n' +
    '  console.log("LISTENER boot=" + boot + " argv=" + e.argv.join(","));\n' +
    '});\n' +
    'bro.app.oninstance = (e) => console.log("HANDLER boot=" + boot + " argv=" + e.argv.join(","));\n');

const steps = [
    'runFrames(5, { stepMs: 16 })',
    'bro.app._simulateInstance(["before.mp4"], "/tmp")',
    'for (let i = 0; i < 20 && process.env.RI_SEEN !== "before.mp4"; i++) runFrames(1, { stepMs: 16 })',
    'location.reload()',
    'for (let i = 0; i < 50 && process.env.RI_BOOT !== "2"; i++) runFrames(5, { stepMs: 16 })',
    'bro.app._simulateInstance(["after.mp4"], "/tmp")',
    'for (let i = 0; i < 20 && process.env.RI_SEEN !== "after.mp4"; i++) runFrames(1, { stepMs: 16 })',
    'console.log("END boot=" + process.env.RI_BOOT)',
].join(';\n');

const env = Object.assign({}, process.env);
delete env.RI_BOOT; delete env.RI_SEEN;
const run = cp.spawnSync(process.execPath, [app, '-e', steps], { encoding: 'utf8', env });
const out = String(run.stdout) + String(run.stderr);
fs.rmSync(root, { recursive: true, force: true });

assert(run.status === 0, 'inner run exited cleanly: ' + run.status + '\n' + out.slice(-2000));
assert(/LISTENER boot=1 argv=before\.mp4/.test(out) && /HANDLER boot=1 argv=before\.mp4/.test(out),
       'the first page heard the launch before the reload:\n' + out.slice(-1500));
assert(/END boot=2/.test(out), 'the page reloaded:\n' + out.slice(-1500));
assert(/LISTENER boot=2 argv=after\.mp4/.test(out) && /HANDLER boot=2 argv=after\.mp4/.test(out),
       'the new page heard the launch after it:\n' + out.slice(-1500));
assert(!/boot=1 argv=after/.test(out), 'the old page\'s listeners never ran after the reload:\n' + out.slice(-1500));
assert(!/Hard runtime error/.test(out), 'no runtime error:\n' + out.slice(-1500));
console.log('PASS test_reload_instance_listener');
