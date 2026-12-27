// An app that updates itself (docs/apps.md, "Updates"), end to end on Windows:
// bundles laid out as scripts/bundle-app.sh lays them, published with
// `bro --publish-update` behind a local web server, and started by the real
// launcher. The windowed runs are offscreen.

const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const http = require('http');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
const bin = path.dirname(headless);
const bro = path.join(bin, 'bro.exe'), launcherExe = path.join(bin, 'bro-launcher.exe');

if (process.platform !== 'win32' || !fs.existsSync(bro) || !fs.existsSync(launcherExe)) skipTest('needs bro.exe and bro-launcher.exe');
else run();

// Each step rests on the one before.
function must(ok, what) {
    assert(ok, what);
    if (!ok) throw new Error(what);
}

function run() {
    // Beside the build, so the engine's files are linked and not copied.
    const scratch = path.resolve(bin, '..', 'update_test_' + process.pid + '_' + Date.now());
    const root = path.join(scratch, 'Little App'), served = path.join(scratch, 'served');
    const versions = path.join(root, 'versions');
    fs.mkdirSync(versions, { recursive: true });
    // The app's own data folder, for which it needs no permission.
    const reports = path.join(scratch, 'home', 'data', 'reports.txt');
    fs.mkdirSync(path.dirname(reports), { recursive: true });
    // No app writes the engine's files, a link to one included: cmd makes them.
    const linker = path.join(scratch, 'link.cmd');
    fs.writeFileSync(linker, '@echo off\r\nfor %%f in ("%~1\\*.dll") do echo %%~nxf| %SystemRoot%\\System32\\find.exe ".held." >nul || mklink /H "%~2\\%%~nxf" "%%f" >nul\r\nmklink /H "%~2\\Little App.exe" "%~1\\bro.exe" >nul\r\n');
    const env = { ...process.env, BRO_APP_HOME: path.join(scratch, 'home'), BRO_WINDOW_SYSTEM: 'offscreen',
        BROAUDIO_BACKEND: 'null', BRO_NO_DIALOGS: '1' };
    const cli = (...args) => cp.spawnSync(bro, args, { env, encoding: 'utf8', cwd: scratch });

    const keyFile = path.join(scratch, 'keys', 'test.key');
    const key = cli('--update-key', keyFile).stdout.trim();
    must(key.length > 80, 'a public key is printed');
    must(cli('--update-key', keyFile).stdout.trim() === key, 'the same file gives the same key again');
    const otherKey = path.join(scratch, 'keys', 'other.key');
    cli('--update-key', otherKey);

    // What was asked for, and a server that may cut a file short.
    const asked = [];
    let cut = false;
    const server = http.createServer((req, res) => {
        const file = path.join(served, decodeURIComponent(req.url));
        asked.push(req.url);
        if (!fs.existsSync(file)) { res.writeHead(404); res.end(); return; }
        let body = fs.readFileSync(file);
        if (cut && req.url.endsWith('.z')) { res.writeHead(200); res.end(body.subarray(0, body.length >> 1)); return; }
        res.writeHead(200, { 'Content-Length': body.length });
        res.end(body);
    });
    server.listen(0, '127.0.0.1');
    must(waitUntil(() => server.address()), 'the server listens');
    const url = 'http://127.0.0.1:' + server.address().port + '/';

    const page = `<!doctype html><body><p id="v">VERSION</p><script>
const fs = require('fs');
const say = (what) => fs.appendFileSync(bro.app.dataDir + '/reports.txt', 'VERSION ' + what + '\\n');
say('ran ' + bro.app.argv.join(' '));
const go = () => {
    const s = bro.app.update.status();
    if (s.state === 'ready' || s.state === 'current' || s.state === 'failed') {
        say(s.state + ' ' + s.newNumber + ' ' + s.error);
        bro.app.update.onchange = null;
        if (s.state === 'ready' && bro.app.argv.includes('restart')) say('restart ' + bro.app.update.restart());
        else bro.quit();
    }
};
bro.app.update.onchange = go;
// Once the launcher has this version down as the one.
let tries = 0;
const ask = () => { if (bro.app.argv.includes('stay')) return; bro.app.update.check(); };
setTimeout(ask, 1500);
</scr` + `ipt></body>`;

    const makeVersion = (dir, number, change) => {
        const to = path.join(dir, String(number));
        fs.mkdirSync(path.join(to, 'app'), { recursive: true });
        cp.spawnSync('cmd.exe', ['/d', '/c', linker, bin, to], { encoding: 'utf8' });
        must(fs.existsSync(path.join(to, 'libbro.dll')) && fs.existsSync(path.join(to, 'Little App.exe')), 'the engine is linked into ' + to);
        fs.cpSync(path.join(bin, 'system'), path.join(to, 'system'), { recursive: true });
        fs.writeFileSync(path.join(to, 'bro.json'), '{ "default_app": "app", "lib": "lib" }');
        fs.mkdirSync(path.join(to, 'lib'));
        fs.writeFileSync(path.join(to, 'app', 'bro.json'), JSON.stringify({ id: 'little-app', name: 'Little App',
            version: '1.' + number, splash: false, update: { url, key } }));
        fs.writeFileSync(path.join(to, 'app', 'index.html'), page.replaceAll('VERSION', 'v' + number));
        if (change) change(to);
        return to;
    };
    const state = () => Object.fromEntries(fs.readFileSync(path.join(versions, 'state.txt'), 'utf8').trim().split('\n').map((l) => l.split('=')));
    const stateFile = (dir, number) => fs.writeFileSync(path.join(dir, 'state.txt'), 'exe=Little App.exe\ncurrent=' + number + '\n');

    // Each version to publish is a bundle of its own. The engine's packed files
    // are stand-ins: nobody asks for a file that the running version has.
    const publish = (number, change, keyUsed = keyFile) => {
        const bundle = path.join(scratch, 'bundle' + number);
        fs.mkdirSync(path.join(bundle, 'versions'), { recursive: true });
        const v = makeVersion(path.join(bundle, 'versions'), number, change);
        stateFile(path.join(bundle, 'versions'), number);
        fs.mkdirSync(path.join(served, 'files'), { recursive: true });
        for (const [f, hash] of engineHashes) fs.writeFileSync(path.join(served, 'files', hash + '.z'), 'not asked for: ' + f);
        const r = cli('--publish-update', bundle, '--key', keyUsed, '--to', served);
        step('published ' + number + ': ' + r.status);
        return { status: r.status, out: r.stdout + r.stderr, v };
    };
    const { createHash } = require('crypto');
    const engineHashes = fs.readdirSync(bin).filter((f) => /\.dll$/i.test(f)).concat('bro.exe')
        .map((f) => [f, createHash('sha256').update(fs.readFileSync(path.join(bin, f))).digest('hex')]);

    const began = Date.now();
    const step = (what) => console.log(((Date.now() - began) / 1000).toFixed(1) + ' s: ' + what);
    const lines = () => fs.readFileSync(reports, 'utf8').trim().split('\n').filter(Boolean);
    // Starts the launcher and waits for the page's last word (`until` in a line).
    const launch = (args, until, extra) => {
        fs.writeFileSync(reports, '');
        asked.length = 0;
        const child = cp.spawn(path.join(root, 'Little App.exe'), args, { env: { ...env, ...(extra || {}) }, cwd: scratch });
        let ended = false;
        child.on('exit', () => { ended = true; });
        must(waitUntil(() => ended && lines().some((l) => l.includes(until)), 60000), until + ' in: ' + lines().join(' | '));
        // The copy it started has gone too: nothing holds the lock.
        must(waitUntil(() => { try { fs.renameSync(path.join(versions, 'running.lock'), path.join(versions, 'running.lock')); fs.rmSync(path.join(versions, 'running.lock'), { force: true }); return !fs.existsSync(path.join(versions, 'running.lock')); } catch (e) { return false; } }, 30000), 'the app ended');
        step(lines().join(' | '));
        return lines();
    };

    try {
        fs.copyFileSync(launcherExe, path.join(root, 'Little App.exe'));
        makeVersion(versions, 100);
        stateFile(versions, 100);

        // Nothing published yet: it runs, and says why there is no news.
        let said = launch(['one', 'two words', 'a"b\\'], 'failed');
        must(said[0] === 'v100 ran one two words a"b\\', 'the arguments go through: ' + said[0]);

        // The version it is.
        let p = publish(100);
        must(p.status === 0, p.out);
        said = launch([], 'v100 current');

        // A newer one: fetched, only what differs, and started the next time.
        p = publish(101, (to) => fs.writeFileSync(path.join(to, 'app', 'new.txt'), 'new'));
        must(p.status === 0, p.out);
        cut = true;
        said = launch([], 'v100 failed');
        must(state().ready !== '101' && !fs.existsSync(path.join(versions, '101')), 'a download cut short is no version');
        cut = false;
        said = launch([], 'v100 ready 101');
        must(asked.filter((u) => u.endsWith('.z')).length === 3, 'only the files that differ: ' + asked.join(' '));
        must(state().current === '100' && state().ready === '101', 'ready, not started: ' + JSON.stringify(state()));
        said = launch([], 'v101 current');
        must(state().current === '101' && state().ready === '0', 'it is the one now: ' + JSON.stringify(state()));
        must(fs.readFileSync(path.join(versions, '101', 'app', 'new.txt'), 'utf8') === 'new', 'with its new file');

        // An old list sent again is no news; one signed by another key, or changed, is refused.
        const list = path.join(served, 'update.json'), good = fs.readFileSync(list, 'utf8');
        must(publish(99).status !== 0, 'an older version is not published over a newer one');
        must(publish(102, null, otherKey).status !== 0, 'nor with a key the bundle does not name');
        fs.writeFileSync(list, good.replace('101', '901'));
        said = launch([], 'v101 failed');
        must(said.some((l) => l.includes('signature')), said.join(' | '));
        must(!asked.some((u) => u.endsWith('.z')), 'and nothing it names is asked for');
        fs.writeFileSync(list, good);

        // One that crashes before it shows anything: the one before runs, now and later.
        p = publish(103, (to) => { fs.unlinkSync(path.join(to, 'libbro.dll')); fs.writeFileSync(path.join(to, 'libbro.dll'), 'no library'); });
        must(p.status === 0, p.out);
        said = launch([], 'v101 ready 103');
        said = launch([], 'v101 current');
        must(state().current === '101' && state().refused === '103', 'refused: ' + JSON.stringify(state()));

        // A better one is taken after it, by the app's own restart, with its arguments.
        p = publish(104);
        must(p.status === 0, p.out);
        said = launch(['restart', 'x y'], 'v101 restart true');
        must(waitUntil(() => lines().some((l) => l.includes('v104 current')), 60000), 'restarted: ' + lines().join(' | '));
        must(lines().includes('v104 ran restart x y'), 'with its arguments: ' + lines().join(' | '));
        must(waitUntil(() => state().current === '104', 10000), JSON.stringify(state()));
        must(!fs.existsSync(path.join(versions, '100')) && fs.existsSync(path.join(versions, '101')), 'the one before stays, older ones go');
        // What a person allowed the one holds for the other: one identity.
        const who = (n) => (/^path:[^\t]*/m.exec(cli('--permissions', path.join(versions, n, 'app')).stdout) || [''])[0];
        must(who('104').endsWith('/Little App/app') && who('104') === who('101'), 'one identity: ' + who('104') + ', ' + who('101'));
        console.log('app updates: ok');
    } finally {
        server.close();
        // With the links to the engine's files, which no app deletes either.
        const gone = waitUntil(() => {
            cp.spawnSync('cmd.exe', ['/d', '/c', 'rmdir', '/s', '/q', scratch]);
            return !fs.existsSync(scratch);
        }, 15000);
        if (!gone) console.log('left behind: ' + scratch);
    }
}
