// A watched source change while a script file drives runFrames does not pull
// the page out from under the script: the script, which imports one of the
// app's modules and holds the page's own hooks, keeps calling into both after
// the change and sees the live page, and the reload the change asked for
// lands once the script returns (the driver owns reloads). Reloaded
// mid-frame, the script was left holding a torn-down page (its box measured
// 0) and, in a larger app, running freed module code.
//
// An inner bro-headless boots a generated app and runs the generated script.

const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const root = path.join(os.tmpdir(), 'bro-reload-under-script-' + process.pid);
const app = path.join(root, 'app');
fs.rmSync(root, { recursive: true, force: true });
fs.mkdirSync(app, { recursive: true });

// The module lives in the project's /lib, as a workshop app's kit does.
fs.mkdirSync(path.join(root, 'lib'), { recursive: true });
fs.writeFileSync(path.join(app, 'bro.json'), JSON.stringify({ title: 'rs', lib: '../lib' }));
const util = path.join(root, 'lib', 'util.js');
fs.writeFileSync(util, 'export function bump(n) { return n + 1; }\n');
fs.writeFileSync(path.join(app, 'main.js'),
    'import { bump } from "/lib/util.js";\nconsole.log("BOOT " + bump(0));\n' +
    // Test hooks into the page's own module, as an app exposes them.
    'const box = document.createElement("div");\nbox.style.width = "40px";\ndocument.body.append(box);\n' +
    'globalThis.hook = { bump: (n) => bump(n), width: () => box.getBoundingClientRect().width };\n');
fs.writeFileSync(path.join(app, 'index.html'),
    '<!DOCTYPE html><html><head><title>rs</title></head><body><script type="module" src="main.js"></script></body></html>');
const script = path.join(root, 'drive.js');
fs.writeFileSync(script, [
    'import { bump } from "/lib/util.js";',
    'runFrames(10);',
    // The watcher hears the change: the page gets `sourcechange`, the reload it
    // asks for waits for the script.
    'let changed = false;',
    'window.addEventListener("sourcechange", () => { changed = true; });',
    'require("fs").writeFileSync(' + JSON.stringify(util) + ', "export function bump(n) { return n + 2; }\\n");',
    'assert(waitUntil(() => changed, { step: () => runFrames(1) }), "the watcher heard the change");',
    'runFrames(10);',
    'const hook = globalThis.hook;',
    'let n = 0, w = 0;',
    'for (let i = 0; i < 1000; i++) { n = bump(n); n = hook.bump(n) - 1; w = hook.width(); }',
    'runFrames(5);',
    'console.log("ALIVE " + n + " " + w);',
].join('\n'));

const env = Object.assign({}, process.env, { BRO_WATCH: '1' });
const run = cp.spawnSync(process.execPath, [app, script], { encoding: 'utf8', env });
const out = String(run.stdout) + String(run.stderr);
fs.rmSync(root, { recursive: true, force: true });

assert(run.status === 0, 'inner run exited cleanly: ' + run.status + '\n' + out.slice(-1500));
assert(/ALIVE 1000 40\b/.test(out), 'the script kept running its imported module after the change:\n' + out.slice(-1500));
const boots = (out.match(/BOOT \d/g) || []);
assert(boots.length === 2 && boots[1] === 'BOOT 2',
       'the change reloaded the page once the script returned, with the new module: ' + JSON.stringify(boots));

console.log('reload under script OK');
