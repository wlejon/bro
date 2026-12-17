// require()'s modules compile in process through the code cache
// (bronze_host::evalRequireModule), where brokit built each into a native
// library on every launch: about half a second a module, warm or cold
// (Overloom's 51 modules took 28 s to load its page). Node's semantics hold:
// a cycle sees partial exports, a module is one exports object, a throw
// reaches the caller as it was and leaves the module uncached, a worker
// requires as a page does. And the cache holds the modules: a second launch
// stores nothing new.

const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const app = path.join(process.env.BRO_APP_DIR, '..', 'brokit', 'require_cached');
const exeName = process.platform === 'win32' ? 'bro-headless.exe' : 'bro-headless';
const exe = path.join(process.env.BRO_EXE_DIR, exeName);
const cacheDir = fs.mkdtempSync(path.join(os.tmpdir(), 'bro-require-cache-'));
const env = Object.assign({}, process.env, { BRO_CODE_CACHE_DIR: cacheDir, BRO_CODE_CACHE: '1' });
const expr = 'assert(waitUntil(() => window.REQ && window.REQ.worker)); "REQUIRE_CACHED " + JSON.stringify(window.REQ)';

function launch() {
    const r = cp.spawnSync(exe, ['--grant', 'files', app, '-e', expr], { encoding: 'utf8', env });
    const out = (r.stdout || '') + (r.stderr || '');
    const line = out.split(/\r?\n/).find((l) => l.includes('REQUIRE_CACHED {'));
    const got = line ? JSON.parse(line.slice(line.indexOf('{'))) : null;
    assert(r.status === 0 && got, `the page ran (exit ${r.status}): ` +
           out.split(/\r?\n/).filter((l) => /REQUIRE_CACHED|ERROR|Error/.test(l)).join(' | '));
    return got;
}

function entries() {
    return fs.readdirSync(cacheDir).filter((f) => f.endsWith('.bzc')).sort();
}

try {
    for (const pass of ['cold', 'warm']) {
        const before = entries();
        const got = launch();
        const want = {
            cycle: 'b/partial', same: true, json: 7,
            throw0: 'true:out of range 1', throw1: 'true:out of range 2', ranTimes: 2,
            closure: 5, worker: '42:partial',
        };
        for (const [k, v] of Object.entries(want)) {
            assert(got[k] === v, `${pass}: ${k} is ${JSON.stringify(v)}: ${JSON.stringify(got)}`);
        }
        const after = entries();
        if (pass === 'cold') {
            // The page's unit, the worker's, and a, b and throws.js each (the
            // worker's a and b are the page's: one compile serves both threads).
            assert(after.length >= 5, `the cold launch stored the required modules: ${after.length} entries`);
        } else {
            assert(JSON.stringify(after) === JSON.stringify(before),
                   `the warm launch found every module cached: ${before.length} entries, then ${after.length}`);
        }
    }
} finally {
    fs.rmSync(cacheDir, { recursive: true, force: true });
}
console.log('require compiles in process through the code cache, with Node semantics');
