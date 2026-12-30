// What an <appview> reaches is its own grants' whoever does the reaching
// (docs/appview-api.js): its Worker, and that one's, run on threads of their
// own; its images are loaded by a checkpoint, a layout or the frame that finds
// a lazy one near, and its CSS pictures by the painter. A view that declares
// neither `files` nor `net` is refused in all of them, in a page that has both
// and has already loaded the same files.
//
// The page runs in a child with a home of its own under one scratch folder, so
// that a file "in the user's home" is one made here. The server is this run's.

const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary to run the page');

const scratch = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'bro_view_grants_'))).replace(/\\/g, '/');
const dirs = {};
for (const d of ['home', 'tmp', 'apphome', 'appdata', 'page', 'page/view', 'extview']) {
  dirs[d] = scratch + '/' + d;
  fs.mkdirSync(dirs[d], { recursive: true });
}
const png = Buffer.from(bro.image.encodePng(new Uint8Array(4 * 4 * 4).fill(255), 4, 4, 4));
fs.writeFileSync(dirs.home + '/eager.png', png);
fs.writeFileSync(dirs.home + '/lazy.png', png);

// ---- the two apps ---------------------------------------------------------------

// Reads the file, fetches the URL, then has a Worker of its own do the same.
const worker = `
  const fs = require('fs');
  onmessage = async (e) => {
    const { file, url, depth } = e.data;
    const did = {};
    try { fs.readFileSync(file); did.file = 'read'; } catch (err) { did.file = err.code + ' ' + err.message; }
    try { did.net = 'status ' + (await fetch(url + depth)).status; } catch (err) { did.net = String(err.message); }
    if (!depth) return postMessage([did]);
    const inner = new Worker('worker.js');
    inner.onmessage = (m) => postMessage([did].concat(m.data));
    inner.onerror = (m) => postMessage([did, { file: m.message, net: m.message }]);
    inner.postMessage({ file, url, depth: depth - 1 });
  };`;

// The same probe for the page and the view: who asks is all that differs.
const probe = `
  function probe(who, home, server, done) {
    const out = { images: {}, workers: null };
    const images = {
      eagerFile: [home + '/eager.png'], lazyFile: [home + '/lazy.png', 'lazy'],
      eagerNet: [server + who + '-eager.png'], lazyNet: [server + who + '-lazy.png', 'lazy'],
    };
    const settled = () => {
      if (out.workers && Object.keys(out.images).length === Object.keys(images).length) done(out);
    };
    for (const [name, [src, loading]] of Object.entries(images)) {
      const img = document.createElement('img');
      if (loading) img.loading = loading;
      img.onload = () => { out.images[name] = 'loaded'; settled(); };
      img.onerror = () => { out.images[name] = 'error'; settled(); };
      img.src = src;
      document.body.appendChild(img);
    }
    const box = document.createElement('div');
    box.style.cssText = 'width: 20px; height: 20px; background-image: url(' + server + who + '-css.png)';
    document.body.appendChild(box);
    const w = new Worker('worker.js');
    w.onmessage = (e) => { out.workers = e.data; settled(); };
    w.onerror = (e) => { out.workers = [{ file: e.message, net: e.message }]; settled(); };
    w.postMessage({ file: home + '/eager.png', url: server + who + '-worker-', depth: 1 });
  }`;

fs.writeFileSync(dirs.page + '/bro.json', JSON.stringify({ id: 'org.bro.test.GrantsPage', name: 'Grants Page' }));
fs.writeFileSync(dirs.page + '/index.html', '<!DOCTYPE html><html><body style="margin:0"></body></html>');
fs.writeFileSync(dirs.page + '/worker.js', worker);
fs.writeFileSync(dirs['page/view'] + '/bro.json', JSON.stringify({ id: 'org.bro.test.GrantsView', name: 'Grants View' }));
fs.writeFileSync(dirs['page/view'] + '/worker.js', worker);
fs.writeFileSync(dirs['page/view'] + '/index.html', `<!DOCTYPE html><html><body style="margin:0"><script>${probe}
  addEventListener('message', (e) => probe('view', e.data.home, e.data.server, (out) => parent.postMessage(out)));
</script></body></html>`);

