// bro.app.versions (docs/app-api.js): an app that keeps others for a person
// fetches their signed versions into a folder of its own, and finds the
// current one there, with or without the server.

const cp = require('child_process'), fs = require('fs'), path = require('path'), http = require('http');

function must(ok, what) {
    assert(ok, what);
    if (!ok) throw new Error(what);
}
const settle = (promise) => {
    let out = null;
    promise.then((value) => { out = { value }; }, (e) => { out = { error: e.message }; });
    must(waitUntil(() => out, 20000), 'it settles');
    return out;
};

const bin = path.dirname([process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p)));
const broExe = path.join(bin, process.platform === 'win32' ? 'bro.exe' : 'bro');
if (!fs.existsSync(broExe)) skipTest('needs bro beside bro-headless, to publish with');
else run();

function run() {
    // (A name that the system's old code pages lack.)
    const scratch = path.join(require('os').tmpdir(), 'bro_versions_ж_' + process.pid + '_' + Date.now());
    const kept = path.join(scratch, 'kept', 'notes'), served = path.join(scratch, 'served');
    fs.mkdirSync(kept, { recursive: true });
    const env = { ...process.env, BRO_APP_HOME: path.join(scratch, 'home') };
    const cli = (...args) => cp.spawnSync(broExe, args, { env, encoding: 'utf8' });
    const keyFile = path.join(scratch, 'test.key');
    const key = cli('--update-key', keyFile).stdout.trim();
    must(key.length > 80, 'a key');

    const asked = [];
    const server = http.createServer((req, res) => {
        asked.push(req.url);
        const file = path.join(served, req.url);
        if (!fs.existsSync(file)) { res.writeHead(404); res.end(); return; }
        const body = fs.readFileSync(file);
        res.writeHead(200, { 'Content-Length': body.length });
        res.end(body);
    });
    server.listen(0, '127.0.0.1');
    must(waitUntil(() => server.address()), 'the server listens');
    const url = 'http://127.0.0.1:' + server.address().port + '/';

    const publish = (number, files) => {
        const bundle = path.join(scratch, 'bundle' + number), v = path.join(bundle, 'versions', String(number));
        fs.mkdirSync(path.join(v, 'demos', 'notes'), { recursive: true });
        fs.writeFileSync(path.join(bundle, 'versions', 'state.txt'), 'exe=\ncurrent=' + number + '\n');
        fs.writeFileSync(path.join(v, 'bro.json'), JSON.stringify({ default_app: 'demos/notes', update: { app: 'notes', url, key } }));
        fs.writeFileSync(path.join(v, 'demos', 'notes', 'bro.json'), JSON.stringify({ id: 'notes', version: '1.' + number }));
        for (const f in files) fs.writeFileSync(path.join(v, 'demos', 'notes', f), files[f]);
        const r = cli('--publish-update', bundle, '--key', keyFile, '--to', served);
        must(r.status === 0, r.stdout + r.stderr);
    };
    const { fetch, current } = bro.app.versions;
    const get = (more) => { asked.length = 0; return settle(fetch(kept, { url, key, app: 'notes', ...more })); };

    try {
        must(current(kept) === null, 'none yet');
        must(/404/.test(get().error), 'nothing published');
        must(current(kept) === null, 'and none kept');

        const big = 'line of the page\n'.repeat(50000);
        publish(100, { 'index.html': 'one', 'same.txt': big });
        const seen = [];
        let r = get({ onProgress: (p) => seen.push(p) });
        must(r.value && r.value.changed && r.value.number === 100 && r.value.version === '1.100', JSON.stringify(r));
        must(seen.length && seen.every((p) => p.done <= p.total) && seen[seen.length - 1].total > 0, 'progress: ' + JSON.stringify(seen));
        const page = (v) => fs.readFileSync(path.join(v.path, 'demos', 'notes', 'index.html'), 'utf8');
        must(page(r.value) === 'one' && current(kept).number === 100 && current(kept).path === r.value.path, 'it is there');
        must(fs.readFileSync(path.join(r.value.path, 'demos', 'notes', 'same.txt'), 'utf8') === big, 'whole');

        r = get();
        must(r.value && !r.value.changed && asked.length === 1, 'nothing newer, one file asked for: ' + asked);

        publish(200, { 'index.html': 'two', 'same.txt': big });
        r = get();
        must(r.value && r.value.number === 200 && page(r.value) === 'two', JSON.stringify(r));
        must(asked.filter((u) => u.endsWith('.z')).length === 2, 'only what differs: ' + asked);
        publish(300, { 'index.html': 'three', 'same.txt': big });
        r = get();
        must(r.value.number === 300 && fs.readdirSync(path.join(kept, 'versions')).filter((n) => /^\d/.test(n)).join() === '200,300', 'the one before stays, older ones go');

        // Not this app's list, not this key's, and no server: what is kept stays.
        must(/another app/.test(get({ app: 'other' }).error), 'another app');
        const other = cli('--update-key', path.join(scratch, 'other.key')).stdout.trim();
        must(/signature/.test(get({ key: other }).error), 'another key');
        must(/key/.test(get({ key: 'none' }).error) && asked.length === 0, 'no key');
        server.close();
        must(get({ url: 'http://127.0.0.1:9/' }).error, 'no server');
        must(current(kept).number === 300 && page(current(kept)) === 'three', 'still there');

        // Its permissions are the app's, not the version's.
        const who = cli('--permissions', path.join(kept, 'versions', '300', 'demos', 'notes')).stdout;
        must(/^path:[^\t]*\/kept\/notes\/demos\/notes\t/m.test(who), 'one identity: ' + who);
    } finally {
        server.close();
        fs.rmSync(scratch, { recursive: true, force: true });
    }
}
