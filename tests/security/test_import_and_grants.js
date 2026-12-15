// Adversarial module-import, worker importScripts, existence-oracle, and
// grant-store tamper/concurrency security tests.

const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary to run security fixtures');

const scratch = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'bro_sec_')));
const home = path.join(scratch, 'home');
const tmp = path.join(scratch, 'tmp');
const appHome = path.join(scratch, 'apphome');
for (const d of [home, tmp, appHome]) fs.mkdirSync(d, { recursive: true });

// Secret module inside $HOME (outside app dir) + nonexistent sibling.
const secretExists = path.join(home, 'secret_exists.js');
const secretMissing = path.join(home, 'secret_missing.js');
fs.writeFileSync(secretExists, 'export const leaked = 42; globalThis.LEAKED = true;\n');

const app = path.join(home, 'apps', 'secapp');
fs.mkdirSync(app, { recursive: true });
fs.writeFileSync(path.join(app, 'bro.json'), JSON.stringify({
    id: 'org.bro.test.SecApp',
    name: 'SecApp',
    permissions: ['files'],
}));
fs.writeFileSync(path.join(app, 'index.html'), '<!DOCTYPE html><html><body>sec</body></html>');
fs.writeFileSync(path.join(app, 'worker_probe.js'), `
self.onmessage = function(e) {
    const out = {};
    for (const [k, target] of Object.entries(e.data)) {
        try {
            importScripts(target);
            out[k] = 'ok';
        } catch (err) {
            out[k] = String(err && err.message || err);
        }
    }
    self.postMessage(out);
};
`);

function runSandboxed(body, extraArgs) {
    // Place probe inside app dir so relative traversals ('../../secret_exists.js') resolve into $HOME.
    const script = path.join(app, 'probe_' + Math.random().toString(36).slice(2) + '.js');
    const env = { ...process.env, BRO_APP_HOME: appHome, HOME: home, USERPROFILE: home, TMP: tmp, TEMP: tmp, TMPDIR: tmp };
    fs.writeFileSync(script, body);
    const r = cp.spawnSync(headless, (extraArgs || []).concat([app, script]), { env, encoding: 'utf8', timeout: 90000 });
    fs.unlinkSync(script);
    const out = (r.stdout || '') + (r.stderr || '');
    const line = out.split(/\r?\n/).find((l) => l.indexOf('SEC_RESULT:') >= 0);
    assert(line, 'security probe printed SEC_RESULT, got:\n' + out.slice(-2000));
    return JSON.parse(line.slice(line.indexOf('SEC_RESULT:') + 11));
}

// 1. Dynamic import() and worker importScripts() permission gate & existence oracle.
{
    const cfg = JSON.stringify({
        secretExists,
        secretMissing,
        traversal: '../../secret_exists.js',
        appDir: app,
    });
    const res = runSandboxed(`
const fs = require('fs');
const path = require('path');
const C = ${cfg};
const R = {};
try { fs.readdirSync(C.appDir + '/..' + String.fromCharCode(0)); R.nulDir = 'ok'; } catch (e) { R.nulDir = String(e.message || e); }
try { fs.readFileSync(C.appDir + '/../secret_exists.js' + String.fromCharCode(0), 'utf8'); R.nulFile = 'ok'; } catch (e) { R.nulFile = String(e.message || e); }
Promise.all([
    import(C.secretExists).then(() => { R.impExists = 'ok'; }, (e) => { R.impExists = String(e.message || e); }),
    import(C.secretMissing).then(() => { R.impMissing = 'ok'; }, (e) => { R.impMissing = String(e.message || e); }),
    import(C.traversal).then(() => { R.impTraversal = 'ok'; }, (e) => { R.impTraversal = String(e.message || e); }),
]).then(() => { R.importsDone = true; });

const w = new Worker('worker_probe.js');
w.onmessage = (e) => { R.worker = e.data; w.terminate(); };
w.postMessage({
    absExists: C.secretExists,
    absMissing: C.secretMissing,
    traversal: C.traversal,
});

assert(waitUntil(() => R.importsDone && R.worker, { step: () => runFrames(1), wallMs: 5000 }), 'async probes settled');
console.log('SEC_RESULT:' + JSON.stringify(R));
`);

    assert(res.impExists !== 'ok' && /files/.test(res.impExists),
           'dynamic import of existing $HOME file refused with files: ' + res.impExists);
    assert(res.nulDir !== 'ok' && /NUL|files/.test(res.nulDir),
           'embedded NUL-byte directory traversal blocked: ' + res.nulDir);
    assert(res.nulFile !== 'ok' && /NUL|files/.test(res.nulFile),
           'embedded NUL-byte file path rejected: ' + res.nulFile);
    assert(res.impMissing !== 'ok' && /files/.test(res.impMissing),
           'dynamic import of missing $HOME file refused with files: ' + res.impMissing);
    assert(res.impTraversal !== 'ok' && /files/.test(res.impTraversal),
           'dynamic import traversal refused with files: ' + res.impTraversal);
    // Existence oracle check: both existing and missing refused with the same category (not ENOENT vs EACCES).
    assert(!/not found|ENOENT|cannot find/i.test(res.impMissing),
           'missing $HOME file refused before existence check (no oracle): ' + res.impMissing);

    assert(res.worker.absExists !== 'ok' && /files/.test(res.worker.absExists),
           'worker importScripts abs existing refused: ' + res.worker.absExists);
    assert(res.worker.absMissing !== 'ok' && /files/.test(res.worker.absMissing),
           'worker importScripts abs missing refused: ' + res.worker.absMissing);
    assert(res.worker.traversal !== 'ok' && /files/.test(res.worker.traversal),
           'worker importScripts traversal refused: ' + res.worker.traversal);
}

// 2. Grant store & usage store sibling tamper protection even when `files` is granted.
{
    const broDir = path.join(appHome, 'bro');
    fs.mkdirSync(broDir, { recursive: true });
    fs.writeFileSync(path.join(broDir, 'grants.json'), '{}');
    fs.writeFileSync(path.join(broDir, 'usage.json'), '{}');

    const targets = [
        path.join(broDir, 'grants.json'),
        path.join(broDir, 'grants.json.tmp'),
        path.join(broDir, 'grants.json.lock'),
        path.join(broDir, 'usage.json'),
        path.join(broDir, 'usage.json.tmp'),
        path.join(broDir, 'usage.json.lock'),
    ];
    const res = runSandboxed(`
const fs = require('fs');
const targets = ${JSON.stringify(targets)};
const R = {};
for (const p of targets) {
    try {
        fs.writeFileSync(p, 'tampered');
        R[p] = 'ok';
    } catch (e) {
        R[p] = String(e.message || e);
    }
}
console.log('SEC_RESULT:' + JSON.stringify(R));
`, ['--grant', 'files']);

    for (const p of targets) {
        assert(res[p] !== 'ok', 'grant/usage store path refused even with files grant: ' + p + ' -> ' + res[p]);
    }
    assert(fs.readFileSync(path.join(broDir, 'grants.json'), 'utf8') === '{}', 'grants.json untouched');
    assert(fs.readFileSync(path.join(broDir, 'usage.json'), 'utf8') === '{}', 'usage.json untouched');
}

fs.rmSync(scratch, { recursive: true, force: true });
console.log('test_import_and_grants OK');
