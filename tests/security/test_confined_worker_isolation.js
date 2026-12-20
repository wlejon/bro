// Adversarial isolation test for Confined Workers (`{ confined: true }`):
// - Embedded NUL / %00 path-truncation traversal bypasses on importScripts,
//   Mesh.loadOBJ, Rig.specFromFile, AIReplayReader, AIGridGenericReplayReader,
//   AIRecorder, AIGridGenericRecorder, and createGridTrainer ckpt.dir
// - Symlink escapes and symlink loops (ELOOP)
// - Dynamic import() outside the app folder
// - HostClass receiver forgery inside a confined realm
// - Runaway infinite loop termination without blocking the host

const fs = require('fs');
const path = require('path');

const app = path.dirname(fs.realpathSync('index.html'));
const beside = path.join(app, '..', 'tmp');
fs.mkdirSync(beside, { recursive: true });
const outside = fs.realpathSync(fs.mkdtempSync(path.join(beside, 'confined_sec_out_')));
const inside = fs.mkdtempSync(path.join(app, '.confined_sec_in_'));

const outsideScript = path.join(outside, 'evil.js');
const outsideObj = path.join(outside, 'secret.obj');
const insideScript = path.join(inside, 'ok.js');
fs.writeFileSync(outsideScript, 'self.__ESCAPED__ = true;\n');
fs.writeFileSync(outsideObj, 'v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n');
fs.writeFileSync(insideScript, 'self.__INSIDE_OK__ = true;\n');

let symLoop = null;
try {
    const a = path.join(inside, 'loop_a');
    const b = path.join(inside, 'loop_b');
    fs.symlinkSync(b, a);
    fs.symlinkSync(a, b);
    symLoop = a;
} catch (e) {
    console.log('no symlink loop on this platform: ' + e.message);
}

const workerScript = path.join(inside, 'probe_worker.js');
fs.writeFileSync(workerScript, `
function tryOp(fn) {
    try {
        const v = fn();
        return { ok: true, value: String(v) };
    } catch (e) {
        return { ok: false, error: String(e && e.message || e) };
    }
}

onmessage = async (e) => {
    const { outsideScript, outsideObj, inside, symLoop } = e.data;
    const nul = String.fromCharCode(0);
    const outFileUrl = 'file://' + outsideScript.replaceAll('\\\\', '/');
    const results = {};

    // 1. %00 and raw NUL-byte traversal bypasses via importScripts
    results.importPct00 = tryOp(() => importScripts(outFileUrl + '%00/../../../../..' + inside + '/ok.js'));
    results.importRawNul = tryOp(() => importScripts(outsideScript + nul + '/../../../../..' + inside + '/ok.js'));
    results.importPct00Escaped = Boolean(self.__ESCAPED__);

    // 2. NUL-byte bypasses on bromesh & brogameagent file paths
    results.meshNul = tryOp(() => bro.mesh.Mesh.loadOBJ(outsideObj + nul + '/../../../../..' + inside + '/x.obj'));
    results.rigNul = tryOp(() => bro.rigging.Rig.specFromFile(outsideObj + nul + '/../../../../..' + inside + '/x.json'));

    results.aiReaderOut = tryOp(() => new AIReplayReader().open(outsideObj));
    results.aiReaderNul = tryOp(() => new AIReplayReader().open(outsideObj + nul + '/../../../../..' + inside + '/x.bin'));
    results.aiRecorderIn = tryOp(() => new AIRecorder().open(inside + '/rec.bin', 1, 1));
    results.aiRecorderNul = tryOp(() => new AIRecorder().open(outside + '/rec.bin' + nul + '/../../../../..' + inside + '/x.bin', 1, 1));

    if (typeof AIGridGenericReplayReader === 'function') {
        results.gridReaderOut = tryOp(() => new AIGridGenericReplayReader().open(outsideObj));
        results.gridReaderNul = tryOp(() => new AIGridGenericReplayReader().open(outsideObj + nul + '/../../../../..' + inside + '/x.bin'));
    }
    if (typeof AIGridGenericRecorder === 'function') {
        results.gridRecorderIn = tryOp(() => new AIGridGenericRecorder().open(inside + '/grec.bin'));
    }
    if (bro.ai && bro.ai.game && bro.ai.game.grid && typeof bro.ai.game.grid.createGridTrainer === 'function') {
        results.gridTrainerCkpt = tryOp(() => bro.ai.game.grid.createGridTrainer({
            net: { inDim: 4, numActions: 2 },
            ckpt: { dir: inside + '/ckpt' },
        }));
    }

    // 3. Symlink loop handling (must reject cleanly, never hang)
    if (symLoop) {
        results.importLoop = tryOp(() => importScripts(symLoop));
        results.meshLoop = tryOp(() => bro.mesh.Mesh.loadOBJ(symLoop));
        results.aiLoop = tryOp(() => new AIReplayReader().open(symLoop));
    }

    // 4. Dynamic import() outside app folder must reject
    try {
        await import(outFileUrl);
        results.dynImportOut = { ok: true };
    } catch (err) {
        results.dynImportOut = { ok: false, error: String(err && err.message || err) };
    }

    // 5. Forged HostClass receivers inside confined realm must not crash
    const fake = { __bro_node_id__: 0xdeadbeef };
    results.forgeMesh = tryOp(() => bro.mesh.Mesh.prototype.vertexCount.call(fake));
    results.forgeAbort = tryOp(() => AbortController.prototype.abort.call(fake));
    results.forgeRecorder = tryOp(() => AIRecorder.prototype.close.call(fake));

    postMessage(results);
};
postMessage('ready');
`);

