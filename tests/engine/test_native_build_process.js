// The native module of a large script is built by a process of its own
// (docs/code-cache.md): the app goes on without it when that process is
// killed, it ends with the app however the app ends, and what it builds is
// what the next launch runs.

const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const win = process.platform === 'win32';
const root = path.join(os.tmpdir(), 'bro-native-build-test-' + process.pid);
const app = path.join(root, 'app');
const cacheDir = path.join(root, 'cache');
const stop = path.join(root, 'stop');
fs.rmSync(root, { recursive: true, force: true });
fs.mkdirSync(app, { recursive: true });
fs.writeFileSync(path.join(app, 'index.html'),
    '<!DOCTYPE html><html><body><script type="module" src="./main.js"></script></body></html>');

const kFunctions = 1500;
let src = 'let total = 0;\n', want = 0;
for (let i = 0; i < kFunctions; i++) {
    src += `function f${i}(a, o) { let s = ${i}; for (let i = 0; i < a.length; i++) { const v = a[i];` +
        ` if (v > o.min && v < o.max) s += v * o.scale; else if (o.skip) continue; else s -= o.min; }` +
        ` return s + a.map((x) => x + ${i}).filter((x) => x % 2).length; }\n` +
        `total += f${i}([1, 2, 3], { min: 0, max: 9, scale: 2, skip: false });\n`;
    want += i + 12 + (i % 2 === 0 ? 2 : 1);
}
fs.writeFileSync(path.join(app, 'main.js'), src + 'globalThis.__total = total;\n');

const env = Object.assign({}, process.env, {
    BRO_CODE_CACHE_DIR: cacheDir, BRONZE_FN_CACHE_DIR: path.join(root, 'fn'), BRONZE_CODE_CACHE_NATIVE_DELAY_MS: '0',
});

// Runs until the file `stop` is there, then says what the app worked out.
const inner = `const fs = require('fs'); while (!fs.existsSync(${JSON.stringify(stop)})) { advanceTime(16); wallSleep(10); }` +
    ` console.log('TOTAL=' + globalThis.__total);`;

function launch() {
    fs.rmSync(stop, { force: true });
    const run = cp.spawn(process.execPath, [app, '-e', inner], { env });
    run.said = '';
    latest = run;
    run.stdout.on('data', (d) => { run.said += d; });
    run.stderr.on('data', (d) => { run.said += d; });
    run.on('exit', (code) => { run.left = true; run.code = code; });
    return run;
}

// (Building takes a second here and minutes on a small machine that is also busy: the time only ends a wait for what never comes.)
let latest = null;
function until(what, pred, seconds = 90) {
    const end = Date.now() + seconds * 1000;
    while (!pred()) {
        if (Date.now() > end) throw new Error(`not in ${seconds} s: ${what}; building: ${builds()}; ${fs.existsSync(cacheDir) ? fs.readdirSync(cacheDir) : 'no cache'}; the app said ${latest?.said.slice(-600)}`);
        advanceTime(16);
        wallSleep(20);
    }
}

// The build processes there are, of the app `parent` or of any.
function builds(parent) {
    const out = win
        ? cp.execFileSync('powershell', ['-NoProfile', '-Command',
            "Get-CimInstance Win32_Process | ForEach-Object { \"$($_.ProcessId) $($_.ParentProcessId) $($_.CommandLine)\" }"],
            { encoding: 'utf8', maxBuffer: 1 << 26 })
        : cp.execFileSync('ps', ['-Ao', 'pid,ppid,args'], { encoding: 'utf8', maxBuffer: 1 << 26 });
    return out.split(/\r?\n/).map((l) => /^\s*(\d+)\s+(\d+)\s+(.*)$/.exec(l))
        .filter((m) => m && / --bro-build-native-module\s*$/.test(m[3]) && (!parent || Number(m[2]) === parent))
        .map((m) => Number(m[1]));
}
const gone = (pid) => !builds().includes(pid);
// (Not one still being written, <key>.tmp<...>.mod.dll, which is gone the moment it is done.)
const modules = () => (fs.existsSync(cacheDir) ? fs.readdirSync(cacheDir) : [])
    .filter((f) => /^[^.]+\.mod\.(so|dylib|dll)$/.test(f) && fs.statSync(path.join(cacheDir, f)).size > 500000).length;

function finish(run) {
    fs.writeFileSync(stop, '');
    until('the app closes', () => run.left);
    assert(run.code === 0, 'the app ended well: ' + run.code + ' ' + run.said.slice(-600));
    assert(run.said.includes('TOTAL=' + want), 'and ran right: ' + run.said.slice(-600));
}

function building() {
    const run = launch();
    let pid = 0;
    until('a build begins', () => { pid = builds(run.pid)[0] || 0; return pid !== 0; });
    return { run, pid };
}

// The first launch only stores the program.
let run = launch();
finish(run);
assert(modules() === 0, 'nothing is built of a program seen once');

// Killed, the build is said to be, and the app never notices.
let b = building();
process.kill(b.pid, 'SIGKILL');
until('the app says so', () => /native module for \S*main\.js not built: its process/.test(b.run.said));
finish(b.run);
assert(modules() === 0, 'a killed build leaves no module');

// The app closes, and does not wait for the build.
b = building();
finish(b.run);
until('the build ends with its app', () => gone(b.pid));

// The app is killed, and could tell nobody.
b = building();
b.run.kill('SIGKILL');
until('the app is gone', () => b.run.left);
until('the build ends with a killed app', () => gone(b.pid));

// Left alone it is finished, and the next launch runs it.
b = building();
until('the module is built', () => modules() === 1, 170);
until('its process ends', () => gone(b.pid));
finish(b.run);
run = launch();
finish(run);
assert(!/not built/.test(run.said), 'nothing went wrong: ' + run.said.slice(-600));
assert(builds(run.pid).length === 0 && modules() === 1, 'and nothing is built again');

fs.rmSync(root, { recursive: true, force: true });
console.log('native build process: ok');
