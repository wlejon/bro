// A module that waits at its top-level `await` holds up what imports it and
// nothing else, and whatever imports a module meanwhile gets the one instance
// of it: another script of the page, an import() of it, a worker's.
const fs = require('fs');
const os = require('os');
const path = require('path');
const cp = require('child_process');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary');
const root = fs.mkdtempSync(path.join(os.tmpdir(), 'bro_module_waits_'));

try {
    const appDir = path.join(root, 'app');
    fs.mkdirSync(appDir);
    const write = (name, text) => fs.writeFileSync(path.join(appDir, name), text);
    write('log.js', 'export const log = globalThis.log ??= [];');
    write('waits.js', `import { log } from './log.js'; log.push('waits');
await new Promise((open) => { globalThis.open = open; }); log.push('waited');`);
    write('shared.js', `import { log } from './log.js'; log.push('shared'); export const token = {};`);
    write('first.js', `import './waits.js'; import { token } from './shared.js'; import { log } from './log.js';
log.push('first'); globalThis.firstToken = token; export const isFirst = true;`);
    write('second.js', `import { token } from './shared.js'; import { log } from './log.js';
log.push('second'); globalThis.secondToken = token;`);
    write('fails.js', `await new Promise((open) => { globalThis.fail = open; }); throw new Error('meant');`);
    write('slow.js', `await new Promise((open) => { globalThis.slow = open; }); export const done = 'slow is done';`);
    write('index.html', '<!doctype html><script type="module" src="first.js"></script><script type="module" src="second.js"></script>' +
        `<script type="module">
const { log } = await import('./log.js');
const at = (name) => './' + name + '.js';
const [first, again] = [import(at('first')), import(at('shared'))];
const [fails, slow] = [import(at('fails')), import(at('slow'))];
again.then((ns) => { globalThis.importedToken = ns.token; });
first.then((ns) => { log.push('imported first ' + ns.isFirst); });
fails.catch((e) => { log.push(e.message); globalThis.slow(); });
slow.then((ns) => { log.push(ns.done); globalThis.finished = true; });
setTimeout(() => { log.push('opens'); globalThis.open(); globalThis.fail(); }, 30);
</script>`);
    write('worker.js', `const at = (name) => './' + name + '.js';
Promise.all([import(at('first')), import(at('second'))]).then(() => postMessage([log.join(), firstToken === secondToken]));
setTimeout(() => globalThis.open(), 30);`);
    const probe = path.join(root, 'probe.js');
    fs.writeFileSync(probe, `
assert(waitUntil(() => globalThis.finished), 'all of it is evaluated: ' + log.join());
const times = (what) => log.filter((entry) => entry === what).length;
for (const what of ['waits', 'waited', 'shared', 'first', 'second']) assert(times(what) === 1, what + ' once: ' + log.join());
const before = (a, b) => assert(log.indexOf(a) < log.indexOf(b), a + ' before ' + b + ': ' + log.join());
before('shared', 'opens');
before('second', 'opens');
before('waited', 'first');
before('first', 'imported first true');
before('meant', 'slow is done');
assert(firstToken === secondToken && firstToken === importedToken, 'one instance of shared.js');
let told;
const worker = new Worker('worker.js');
worker.onmessage = (e) => { told = e.data; };
assert(waitUntil(() => told), 'the worker tells');
assert(told.join('; ') === 'waits,shared,second,waited,first; true', told.join('; '));
worker.terminate();
console.log('MODULES WAITED');
`);
    const run = cp.spawnSync(headless, ['--no-gpu', appDir, probe], { encoding: 'utf8', timeout: 60000 });
    const out = String(run.stdout) + String(run.stderr);
    assert(run.status === 0 && out.includes('MODULES WAITED'), out.slice(-3000));
} finally {
    fs.rmSync(root, { recursive: true, force: true });
}
