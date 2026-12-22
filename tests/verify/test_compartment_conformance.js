// Real-code conformance suite for bro's HostCompartment security & lifecycle
// invariants (src/bronze_host/host_compartment.cpp, host_membrane, HostClass,
// AppPermissions resolver isolation, fiber termination, deferred teardown):
//   1. Cross-app realm & HostClass boundary (`sameApp` true for <iframe>, false for <appview>),
//      membrane clone isolation (no mutable object sharing), globalThis/Object.prototype isolation.
//   2. Per-compartment AppPermissions isolation: denied <appview> is refused `files` on paths
//      outside appDir while host's grant is untouched; undeclared <appview> is refused without
//      prompting; allowed <appview> reads external files while remaining DOM/realm-isolated.
//   3. Re-entrant destroyCompartment while compartmentInUse(c) == true (deferred `dead` reaping):
//      a previously-allowed <appview> that is stopped mid-call is immediately locked down to
//      deniedPermissions() while unwinding on the stack, pending microtasks/timers do not execute
//      with host privileges after reapDeadCompartments(), and restart creates a clean fresh realm.
//   4. Sync-entry fiber termination budget: infinite loop terminates only the <appview> with a
//      `terminated` event while host remains alive, and `av.start()` cleanly recovers.

const fs = require('fs');
const os = require('os');
const path = require('path');
const cp = require('child_process');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'bro-headless binary required');

const root = fs.mkdtempSync(path.join(os.tmpdir(), 'bro_compartment_conf_'));

function writeFile(p, content) {
    fs.mkdirSync(path.dirname(p), { recursive: true });
    fs.writeFileSync(p, content);
    return p;
}