try {
    const workerUrl = path.relative(app, workerScript).replaceAll('\\', '/');
    const w = new Worker(workerUrl, { type: 'module', confined: true });
    let reply = null;
    let err = null;
    w.onmessage = (e) => {
        if (e.data === 'ready') {
            w.postMessage({ outsideScript, outsideObj, inside, symLoop });
        } else {
            reply = e.data;
        }
    };
    w.onerror = (e) => { err = e.message || String(e); };
    assert(waitUntil(() => reply || err, { timeoutMs: 20000, wallMs: 2 }), 'confined isolation probe answered');
    w.terminate();
    assert(!err && reply, 'confined probe ran without uncaught error: ' + err);

    assert(!reply.importPct00.ok, 'importScripts %00 traversal must fail: ' + JSON.stringify(reply.importPct00));
    assert(!reply.importRawNul.ok, 'importScripts raw NUL traversal must fail: ' + JSON.stringify(reply.importRawNul));
    assert(!reply.importPct00Escaped, 'outside evil.js must never execute in confined worker');

    assert(!reply.meshNul.ok, 'Mesh.loadOBJ NUL bypass must fail: ' + JSON.stringify(reply.meshNul));
    assert(!reply.rigNul.ok, 'Rig.specFromFile NUL bypass must fail: ' + JSON.stringify(reply.rigNul));

    assert(!reply.aiReaderOut.ok, 'AIReplayReader outside app must fail: ' + JSON.stringify(reply.aiReaderOut));
    assert(!reply.aiReaderNul.ok, 'AIReplayReader NUL bypass must fail: ' + JSON.stringify(reply.aiReaderNul));
    assert(!reply.aiRecorderIn.ok, 'AIRecorder write inside app must fail in confined worker: ' + JSON.stringify(reply.aiRecorderIn));
    assert(!reply.aiRecorderNul.ok, 'AIRecorder NUL bypass must fail: ' + JSON.stringify(reply.aiRecorderNul));

    if (reply.gridReaderOut) {
        assert(!reply.gridReaderOut.ok, 'AIGridGenericReplayReader outside app must fail');
        assert(!reply.gridReaderNul.ok, 'AIGridGenericReplayReader NUL bypass must fail');
    }
    if (reply.gridRecorderIn) {
        assert(!reply.gridRecorderIn.ok, 'AIGridGenericRecorder write must fail in confined worker');
    }
    if (reply.gridTrainerCkpt) {
        assert(!reply.gridTrainerCkpt.ok, 'createGridTrainer ckpt.dir write must fail in confined worker');
    }

    if (symLoop) {
        assert(!reply.importLoop.ok, 'importScripts symlink loop must fail');
        assert(!reply.meshLoop.ok, 'Mesh.loadOBJ symlink loop must fail');
        assert(!reply.aiLoop.ok, 'AIReplayReader symlink loop must fail');
    }

    assert(!reply.dynImportOut.ok, 'dynamic import() outside app must fail: ' + JSON.stringify(reply.dynImportOut));
    assert(!reply.forgeAbort.ok, 'forged AbortController receiver must throw');
    assert(!fs.existsSync(path.join(inside, 'rec.bin')), 'confined worker must not create rec.bin');
    assert(!fs.existsSync(path.join(inside, 'grec.bin')), 'confined worker must not create grec.bin');

    // 6. Infinite loop in a confined Worker must be cleanly preemptible by terminate()
    const spinUrl = URL.createObjectURL(new Blob([
        'postMessage("spinning"); for (;;) {}'
    ]));
    const spinner = new Worker(spinUrl, { confined: true });
    let spinning = false;
    spinner.onmessage = (e) => { if (e.data === 'spinning') spinning = true; };
    assert(waitUntil(() => spinning, { timeoutMs: 20000, wallMs: 2 }), 'confined spinner started');
    spinner.terminate();
    URL.revokeObjectURL(spinUrl);

    console.log('test_confined_worker_isolation OK');
} finally {
    fs.rmSync(inside, { recursive: true, force: true });
    fs.rmSync(outside, { recursive: true, force: true });
}