// An external sibling <appview> (outside page/) probing localStorage and IndexedDB isolation
// (and confirming its own Worker shares its isolated IndexedDB folder, not the host's).
fs.writeFileSync(dirs.extview + '/bro.json', JSON.stringify({ id: 'org.bro.test.ExtView', name: 'Ext View' }));
fs.writeFileSync(dirs.extview + '/idb_worker.js', `
  onmessage = () => {
    const req = indexedDB.open('sharedName', 1);
    req.onsuccess = (ev) => {
      const db = ev.target.result;
      const tx = db.transaction('items', 'readonly');
      const g1 = tx.objectStore('items').get('k');
      const g2 = tx.objectStore('items').get('secret');
      tx.oncomplete = () => { db.close(); postMessage({ viewVal: g1.result, hostVal: g2.result }); };
      tx.onerror = (ev) => postMessage({ error: 'tx error: ' + String(tx.error || (ev && ev.target && ev.target.error)) });
      tx.onabort = () => postMessage({ error: 'tx abort: ' + String(tx.error) });
    };
    req.onblocked = () => postMessage({ error: 'blocked' });
    req.onerror = () => postMessage({ error: String(req.error) });
  };
`);
fs.writeFileSync(dirs.extview + '/index.html', `<!DOCTYPE html><html><body style="margin:0"><script>
  addEventListener('message', () => {
    const out = { sawHostLs: localStorage.getItem('hostSecret'), sawHostIdb: false, ownOk: false, workerIdbOk: false };
    localStorage.setItem('viewKey', 'fromView');
    const req = indexedDB.open('sharedName', 1);
    req.onupgradeneeded = (ev) => {
      const db = ev.target.result;
      if (!db.objectStoreNames.contains('items')) db.createObjectStore('items');
    };
    req.onsuccess = (ev) => {
      const db = ev.target.result;
      const tx = db.transaction('items', 'readwrite');
      const store = tx.objectStore('items');
      const g = store.get('secret');
      g.onsuccess = () => {
        out.sawHostIdb = g.result !== undefined;
        store.put('viewVal', 'k');
      };
      tx.oncomplete = () => {
        db.close();
        out.ownOk = localStorage.getItem('viewKey') === 'fromView';
        const w = new Worker('idb_worker.js');
        w.onmessage = (m) => {
          out.workerIdbOk = m.data && m.data.viewVal === 'viewVal' && m.data.hostVal === undefined;
          if (m.data && m.data.error) out.workerErr = m.data.error;
          w.terminate();
          parent.postMessage({ storageProbe: out });
        };
        w.onerror = (m) => { out.workerErr = m.message; parent.postMessage({ storageProbe: out }); };
        w.postMessage('go');
      };
      tx.onerror = (ev) => parent.postMessage({ storageProbe: { error: 'tx error: ' + String(tx.error || (ev && ev.target && ev.target.error)) } });
      tx.onabort = () => parent.postMessage({ storageProbe: { error: 'tx abort: ' + String(tx.error) } });
    };
    req.onblocked = () => parent.postMessage({ storageProbe: { error: 'blocked' } });
    req.onerror = () => parent.postMessage({ storageProbe: { error: String(req.error) } });
  });
</script></body></html>`);

// ---- the server -----------------------------------------------------------------

const hits = [];
const server = require('http').createServer((req, res) => {
  hits.push(req.url);
  res.writeHead(200, { 'Content-Type': 'image/png', 'Content-Length': png.length });
  res.end(png);
});
server.listen(0, '127.0.0.1');
const address = `http://127.0.0.1:${server.address().port}/`;

// ---- the page -------------------------------------------------------------------

