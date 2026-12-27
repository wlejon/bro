// The natives each capability gates refuse without it (docs/apps.md,
// Permissions): processes (child_process, bro.app.spawn, <terminal>), the
// network (fetch, net, http's listen, WebSocket, bro.models' downloads), the
// microphone (bro.mic, getUserMedia) and bro.sys's members, each a stub
// until its own capability is granted. The same probes then run granted.
//
// Each run is a child bro-headless of an app declaring nothing, with its own
// BRO_APP_HOME (and so its own grant store); grants come from --grant.

const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary to run the fixtures');

const scratch = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'bro_perm_gates_')));
const app = path.join(scratch, 'gatesapp');
fs.mkdirSync(app, { recursive: true });
fs.writeFileSync(path.join(app, 'bro.json'), JSON.stringify({ id: 'org.bro.test.PermGates', name: 'Gates' }));
fs.writeFileSync(path.join(app, 'index.html'), '<!DOCTYPE html><html><body>gates</body></html>');

let scriptN = 0;
function run(body, args) {
    const script = path.join(scratch, 'script' + (scriptN++) + '.js');
    const prelude =
        'const R = {};\n' +
        'const attempt = (key, fn) => { try { const v = fn(); R[key] = "ok"; return v; } catch (e) { R[key] = String(e.message); } };\n' +
        'let pending = 0;\n' +
        'const settle = (key, p) => { pending++; p.then(() => { R[key] = "ok"; }, (e) => { R[key] = String(e && e.message); })\n' +
        '    .then(() => { pending--; }); };\n' +
        // Until every promise probe has settled (a granted one may wait on a real socket).
        'const pump = () => { advanceTime(25); waitUntil(() => pending === 0, { stepMs: 25 }); };\n';
    fs.writeFileSync(script, prelude + body + '\nconsole.log("RESULT:" + JSON.stringify(R));\n');
    const env = { ...process.env, BRO_APP_HOME: path.join(scratch, 'home' + scriptN) };
    const r = cp.spawnSync(headless, (args || []).concat([app, script]), { env, encoding: 'utf8', timeout: 90000 });
    const out = (r.stdout || '') + (r.stderr || '');
    const line = out.split(/\r?\n/).find((l) => l.indexOf('RESULT:') >= 0);
    assert(line, 'the probe printed a result, got: ' + out.slice(-2000));
    return JSON.parse(line.slice(line.indexOf('RESULT:') + 7));
}
const refused = (msg, cap) => typeof msg === 'string' && msg !== 'ok' && msg.indexOf('(' + cap + ')') >= 0;

// ---- processes ----------------------------------------------------------------------
const spawnProbe =
    'const cpm = require("child_process");\n' +
    'attempt("spawnSync", () => { const r = cpm.spawnSync(' +
        (process.platform === 'win32' ? '"cmd", ["/c", "exit"]' : '"true", []') + '); if (r.error) throw r.error; });\n' +
    'attempt("execSync", () => cpm.execSync(' + (process.platform === 'win32' ? '"cmd /c exit"' : '"true"') + '));\n' +
    'settle("appSpawn", Promise.resolve().then(() => bro.app.spawn([])));\n' +
    'if (bro.terminal && bro.terminal.available) {\n' +
    '    const t = document.createElement("terminal"); document.body.appendChild(t); flush();\n' +
    '    attempt("terminal", () => { t.spawn({}); t.kill && t.kill(); });\n' +
    '} else R.terminal = "compiled out";\n' +
    'pump();\n';
{
    const r = run(spawnProbe);
    for (const k of ['spawnSync', 'execSync', 'appSpawn']) assert(refused(r[k], 'spawn'), k + ' refused without spawn: ' + r[k]);
    if (r.terminal !== 'compiled out') assert(refused(r.terminal, 'spawn'), '<terminal> spawn refused without spawn: ' + r.terminal);
    const g = run(spawnProbe, ['--grant', 'spawn']);
    for (const k of ['spawnSync', 'execSync', 'appSpawn']) assert(g[k] === 'ok', k + ' runs with spawn: ' + g[k]);
    if (g.terminal !== 'compiled out') assert(g.terminal === 'ok', '<terminal> spawns with spawn: ' + g.terminal);
}