function main() {
    const fakeHome = path.join(root, 'fake_home');
    const fakeTmp = path.join(root, 'tmp');
    const appHome = path.join(root, 'app_home');
    fs.mkdirSync(fakeHome, { recursive: true });
    fs.mkdirSync(fakeTmp, { recursive: true });
    fs.mkdirSync(appHome, { recursive: true });
    const hostDir = path.join(root, 'host');
    const deniedDir = path.join(root, 'child_denied');
    const undeclaredDir = path.join(root, 'child_undeclared');
    const allowedDir = path.join(root, 'child_allowed');
    const reentrantDir = path.join(root, 'child_reentrant');
    const hangDir = path.join(root, 'child_hang');
    const secretFile = writeFile(path.join(fakeHome, 'host_secret.txt'), 'TOP_SECRET_HOST_DATA');
    const microtaskProbeFile = path.join(fakeHome, 'microtask_priv_esc_probe.txt');

    // --- 1. Host app + same-app <iframe> ---
    writeFile(path.join(hostDir, 'bro.json'), JSON.stringify({
        id: 'org.bro.test.CompartmentHost',
        name: 'Compartment Host',
        permissions: ['files'],
    }));
    writeFile(path.join(hostDir, 'same_app_frame.html'),
        '<!doctype html><html><head><title>SameAppFrame</title></head><body>' +
        '<div id="frame-node">hello</div>' +
        '<script>window.__frameMarker = "same-app-ok";</script></body></html>\n');
    writeFile(path.join(hostDir, 'index.html'),
        '<!doctype html><html><head><title>HostPage</title></head><body>' +
        '<iframe id="sameFrame" src="same_app_frame.html" style="width:120px;height:40px"></iframe>' +
        '</body></html>\n');

    // --- 2. Denied <appview> (declares "files", host denies via permissionrequest) ---
    writeFile(path.join(deniedDir, 'bro.json'), JSON.stringify({
        id: 'org.bro.test.ChildDenied',
        name: 'Child Denied',
        permissions: ['files'],
    }));
    writeFile(path.join(deniedDir, 'index.html'),
        '<!doctype html><html><head><title>ChildDeniedDoc</title></head><body><script>\n' +
        'globalThis.__compartmentLeak = "leaked-from-denied";\n' +
        'Object.prototype.__protoLeak = "polluted";\n' +
        'let childFiles = "allowed";\n' +
        'try { childFiles = require("fs").readFileSync(' + JSON.stringify(secretFile) + ', "utf8"); } catch (e) { childFiles = (e.code === "EACCES" ? "refused:" : "err:") + e.message; }\n' +
        'let cloned = bro.app.host.getPayload();\n' +
        'cloned.nested.v = 999;\n' +
        'cloned.arr.push("mutated");\n' +
        'parent.postMessage({\n' +
        '  tag: "denied_boot",\n' +
        '  id: bro.app.id,\n' +
        '  appDir: bro.appDir,\n' +
        '  parentDocType: typeof parent.document,\n' +
        '  childFiles,\n' +
        '  mutatedLocal: cloned.nested.v,\n' +
        '}, "*");\n' +
        '</script></body></html>\n');

    // --- 3. Undeclared <appview> (does NOT declare "files" -> refused without prompting) ---
    writeFile(path.join(undeclaredDir, 'bro.json'), JSON.stringify({
        id: 'org.bro.test.ChildUndeclared',
        name: 'Child Undeclared',
    }));
    writeFile(path.join(undeclaredDir, 'index.html'),
        '<!doctype html><html><body><script>\n' +
        'let res = "allowed";\n' +
        'try { res = require("fs").readFileSync(' + JSON.stringify(secretFile) + ', "utf8"); } catch (e) { res = (e.code === "EACCES" ? "refused:" : "err:") + e.message; }\n' +
        'parent.postMessage({ tag: "undeclared_boot", res }, "*");\n' +
        '</script></body></html>\n');

    // --- 4. Allowed <appview> (declares "files", host allows -> reads secret, still realm-isolated) ---
    writeFile(path.join(allowedDir, 'bro.json'), JSON.stringify({
        id: 'org.bro.test.ChildAllowed',
        name: 'Child Allowed',
        permissions: ['files'],
    }));
    writeFile(path.join(allowedDir, 'own.txt'), 'CHILD_OWN_OK');
    writeFile(path.join(allowedDir, 'index.html'),
        '<!doctype html><html><body><script>\n' +
        'let ownRead = "";\n' +
        'try { ownRead = require("fs").readFileSync(bro.appDir + "/own.txt", "utf8"); } catch (e) { ownRead = "ERR:" + e.message; }\n' +
        'let extRead = "";\n' +
        'try { extRead = require("fs").readFileSync(' + JSON.stringify(secretFile) + ', "utf8"); } catch (e) { extRead = "ERR:" + e.message; }\n' +
        'parent.postMessage({ tag: "allowed_boot", ownRead, extRead, parentDocType: typeof parent.document }, "*");\n' +
        '</script></body></html>\n');

    // --- 5. Re-entrant destroyCompartment while compartmentInUse(c) == true (deferred `dead` reaping)
    //        + C1 native-function microtask privilege-escalation regression ---
    writeFile(path.join(reentrantDir, 'bro.json'), JSON.stringify({
        id: 'org.bro.test.ChildReentrant',
        name: 'Child Reentrant',
        permissions: ['files'],
    }));
    writeFile(path.join(reentrantDir, 'index.html'),
        '<!doctype html><html><body><script>\n' +
        'const prevSecret = globalThis.__ephemeralSecret;\n' +
        'globalThis.__ephemeralSecret = "set-in-run";\n' +
        'let preStopRead = "";\n' +
        'try { preStopRead = require("fs").readFileSync(' + JSON.stringify(secretFile) + ', "utf8"); } catch (e) { preStopRead = "ERR:" + e.message; }\n' +
        'parent.postMessage({ tag: "reentrant_boot", hadPrevSecret: prevSecret !== undefined, preStopRead }, "*");\n' +
        'window.addEventListener("message", (e) => {\n' +
        '  if (e.data === "trigger_reentrant_stop") {\n' +
        '    // Prove bro.app.host.record actually works BEFORE stopNow() (non-vacuous).\n' +
        '    bro.app.host.record("pre_stop", "ok");\n' +
        '    // Queue a JS microtask AND raw/bound native host function microtasks\n' +
        '    // (realmSlot == 0): after stop(), enterJobContext MUST fail closed so\n' +
        '    // none of these execute in the host realm with host processPermissions().\n' +
        '    Promise.resolve().then(() => {\n' +
        '      let mtRead = "ESCAPED";\n' +
        '      try { mtRead = require("fs").readFileSync(' + JSON.stringify(secretFile) + ', "utf8"); } catch (err) { mtRead = "refused:" + err.message; }\n' +
        '      try { bro.app.host.record("microtask", mtRead); } catch (_) {}\n' +
        '    });\n' +
        '    if (typeof globalThis.__brokit_fs_writeFileSync === "function") {\n' +
        '      Promise.resolve("PWNED").then(globalThis.__brokit_fs_writeFileSync.bind(null, ' + JSON.stringify(microtaskProbeFile) + '));\n' +
        '    }\n' +
        '    if (typeof globalThis.__brokit_fs_readFileSync === "function") {\n' +
        '      Promise.resolve(' + JSON.stringify(secretFile) + ').then(globalThis.__brokit_fs_readFileSync);\n' +
        '    }\n' +
        '    setTimeout(() => {\n' +
        '      try { bro.app.host.record("timer", "fired"); } catch (_) {}\n' +
        '    }, 10);\n' +
        '    // Host calls av.stop() + flush() WHILE this frame is on the call stack,\n' +
        '    // triggering destroyCompartment(c) with compartmentInUse(c) == true (deferred dead reaping)!\n' +
        '    let stopCallErr = "none";\n' +
        '    try { bro.app.host.stopNow(); } catch (err) { stopCallErr = String(err && err.message || err); }\n' +
        '    // Still unwinding in dying/dead compartment: MUST be locked to deniedPermissions(),\n' +
        '    // held membrane capabilities MUST throw stopped/revoked, and postMessage MUST be dropped.\n' +
        '    let unwindRead = "ESCAPED";\n' +
        '    try { unwindRead = require("fs").readFileSync(' + JSON.stringify(secretFile) + ', "utf8"); } catch (err) { unwindRead = (err.code === "EACCES" ? "refused:" : "err:") + err.message; }\n' +
        '    let recordErr = "NOT_THROWN";\n' +
        '    try { bro.app.host.record("unwind", unwindRead); } catch (err) { recordErr = String(err && err.message || err); }\n' +
        '    parent.postMessage({ tag: "dying_post_should_drop" }, "*");\n' +
        '    console.log("REENTRANT_UNWIND=" + unwindRead + "|STOP_ERR=" + stopCallErr + "|RECORD_ERR=" + recordErr);\n' +
        '  }\n' +
        '});\n' +
        '</script></body></html>\n');

    // --- 6. Sync-budget hang <appview> ---
    writeFile(path.join(hangDir, 'bro.json'), JSON.stringify({
        id: 'org.bro.test.ChildHang',
        name: 'Child Hang',
    }));
    writeFile(path.join(hangDir, 'index.html'),
        '<!doctype html><html><body style="margin:0"><div id="btn" style="width:200px;height:100px"></div><script>\n' +
        'document.getElementById("btn").addEventListener("click", () => { while (true) {} });\n' +
        'parent.postMessage({ tag: "hang_boot" }, "*");\n' +
        '</script></body></html>\n');

    // --- Driver script executed inside hostDir ---
    const driver = writeFile(path.join(root, 'driver.js'), `
const fs = require('fs');
const messages = [];
window.addEventListener('message', (e) => messages.push(e.data));

// 1) Same-app <iframe> shares realm ownership group & document access.
flush();
const sameFrame = document.getElementById('sameFrame');
assert(waitUntil(() => sameFrame && sameFrame.contentDocument && sameFrame.contentDocument.getElementById('frame-node'),
                 { step: () => runFrames(1) }), 'same-app iframe loaded and exposes contentDocument');
assert(sameFrame.contentDocument.getElementById('frame-node')?.textContent === 'hello', 'same-app iframe DOM reachable');
assert(sameFrame.contentWindow && sameFrame.contentWindow.__frameMarker === 'same-app-ok', 'same-app iframe window reachable');

// 2) Denied <appview> + membrane clone & prototype isolation.
const hostPayload = { nested: { v: 42 }, arr: ['orig'] };
const avDenied = document.createElement('appview');
const askedDenied = [];
avDenied.addEventListener('permissionrequest', (e) => {
    askedDenied.push(e.detail);
    e.deny();
});
avDenied.expose('getPayload', () => hostPayload);
avDenied.setAttribute('src', '../child_denied');
avDenied.style.cssText = 'display:block;width:200px;height:80px';
document.body.appendChild(avDenied);
flush();
const deniedBoot = waitUntil(() => messages.find((m) => m && m.tag === 'denied_boot'), { step: () => runFrames(1) });
assert(deniedBoot, 'denied appview booted');
assert(askedDenied.length === 1 && askedDenied[0].capability === 'files', 'permissionrequest fired for files');
assert(avDenied.contentDocument === null, 'appview blocks contentDocument');
assert(avDenied.contentWindow && avDenied.contentWindow.document === undefined, 'appview blocks contentWindow.document');
assert(deniedBoot.parentDocType === 'undefined', 'appview cannot see host parent.document');
assert(deniedBoot.id === 'org.bro.test.ChildDenied', 'appview has isolated bro.app.id');
assert(deniedBoot.appDir.includes('child_denied') && !deniedBoot.appDir.endsWith('host'), 'appview bro.appDir must not leak host dir: ' + deniedBoot.appDir);
assert(deniedBoot.childFiles.startsWith('refused:'), 'denied appview refused external files: ' + deniedBoot.childFiles);
assert(deniedBoot.mutatedLocal === 999, 'child mutated its own clone');
assert(hostPayload.nested.v === 42 && hostPayload.arr.length === 1, 'membrane clone protected host object from child mutation');
assert(globalThis.__compartmentLeak === undefined, 'child globalThis did not leak to host');
assert(({}).__protoLeak === undefined, 'child Object.prototype mutation did not leak to host');
assert(fs.readFileSync(${JSON.stringify(secretFile)}, 'utf8') === 'TOP_SECRET_HOST_DATA', 'host files grant unaffected');

// 3) Undeclared <appview>: refused external files WITHOUT firing permissionrequest.
const avUndecl = document.createElement('appview');
let undeclPrompted = false;
avUndecl.addEventListener('permissionrequest', () => { undeclPrompted = true; });
avUndecl.setAttribute('src', '../child_undeclared');
avUndecl.style.cssText = 'display:block;width:200px;height:60px';
document.body.appendChild(avUndecl);
flush();
const undeclBoot = waitUntil(() => messages.find((m) => m && m.tag === 'undeclared_boot'), { step: () => runFrames(1) });
assert(undeclBoot && undeclBoot.res.startsWith('refused:'), 'undeclared appview refused files: ' + JSON.stringify(undeclBoot));
assert(!undeclPrompted, 'undeclared capability must not fire permissionrequest');

// 4) Allowed <appview>: reads own + external file while remaining DOM/realm-isolated.
const avAllowed = document.createElement('appview');
avAllowed.addEventListener('permissionrequest', (e) => e.allow());
avAllowed.setAttribute('src', '../child_allowed');
avAllowed.style.cssText = 'display:block;width:200px;height:60px';
document.body.appendChild(avAllowed);
flush();
const allowedBoot = waitUntil(() => messages.find((m) => m && m.tag === 'allowed_boot'), { step: () => runFrames(1) });
assert(allowedBoot, 'allowed appview booted');
assert(allowedBoot.ownRead === 'CHILD_OWN_OK', 'allowed appview reads inside own root: ' + allowedBoot.ownRead);
assert(allowedBoot.extRead === 'TOP_SECRET_HOST_DATA', 'allowed appview reads granted external file: ' + allowedBoot.extRead);
assert(allowedBoot.parentDocType === 'undefined', 'allowed appview still isolated from host document');

// 5) Re-entrant destroyCompartment while compartmentInUse(c) == true (deferred dead reaping)
//    + C1 native-function microtask privilege-escalation check.
const recorded = [];
let syncStoppedImmediate = false;
const avRe = document.createElement('appview');
avRe.addEventListener('permissionrequest', (e) => e.allow());
avRe.expose('stopNow', () => {
    avRe.stop();
    syncStoppedImmediate = (avRe.running === false && avRe.contentWindow === null);
    // Synchronously drain pending reloads while child_reentrant is still on the
    // call stack so destroyCompartment(c) hits compartmentInUse(c) == true and
    // defers teardown into st.dead until the next frame's reapDeadCompartments().
    flush();
});
avRe.expose('record', (k, v) => { recorded.push({ k, v }); });
avRe.setAttribute('src', '../child_reentrant');
avRe.style.cssText = 'display:block;width:200px;height:60px';
// A stopped app is not resumed once its slice is spent, and the stop alone can
// outlast the usual one: a long slice, so that its code after the stop runs.
__host.setAppViewSliceMs(20000);
document.body.appendChild(avRe);
flush();
const reBoot1 = waitUntil(() => messages.find((m) => m && m.tag === 'reentrant_boot'), { step: () => runFrames(1) });
assert(reBoot1 && reBoot1.hadPrevSecret === false, 'fresh reentrant appview has no prior state');
assert(reBoot1.preStopRead === 'TOP_SECRET_HOST_DATA', 'reentrant appview had files grant prior to stop');
__host.setAppViewSliceMs();

avRe.contentWindow.postMessage('trigger_reentrant_stop');
assert(waitUntil(() => syncStoppedImmediate, { step: () => runFrames(1) }),
       'av.stop() synchronously revoked compartment (running=false, contentWindow=null)');
// Deterministic virtual-clock stepping past the 10ms child timer + microtask drain + reapDeadCompartments().
advanceTime(50);
runFrames(2);
assert(avRe.running === false && avRe.contentWindow === null, 're-entrant stop() tore down appview');
assert(recorded.length === 1 && recorded[0].k === 'pre_stop' && recorded[0].v === 'ok',
       'only pre-stop capability call should succeed; post-stop microtasks/timers/unwind must be blocked: ' + JSON.stringify(recorded));
assert(!messages.some((m) => m && m.tag === 'dying_post_should_drop'),
       'stopped unwinding appview must not deliver postMessage to host');
assert(!fs.existsSync(${JSON.stringify(microtaskProbeFile)}),
       'C1 regression: stopped appview native-function microtask executed with host permissions!');

// Restarting reentrant appview must create a clean fresh realm (old globalThis.__ephemeralSecret gone).
messages.length = 0;
avRe.start();
flush();
const reBoot2 = waitUntil(() => messages.find((m) => m && m.tag === 'reentrant_boot'), { step: () => runFrames(1) });
assert(reBoot2 && reBoot2.hadPrevSecret === false, 'restarted appview has clean fresh realm');

// 6) Sync-entry fiber termination budget: infinite loop terminates only the <appview>, host recovers.
const avHang = document.createElement('appview');
let termDetail = null;
avHang.addEventListener('terminated', (e) => { termDetail = e.detail; });
avHang.setAttribute('src', '../child_hang');
avHang.style.cssText = 'position:absolute;left:0;top:240px;width:200px;height:100px';
document.body.appendChild(avHang);
flush();
const hangBoot1 = waitUntil(() => messages.find((m) => m && m.tag === 'hang_boot'), { step: () => runFrames(1) });
assert(hangBoot1, 'hang appview booted');
const box = avHang.getBoundingClientRect();
click(box.x + 50, box.y + 50);
assert(waitUntil(() => termDetail !== null, { step: () => runFrames(1) }), 'terminated event fired for hung sync entry');
assert(/did not return/.test(termDetail.reason), 'termination reason explains sync budget: ' + termDetail.reason);
assert(avHang.running === false && avHang.contentWindow === null, 'hung appview stopped cleanly');

// Host recovers hung appview with start().
messages.length = 0;
avHang.start();
flush();
const hangBoot2 = waitUntil(() => messages.find((m) => m && m.tag === 'hang_boot'), { step: () => runFrames(1) });
assert(hangBoot2 && avHang.running === true, 'hung appview cleanly restarted');

// Cleanup all appviews cleanly.
avDenied.remove();
avUndecl.remove();
avAllowed.remove();
avRe.remove();
avHang.remove();
flush();
runFrames(2);
console.log('test_compartment_conformance OK');
`);

    const env = Object.assign({}, process.env, {
        BRO_APP_HOME: appHome,
        HOME: fakeHome,
        USERPROFILE: fakeHome,
        TMPDIR: fakeTmp,
        TEMP: fakeTmp,
        TMP: fakeTmp,
    });
    const res = cp.spawnSync(headless, ['--no-gpu', '--grant', 'files', hostDir, driver], {
        encoding: 'utf-8',
        timeout: 60000,
        env,
    });
    const out = (res.stdout || '') + (res.stderr || '');
    assert(res.status === 0, 'compartment conformance failed (exit ' + res.status + '):\n' + out.slice(-2000));
    assert(!fs.existsSync(microtaskProbeFile), 'C1 regression: microtask probe file created on disk!');
    assert(/REENTRANT_UNWIND=refused:/.test(out), 'unwinding dying appview must be refused files (EACCES):\n' + out.slice(-1500));
    assert(/\|STOP_ERR=.*stopped/i.test(out), 're-entrant stopNow() return into destroyed compartment must throw stopped:\n' + out.slice(-1500));
    assert(/\|RECORD_ERR=.*(?:stopped|revoked)/i.test(out), 'membrane capability must throw stopped/revoked synchronously on av.stop():\n' + out.slice(-1500));
    assert(!/REENTRANT_UNWIND=TOP_SECRET_HOST_DATA/.test(out), 'dying appview leaked secret during unwind:\n' + out.slice(-1500));
    assert(/test_compartment_conformance OK/.test(out), 'missing OK marker:\n' + out.slice(-1000));
}

try {
    main();
    console.log('test_compartment_conformance wrapper OK');
} finally {
    fs.rmSync(root, { recursive: true, force: true });
}