const script = scratch + '/page_script.js';
fs.writeFileSync(script, `${probe}
  const home = ${JSON.stringify(dirs.home)}, server = ${JSON.stringify(address)};
  const wait = (pred) => waitUntil(pred, { step: () => runFrames(1, { stepMs: 16 }), wallMs: 5 });
  const R = { asked: 0 };
  probe('page', home, server, (out) => { R.page = out; });
  wait(() => R.page);
  const view = document.createElement('appview');
  view.addEventListener('permissionrequest', (e) => { R.asked++; e.deny(); });
  view.style.cssText = 'position: absolute; left: 0; top: 100px; width: 300px; height: 200px';
  view.src = 'view';
  addEventListener('message', (e) => {
    if (e.data && e.data.storageProbe) R.storage = e.data.storageProbe;
    else R.view = e.data;
  });
  localStorage.setItem('hostSecret', 'topsecret');
  let hostIdbReady = false;
  {
    const req = indexedDB.open('sharedName', 1);
    req.onupgradeneeded = (ev) => ev.target.result.createObjectStore('items');
    req.onsuccess = (ev) => {
      const db = ev.target.result;
      const tx = db.transaction('items', 'readwrite');
      tx.objectStore('items').put('hostOnly', 'secret');
      tx.oncomplete = () => { db.close(); hostIdbReady = true; };
    };
  }
  wait(() => hostIdbReady);
  document.body.appendChild(view);
  flush();
  wait(() => view.contentWindow);
  view.contentWindow.postMessage({ home, server });
  wait(() => R.view);
  const ext = document.createElement('appview');
  ext.addEventListener('apperror', (e) => { R.extError = e.detail; });
  ext.addEventListener('terminated', (e) => { R.extTerminated = e.detail; });
  ext.style.cssText = 'position: absolute; left: 0; top: 310px; width: 200px; height: 100px';
  ext.src = ${JSON.stringify(dirs.extview)};
  document.body.appendChild(ext);
  flush();
  wait(() => ext.contentWindow);
  ext.contentWindow.postMessage('go');
  wait(() => R.storage);
  R.hostStillClean = localStorage.getItem('hostSecret') === 'topsecret' && localStorage.getItem('viewKey') === null;
  // Its box is painted by now, and what the painter asked for on its way.
  for (let i = 0; i < 20; i++) { runFrames(1, { stepMs: 16 }); wallSleep(10); }
  console.log('RESULT:' + JSON.stringify(R));
`);
const env = { ...process.env, BRO_APP_HOME: dirs.apphome, HOME: dirs.home, USERPROFILE: dirs.home, TMP: dirs.tmp,
              TEMP: dirs.tmp, TMPDIR: dirs.tmp, APPDATA: dirs.appdata, XDG_DATA_HOME: dirs.appdata };
const child = cp.spawn(headless, ['--grant', 'net,files', dirs.page, script], { env, stdio: ['ignore', 'pipe', 'pipe'] });
let printed = '', exit = null;
child.stdout.on('data', (d) => { printed += d; });
child.stderr.on('data', (d) => { printed += d; });
child.on('exit', (code) => { exit = code; });
const ended = waitUntil(() => exit !== null, { timeoutMs: 90000, wallMs: 5 });
if (!ended) child.kill();
const result = () => printed.split(/\r?\n/).find((l) => l.includes('RESULT:'));
waitUntil(result, { timeoutMs: 5000 });
server.close();
assert(ended && result(), `the page reported (exit ${exit}): ${printed.slice(-2500)}`);
const line = result();
const R = JSON.parse(line.slice(line.indexOf('RESULT:') + 7));

// ---- what each reached ------------------------------------------------------------

// The page has both grants, so every probe can succeed.
assert(R.page, 'the page\'s own probe finished');
for (const [name, was] of Object.entries(R.page.images)) assert(was === 'loaded', `the page's ${name} loads (${was})`);
assert(R.page.workers.length === 2, 'the page\'s Worker and that one\'s reported');
for (const w of R.page.workers)
  assert(w.file === 'read' && w.net === 'status 200', `the page's Workers read and fetch (${JSON.stringify(w)})`);
for (const what of ['eager.png', 'lazy.png', 'css.png', 'worker-1', 'worker-0'])
  assert(hits.includes('/page-' + what), `the server was asked for the page's ${what} (${hits})`);

// The view has neither.
assert(R.view, 'the view\'s probe finished');
for (const name of ['eagerFile', 'lazyFile', 'eagerNet', 'lazyNet'])
  assert(R.view.images[name] === 'error', `the view's ${name} is refused (${R.view.images[name]})`);
assert(R.view.workers.length === 2, 'the view\'s Worker and that one\'s reported');
for (const w of R.view.workers) {
  assert(/EACCES.*Grants View.*files/.test(w.file), `the view's Workers may not read, by its own grants (${w.file})`);
  assert(/Grants View.*net/.test(w.net), `nor connect (${w.net})`);
}
assert(!hits.some((u) => u.startsWith('/view-')), `nothing of the view's reached the server (${hits})`);
assert(R.asked === 0, 'and nobody was asked for what it does not declare');
assert(R.storage && R.storage.sawHostLs === null && R.storage.sawHostIdb === false &&
       R.storage.ownOk === true && R.storage.workerIdbOk === true,
       `external <appview> storage is isolated from host and shared with its Worker (${JSON.stringify(R.storage)}, extError=${JSON.stringify(R.extError)}, extTerminated=${JSON.stringify(R.extTerminated)}, log=${printed.slice(-1500)})`);
assert(R.hostStillClean === true, 'host localStorage was untouched by <appview>');

fs.rmSync(scratch, { recursive: true, force: true });
console.log('test_appview_grants OK');