// ---- network ------------------------------------------------------------------------
// Nothing listens on these: granted, each fails to connect, but not for want
// of the capability. Local URLs (file:, data:, the app's own) never need it.
const netProbe =
    'settle("fetch", fetch("http://127.0.0.1:9/x"));\n' +
    'settle("fetchData", fetch("data:text/plain,hi").then((r) => r.text()));\n' +
    'attempt("netConnect", () => { const s = require("net").connect(9, "127.0.0.1"); s.on("error", () => {}); });\n' +
    'attempt("listen", () => { const srv = require("http").createServer(() => {}); srv.listen(0, "127.0.0.1"); srv.close(); });\n' +
    'attempt("ws", () => { const w = new WebSocket("ws://127.0.0.1:9/"); w.onerror = () => {}; });\n' +
    'settle("models", bro.models.available("org.bro.test/none"));\n' +
    'pump();\n';
{
    const r = run(netProbe);
    for (const k of ['fetch', 'netConnect', 'listen', 'ws', 'models']) assert(refused(r[k], 'net'), k + ' refused without net: ' + r[k]);
    assert(r.fetchData === 'ok', 'a data: URL needs no net: ' + r.fetchData);
    const g = run(netProbe, ['--grant', 'net']);
    for (const k of ['fetch', 'netConnect', 'listen', 'ws', 'models']) {
        assert(!refused(g[k], 'net'), k + ' is not refused for net once granted: ' + g[k]);
    }
}

// ---- microphone -----------------------------------------------------------------------
const micProbe =
    'if (bro.mic && bro.mic.available !== false) attempt("mic", () => { const s = bro.mic.start({ live: false }); s && s.stop && s.stop(); });\n' +
    'else R.mic = "compiled out";\n' +
    'if (navigator.mediaDevices && navigator.mediaDevices.getUserMedia) settle("gum", navigator.mediaDevices.getUserMedia({ audio: true }));\n' +
    'else R.gum = "compiled out";\n' +
    'pump();\n';
{
    const r = run(micProbe);
    if (r.mic !== 'compiled out') assert(refused(r.mic, 'mic'), 'bro.mic.start refused without mic: ' + r.mic);
    if (r.gum !== 'compiled out') assert(refused(r.gum, 'mic'), 'getUserMedia refused without mic: ' + r.gum);
    const g = run(micProbe, ['--grant', 'mic']);
    if (g.mic !== 'compiled out') assert(!refused(g.mic, 'mic'), 'bro.mic.start not refused with mic: ' + g.mic);
    if (g.gum !== 'compiled out') assert(!refused(g.gum, 'mic'), 'getUserMedia not refused with mic: ' + g.gum);
}

// ---- camera ---------------------------------------------------------------------------
// (A camera that is not plugged in, so none is switched on.)
const cameraProbe =
    'settle("open", bro.camera.open({ id: "no such camera" }));\n' +
    'settle("modes", bro.camera.modes("no such camera"));\n' +
    'attempt("fed", () => { const c = bro.camera.virtual(); c.feed(new Uint8Array(4), 1, 1); c.close(); });\n' +
    'pump();\n';
{
    const r = run(cameraProbe);
    assert(refused(r.open, 'camera'), 'bro.camera.open refused without camera: ' + r.open);
    assert(refused(r.modes, 'camera'), 'and bro.camera.modes: ' + r.modes);
    assert(r.fed === 'ok', 'a camera the app feeds needs nothing: ' + r.fed);
    const g = run(cameraProbe, ['--grant', 'camera']);
    assert(!refused(g.open, 'camera') && !refused(g.modes, 'camera'), 'not refused with camera: ' + g.open);
}

// ---- bro.displays and bro.remote gated by capability ---------------------------------
const displaysProbe =
    'R.dispAvail = bro.displays.available;\n' +
    'attempt("getSnapshot", () => bro.displays.getSnapshot());\n';
{
    const r = run(displaysProbe);
    assert(r.dispAvail === false, 'bro.displays unavailable without grant');
    assert(refused(r.getSnapshot, 'displays'), 'bro.displays.getSnapshot refused without displays: ' + r.getSnapshot);
    const g = run(displaysProbe, ['--grant', 'displays']);
    assert(g.dispAvail === true, 'bro.displays live with grant');
    assert(!refused(g.getSnapshot, 'displays'), 'bro.displays.getSnapshot not refused with displays: ' + g.getSnapshot);
}

