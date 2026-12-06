// An app that declares an id keeps localStorage in its own data directory
// (bro.app.dataDir), not in the app folder: an app folder is shared by every
// user and every test run, and one run's state leaking into the next is what
// this prevents. What the app stored beside itself before it had an id is read
// once from there and written from then on to the data directory.

const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary to run the child');

const id = 'test.storage-id-' + process.pid + '-' + Date.now();
const scratch = path.join(os.tmpdir(), 'bro_storage_id_' + process.pid + '_' + Date.now());
const appDir = path.join(scratch, 'app');
fs.mkdirSync(appDir, { recursive: true });
fs.writeFileSync(path.join(appDir, 'index.html'), '<!DOCTYPE html><html><body></body></html>');
fs.writeFileSync(path.join(appDir, 'bro.json'), JSON.stringify({ id }));
const legacy = '{"before":"kept"}';
fs.writeFileSync(path.join(appDir, '.storage.json'), legacy);

function runChild(js) {
    const env = { ...process.env };
    delete env.BRO_APP_HOME;
    const out = cp.execFileSync(headless, [appDir, '-e', js], { env, encoding: 'utf8' });
    const line = out.split(/\r?\n/).find((l) => l.indexOf('RESULT:') >= 0);
    assert(line, 'child produced RESULT line, got:\n' + out.slice(-2000));
    return JSON.parse(line.slice(line.indexOf('RESULT:') + 7));
}

const script =
    'const before = localStorage.getItem("before");' +
    'const runs = parseInt(localStorage.getItem("runs") || "0", 10) + 1;' +
    'localStorage.setItem("runs", String(runs));' +
    'flush();' +
    'console.log("RESULT:" + JSON.stringify({ before, runs, dataDir: bro.app.dataDir }));';

let dataDir = '';
try {
    const r1 = runChild(script);
    dataDir = r1.dataDir;
    assert(dataDir, 'bro.app.dataDir is set for an app with an id');
    assert(r1.before === 'kept', 'the storage the app kept beside itself is read, got ' + r1.before);
    assert(r1.runs === 1, 'first run counts 1, got ' + r1.runs);
    const file = path.join(dataDir, '.storage.json');
    assert(fs.existsSync(file), file + ' is written');
    const saved = JSON.parse(fs.readFileSync(file, 'utf8'));
    assert(saved.before === 'kept' && saved.runs === '1', 'the data directory holds both keys');
    assert(fs.readFileSync(path.join(appDir, '.storage.json'), 'utf8') === legacy,
           'the file in the app folder is left as it was');

    // The data directory is what is read from now on: removing the old file
    // changes nothing, and a second run sees the first one's count.
    fs.rmSync(path.join(appDir, '.storage.json'));
    const r2 = runChild(script);
    assert(r2.before === 'kept', 'carried over for good, got ' + r2.before);
    assert(r2.runs === 2, 'second run counts 2, got ' + r2.runs);
} finally {
    fs.rmSync(scratch, { recursive: true, force: true });
    if (dataDir && dataDir.indexOf(id) >= 0) {
        fs.rmSync(dataDir, { recursive: true, force: true });
        const parent = path.dirname(dataDir);
        if (path.basename(parent) === id) fs.rmSync(parent, { recursive: true, force: true });
    }
}
console.log('test_storage_app_id.js PASSED');
