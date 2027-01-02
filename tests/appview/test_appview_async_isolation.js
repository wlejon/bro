// An <appview> compartment's AsyncLocalStorage frames must be isolated from
// the host app's (and from every other compartment's) even though bro runs
// both on the same thread with a single set of brokit job-context hooks.

const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary to run the page');

const scratch = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'bro_view_async_'))).replace(/\\/g, '/');
try {
  const pageDir = scratch + '/page';
  const viewDir = scratch + '/view';
  fs.mkdirSync(pageDir, { recursive: true });
  fs.mkdirSync(viewDir, { recursive: true });

  fs.writeFileSync(pageDir + '/bro.json', JSON.stringify({ name: 'Async Host', entry: 'index.html' }));
  fs.writeFileSync(pageDir + '/index.html', '<!doctype html><html><body></body></html>');

  fs.writeFileSync(viewDir + '/bro.json', JSON.stringify({ name: 'Async View', entry: 'index.html' }));
  fs.writeFileSync(viewDir + '/index.html', `<!doctype html><html><body><script>
    addEventListener('message', async (e) => {
      if (e.data !== 'probe') return;
      const { AsyncLocalStorage } = require('node:async_hooks');
      const out = {
        initialFrame: globalThis.__brokit_async_frame(),
        swaps: [],
        ownBeforeAwait: null,
        ownAfterAwait: null,
        ownAfterRun: null,
        frameDuringOwn: false,
        swapsDuringOwn: [],
      };
      for (let id = 1; id <= 10; id++) {
        out.swaps.push(globalThis.__brokit_async_swap(id));
      }
      const als = new AsyncLocalStorage();
      await als.run('child-store', async () => {
        out.ownBeforeAwait = als.getStore();
        const cur = globalThis.__brokit_async_frame();
        out.frameDuringOwn = !!cur;
        // Host has live frames 1 and 2 (nested hostAls.run); child has its own frame 1.
        // Skip only child's own current id so id=2 (live in host) is actively probed.
        for (let id = 1; id <= 10; id++) {
          if (cur && cur.id === id) continue;
          out.swapsDuringOwn.push(globalThis.__brokit_async_swap(id));
        }
        await Promise.resolve();
        await new Promise((r) => setTimeout(r, 5));
        out.ownAfterAwait = als.getStore();
      });
      out.ownAfterRun = als.getStore();
      parent.postMessage({ asyncProbe: out }, '*');
    });
  </script></body></html>`);

  const script = scratch + '/page_script.js';
  fs.writeFileSync(script, `
    const wait = (pred, label) => {
      const ok = waitUntil(pred, { step: () => runFrames(1, { stepMs: 16 }), wallMs: 5 });
      if (!ok) throw new Error('timed out waiting for: ' + label);
      return ok;
    };
    const { AsyncLocalStorage } = require('node:async_hooks');
    const hostAls = new AsyncLocalStorage();
    const R = { hostBefore: null, hostDuring: null, hostAfterStop: null, child: null, err: null, hasStop: false };

    addEventListener('message', (e) => {
      if (e.data && e.data.asyncProbe) R.child = e.data.asyncProbe;
    });

    const view = document.createElement('appview');
    view.addEventListener('apperror', (e) => { R.err = e.detail; });
    view.style.cssText = 'position: absolute; left: 0; top: 0; width: 200px; height: 100px';
    view.src = ${JSON.stringify(viewDir)};

    // Nested runs create live host frame IDs 1 and 2 so child's swapsDuringOwn probes a live host ID.
    hostAls.run({ secret: 'outer-token' }, () => {
      hostAls.run({ secret: 'host-token' }, () => {
        R.hostBefore = hostAls.getStore() && hostAls.getStore().secret;
        document.body.appendChild(view);
        flush();
        wait(() => view.contentWindow, 'view.contentWindow');
        view.contentWindow.postMessage('probe');
        wait(() => R.child || R.err, 'asyncProbe message');
        R.hostDuring = hostAls.getStore() && hostAls.getStore().secret;
        R.hasStop = typeof view.stop === 'function';
        view.stop();
        runFrames(2, { stepMs: 16 });
        R.hostAfterStop = hostAls.getStore() && hostAls.getStore().secret;
      });
    });

    console.log('RESULT:' + JSON.stringify(R));
  `);

  const child = cp.spawn(headless, ['--no-gpu', pageDir, script], { stdio: ['ignore', 'pipe', 'pipe'] });
  let printed = '', exited = false, exitCode = null, exitSignal = null;
  child.stdout.on('data', (d) => { printed += d; });
  child.stderr.on('data', (d) => { printed += d; });
  child.on('exit', (code, sig) => { exited = true; exitCode = code; exitSignal = sig; });
  const ended = waitUntil(() => exited, { timeoutMs: 60000, wallMs: 5 });
  if (!ended) child.kill();
  const resultLine = () => printed.split(/\r?\n/).find((l) => l.includes('RESULT:'));
  waitUntil(resultLine, { timeoutMs: 5000 });
  assert(ended && exitCode === 0 && !exitSignal && resultLine(),
         `page exited cleanly (ended=${ended}, code=${exitCode}, signal=${exitSignal}): ${printed.slice(-2000)}`);
  const R = JSON.parse(resultLine().slice(resultLine().indexOf('RESULT:') + 7));

  assert(R.err === null, `no appview error (${JSON.stringify(R.err)})`);
  assert(R.hasStop === true, 'appview.stop exists');
  assert(R.child, `child reported async probe (${printed.slice(-1500)})`);
  assert(R.child.initialFrame === undefined, `appview saw no host frame (${JSON.stringify(R.child.initialFrame)})`);
  assert(R.child.swaps.every((v) => v === -1), `appview could not swap to host frames (${JSON.stringify(R.child.swaps)})`);
  assert(R.child.frameDuringOwn === true, 'appview saw its own frame during run');
  assert(R.child.swapsDuringOwn.length === 9 && R.child.swapsDuringOwn.every((v) => v === -1),
         `appview could not swap to live host frames while running (${JSON.stringify(R.child.swapsDuringOwn)})`);
  assert(R.child.ownBeforeAwait === 'child-store', `appview ALS before await (${R.child.ownBeforeAwait})`);
  assert(R.child.ownAfterAwait === 'child-store', `appview ALS after await (${R.child.ownAfterAwait})`);
  assert(R.child.ownAfterRun === undefined, `appview ALS outside run (${R.child.ownAfterRun})`);
  assert(R.hostBefore === 'host-token', `host ALS before (${R.hostBefore})`);
  assert(R.hostDuring === 'host-token', `host ALS during (${R.hostDuring})`);
  assert(R.hostAfterStop === 'host-token', `host ALS after stop (${R.hostAfterStop})`);

  console.log('test_appview_async_isolation OK');
} finally {
  fs.rmSync(scratch, { recursive: true, force: true });
}