const remoteProbe =
    'R.remOut = !!(bro.remote.available === false && /only available on Linux and Windows/.test(String(bro.remote.reason)));\n' +
    'if (!R.remOut) {\n' +
    '    R.remAvail = bro.remote.available;\n' +
    '    attempt("status", () => bro.remote.status());\n' +
    '}\n';
{
    const r = run(remoteProbe);
    if (!r.remOut) {
        assert(r.remAvail === false, 'bro.remote unavailable without grant');
        assert(refused(r.status, 'remote'), 'bro.remote.status refused without remote: ' + r.status);
    }
    // Letting others see this computer and seeing another are two capabilities.
    const both = 'attempt("connect", () => bro.remote.connect({ socket: "no-such-socket", audio: false }).close());\n' + remoteProbe;
    const host = run(both, ['--grant', 'remote']), view = run(both, ['--grant', 'remote.view']);
    if (!host.remOut) {
        assert(!refused(host.status, 'remote') && refused(host.connect, 'remote.view'), 'remote does not allow connect(): ' + JSON.stringify(host));
        assert(view.connect === 'ok' && refused(view.status, 'remote'), 'remote.view allows connect() alone: ' + JSON.stringify(view));
        assert(view.remAvail === true, 'bro.remote is there for an app that may look');
        const all = run(both, ['--grant', 'remote,remote.view']);
        assert(all.connect === 'ok' && !refused(all.status, 'remote'), 'both: ' + JSON.stringify(all));
    }
    const g = run(remoteProbe, ['--grant', 'remote']);
    if (!g.remOut) {
        assert(g.remAvail === true, 'bro.remote live with grant');
        assert(!refused(g.status, 'remote'), 'bro.remote.status not refused with remote: ' + g.status);
    }
}

