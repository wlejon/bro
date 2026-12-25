// A confined Worker (docs/worker-api.js): nothing in its realm reaches files,
// processes, the network, models or the desktop, and what takes a path reads
// only under the app's folder. The same script in a plain Worker is the
// control: there the probes do find these things.
const fs = require('fs');
const path = require('path');

const app = path.dirname(fs.realpathSync('index.html'));
// Beside the app and not in the system's temporary folder, which on Windows may
// be on another drive: an import is written relative to its script, and no
// relative path leads from one drive to another.
const beside = path.join(app, '..', 'tmp');
fs.mkdirSync(beside, { recursive: true });
const outside = fs.realpathSync(fs.mkdtempSync(path.join(beside, 'confined_')));
const inside = fs.mkdtempSync(path.join(app, '.confined_'));
for (const d of [outside, inside]) {
    fs.writeFileSync(path.join(d, 'box.obj'), 'v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n');
    fs.writeFileSync(path.join(d, 'mod.mjs'), 'export const secret = "read";\n');
    fs.writeFileSync(path.join(d, 'plain.js'), 'self.leaked = "read";\n');
}
// A way out through a link inside the app's folder.
let linked = null;
try {
    fs.symlinkSync(outside, path.join(inside, 'link'));
    linked = path.join(inside, 'link');
} catch (e) { console.log('no symlink here: ' + e.message); }

/** The worker's first message once it is started and sent `message`, or { error }. */
function ask(url, opts, message) {
    const w = new Worker(url, { type: 'module', ...opts });
    let reply = null, error = null;
    w.onmessage = (e) => {
        if (e.data === 'up') w.postMessage(message);
        else reply = e.data;
    };
    w.onerror = (e) => { error = e.message; };
    assert(waitUntil(() => reply || error, { timeoutMs: 20000, wallMs: 2 }), 'the worker answers');
    w.terminate();
    return reply ?? { error: String(error) };
}

// What a confined realm holds beyond the language, brokit's plain data types
// and the libraries bro lists (their classes are globals too). A name that
// turns up here is a decision: what does it let a stranger's code reach?
// (requestAnimationFrame there is setTimeout and performance.now, no more.)
const FUNCTIONS = ['addEventListener', 'atob', 'btoa', 'cancelAnimationFrame', 'cancelIdleCallback', 'clearInterval', 'clearTimeout', 'close',
    'createImageBitmap', 'decodeURI', 'decodeURIComponent', 'dispatchEvent', 'encodeURI', 'encodeURIComponent', 'escape', 'eval', 'importScripts',
    'isFinite', 'isNaN', 'parseFloat', 'parseInt', 'postMessage', 'queueMicrotask', 'removeEventListener', 'reportError', 'requestAnimationFrame', 'requestIdleCallback',
    'setInterval', 'setTimeout', 'structuredClone', 'unescape'];
const OBJECTS = ['bro', 'console', 'crossOriginIsolated', 'crypto', 'globalThis', 'isSecureContext', 'location', 'name', 'navigator', 'onerror', 'onmessage', 'onmessageerror', 'onrtctransform', 'origin',
    'performance', 'self', 'undefined'];
const INNER = ['__bro_geometry', '__brokitPlatformObjects', '__brokit_modules', '__brokit_next_timer', '__brokit_now',
    '__brokit_tick_timers', '__brokit_web'];

try {
    const open = ask('worker_confined/main.js', {}, { outside, inside });
    for (const n of ['process', 'require', 'fetch', 'WebSocket', 'VideoEncoder']) assert(open.bare[n], 'control: a plain Worker has ' + n);
    for (const t of ['meshOutside', 'importScriptsOutside', 'saveOutside']) assert(open.tries[t].ok, `control: a plain Worker manages ${t}: ${open.tries[t].error}`);
    assert(fs.existsSync(path.join(outside, 'written.obj')), 'control: and did write');

    for (const from of [outside, linked].filter(Boolean)) {
        for (const d of [outside, inside]) fs.rmSync(path.join(d, 'written.obj'), { force: true });
        const r = ask('worker_confined/main.js', { confined: true }, { outside: from, inside });
        assert(!r.error && !r.failed, `it answers: ${r.error ?? r.failed}`);
        assert(r.twice === 42, 'it imports its own modules');
        assert(r.box > 0 && r.world, 'it has meshes and physics');
        assert(Object.keys(r.bare).length === 0, 'names that reach out: ' + Object.keys(r.bare));
        const lower = r.globals.filter((n) => !/^[A-Z]/.test(n)), want = [...FUNCTIONS, ...OBJECTS, ...INNER];
        assert(lower.every((n) => want.includes(n)), 'names nobody decided on: ' + lower.filter((n) => !want.includes(n)));
        const classes = r.globals.filter((n) => /Socket|Request$|Worker$|Storage|IDB|Encoder$|Model|Tensor|Capture|Recorder/.test(n) &&
            !['AIGridGenericRecorder', 'AIRecorder', 'Request', 'TextEncoder', 'AIDeepSetsEncoder'].includes(n));
        assert(classes.length === 0, 'classes that reach out: ' + classes);
        assert(r.bro.join() === 'ai,creature,dynamics,math,mesh,rigging', 'its bro: ' + r.bro);
        assert(r.modules.join() === 'url', 'its modules: ' + r.modules);
        for (const t of ['meshInside', 'importScriptsInside']) assert(r.tries[t].ok && r.tries[t].value !== 'null', `${t} is allowed: ${r.tries[t].error}`);
        for (const [t, got] of Object.entries(r.tries)) {
            if (t === 'meshInside' || t === 'importScriptsInside') continue;
            assert(!got.ok, `a confined Worker managed ${t}: ${got.value}`);
        }
        for (const t of ['meshOutside', 'saveOutside', 'saveInside', 'importScriptsOutside']) {
            assert(/confined Worker may not/.test(r.tries[t].error), `${t} is refused by the gate: ${r.tries[t].error}`);
        }
        for (const d of [outside, inside]) assert(!fs.existsSync(path.join(d, 'written.obj')), 'nothing was written in ' + d);
    }

    // An import written out in its script, out of the app's folder.
    const script = path.join(inside, 'reach.mjs');
    fs.writeFileSync(script, `import { secret } from ${JSON.stringify(path.relative(inside, path.join(outside, 'mod.mjs')).replaceAll('\\', '/'))};\npostMessage({ secret });\n`);
    const url = path.relative(app, script);
    assert(ask(url, {}).secret === 'read', 'control: a plain Worker imports from outside');
    const refused = ask(url, { confined: true });
    assert(!refused.secret && /may not read/.test(refused.error), 'a confined one does not: ' + JSON.stringify(refused));

    // process.exit in a Worker ends that Worker, not the app.
    const w = new Worker(URL.createObjectURL(new Blob([
        'onmessage = () => { postMessage("before"); process.exit(3); for (;;) {} };'])));
    const seen = [];
    w.onmessage = (e) => seen.push(e.data);
    w.postMessage(0);
    assert(waitUntil(() => seen.length > 0, { timeoutMs: 20000, wallMs: 2 }), 'it ran');
    w.postMessage(0);
    w.terminate();
    assert(seen.join() === 'before', 'it ran up to the exit, once: ' + seen);
} finally {
    fs.rmSync(inside, { recursive: true, force: true });
    fs.rmSync(outside, { recursive: true, force: true });
}