// ---- bro.ctl: cross-process IPC requires spawn (never net), self writes require files ----
{
    const ctlHome = path.join(scratch, 'ctlhome');
    const ctlTmp = path.join(scratch, 'ctltmp');
    const ctlDocs = path.join(ctlHome, 'Documents');
    fs.mkdirSync(ctlDocs, { recursive: true });
    fs.mkdirSync(ctlTmp, { recursive: true });
    const ctlProbe =
        'const path = require("path");\n' +
        'const D = ' + JSON.stringify(ctlDocs) + ';\n' +
        'attempt("ctlList", () => bro.ctl.list());\n' +
        'attempt("ctlConnect", () => bro.ctl.connect("display"));\n' +
        'attempt("hostConnect", () => __host.connectControl(bro.ctl.resolve("display")));\n' +
        'settle("ctlRemote", bro.ctl.call(["info"], { endpoint: "display" }));\n' +
        // (A name without an address, here one longer than a socket path may be, is not this process.)
        'const far = "d".repeat(120);\n' +
        'attempt("ctlFarConnect", () => bro.ctl.connect(far));\n' +
        'settle("ctlFar", bro.ctl.call(["info"], { endpoint: far }));\n' +
        'settle("ctlSelfShot",bro.ctl.call(["screenshot", path.join(D, "shot.png")], { endpoint: "self" }));\n' +
        'settle("ctlSelfRecDash", bro.ctl.call(["record", "--", path.join(D, "recdir")], { endpoint: "self" }));\n' +
        'settle("ctlSelfVerifySheet", bro.ctl.call(["verify", "--sheet=" + path.join(D, "sheet.png")], { endpoint: "self" }));\n' +
        'settle("ctlSelfBareSheet", bro.ctl.call(["verify", "--steps=1", "--sheet"], { endpoint: "self" }));\n' +
        'settle("ctlSelfBareAgainst", bro.ctl.call(["profile", "0.1", "--against"], { endpoint: "self" }));\n' +
        'settle("ctlSelfPick", bro.ctl.call(["pick", ' + JSON.stringify(ctlHome) + '], { endpoint: "self" }));\n' +
        'settle("ctlSelfLaunch", bro.ctl.call(["launch", "org.bro.none"], { endpoint: "self" }));\n' +
        'settle("ctlSelfInfo", bro.ctl.call(["info"], { endpoint: "self" }));\n' +
        'settle("inboxRoundTrip", (async () => {\n' +
        '    bro.inbox.endpoint = "self";\n' +
        '    const srv = await bro.inbox.serve("echo", async (req) => ({ text: "hi:" + req.text }));\n' +
        '    const list = await bro.inbox.agents();\n' +
        '    if (!list.some((a) => a.name === "echo")) throw new Error("missing echo agent");\n' +
        '    const asked = await bro.inbox.ask("echo", "ping");\n' +
        '    const res = await bro.inbox.result(asked.id, { wait: 2 });\n' +
        '    await srv.close();\n' +
        '    if (res.state !== "done" || res.text !== "hi:ping") throw new Error("bad inbox reply: " + JSON.stringify(res));\n' +
        '})());\n' +
        'pump();\n';
    const script = path.join(scratch, 'script' + (scriptN++) + '.js');
    const prelude =
        'const R = {};\n' +
        'const attempt = (key, fn) => { try { const v = fn(); R[key] = "ok"; return v; } catch (e) { R[key] = String(e.message); } };\n' +
        'let pending = 0;\n' +
        'const settle = (key, p) => { pending++; p.then(() => { R[key] = "ok"; }, (e) => { R[key] = String(e && e.message); })\n' +
        '    .then(() => { pending--; }); };\n' +
        'const pump = () => { advanceTime(25); waitUntil(() => pending === 0, { stepMs: 25 }); };\n';
    fs.writeFileSync(script, prelude + ctlProbe + '\nconsole.log("RESULT:" + JSON.stringify(R));\n');
    const runCtl = (args) => {
        const env = { ...process.env, BRO_APP_HOME: path.join(scratch, 'home' + (scriptN++)),
                      HOME: ctlHome, USERPROFILE: ctlHome, TMP: ctlTmp, TEMP: ctlTmp, TMPDIR: ctlTmp };
        const res = cp.spawnSync(headless, (args || []).concat([app, script]), { env, cwd: ctlHome, encoding: 'utf8', timeout: 90000 });
        const out = (res.stdout || '') + (res.stderr || '');
        const line = out.split(/\r?\n/).find((l) => l.indexOf('RESULT:') >= 0);
        assert(line, 'ctl probe printed a result, got: ' + out.slice(-2000));
        return JSON.parse(line.slice(line.indexOf('RESULT:') + 7));
    };
    // Even with --grant net, bro.ctl / __host.connectControl cross-process IPC and pick require spawn,
    // self file writes (including bare --sheet/--against) require files, and in-process bro.inbox works with cwd under HOME.
    const r = runCtl(['--grant', 'net']);
    for (const k of ['ctlList', 'ctlConnect', 'hostConnect', 'ctlRemote', 'ctlFarConnect', 'ctlFar', 'ctlSelfLaunch'])
        assert(refused(r[k], 'spawn'), k + ' refused without spawn even with net: ' + r[k]);
    for (const k of ['ctlSelfShot', 'ctlSelfRecDash', 'ctlSelfVerifySheet', 'ctlSelfBareSheet', 'ctlSelfBareAgainst', 'ctlSelfPick'])
        assert(refused(r[k], 'files'), k + ' refused without files: ' + r[k]);
    assert(r.ctlSelfInfo === 'ok', 'in-process bro.ctl info needs no capability: ' + r.ctlSelfInfo);
    assert(r.inboxRoundTrip === 'ok', 'in-process bro.inbox works without files even with cwd under HOME: ' + r.inboxRoundTrip);
    assert(!fs.existsSync(path.join(ctlDocs, 'shot.png')) && !fs.existsSync(path.join(ctlDocs, 'sheet.png')),
           'refused bro.ctl self commands did not write files');
    // Even with --grant files,net, bro.ctl pick must still require spawn (preventing persistent picked-root laundering).
    const rf = runCtl(['--grant', 'files,net']);
    assert(refused(rf.ctlSelfPick, 'spawn'), 'ctlSelfPick refused without spawn even with files: ' + rf.ctlSelfPick);
    const g = runCtl(['--grant', 'spawn']);
    assert(!refused(g.ctlList, 'spawn') && !refused(g.ctlConnect, 'spawn') && !refused(g.hostConnect, 'spawn') && !refused(g.ctlRemote, 'spawn'),
           'bro.ctl IPC allowed with spawn: ' + JSON.stringify(g));
    assert(/cannot reach/.test(g.ctlFar), 'a name without an address fails and is not answered by this process: ' + g.ctlFar);
}

try { fs.rmSync(scratch, { recursive: true, force: true }); } catch (e) { /* best effort */ }
