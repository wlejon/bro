// Regression tests for hardened sandbox boundaries:
// - file:// URLs in dynamic import() route through pathRefusal()
// - every module file a compile reads is asked of the gate where it is read:
//   a static import inside a dynamically imported module, and an import
//   through a symlink in the app's folder, cannot read $HOME
// - bro.json mounts pointing outside appDir/projectRoot (absolute or ../) do not grant read access
// - bro.app.schedule rejects newline/NUL injection in unit fields

const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary to run security fixtures');

const scratch = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'bro_sec_reg_')));
const home = path.join(scratch, 'home');
const tmp = path.join(scratch, 'tmp');
const appHome = path.join(scratch, 'apphome');
for (const d of [home, tmp, appHome]) fs.mkdirSync(d, { recursive: true });

const secretFile = path.join(home, 'secret_mod.js');
fs.writeFileSync(secretFile, 'export const leaked = 99;\n');

// App with adversarial bro.json mounts trying to escape into $HOME and /etc
const app = path.join(home, 'apps', 'escapeapp');
fs.mkdirSync(app, { recursive: true });
fs.writeFileSync(path.join(app, 'bro.json'), JSON.stringify({
    id: 'org.bro.test.EscapeApp',
    name: 'EscapeApp',
    permissions: ['files', 'schedule'],
    mounts: {
        homeEscape: '../..',
        absEscape: home,
    },
}));
fs.writeFileSync(path.join(app, 'index.html'), '<!DOCTYPE html><html><body>escape</body></html>');

// A module in the app's folder whose static import reaches into $HOME, and a
// link in the app's folder to $HOME: import()'s own specifier is inside the
// app either way, so only a check where each file is read refuses them.
fs.writeFileSync(path.join(app, 'inner.js'), "import { leaked } from '../../secret_mod.js';\nexport const v = leaked;\n");
let linked = true;
try { fs.symlinkSync(home, path.join(app, 'homelink'), 'dir'); } catch (e) { linked = false; }

const probe = path.join(app, 'probe.js');
const fileUrl = 'file://' + secretFile.replace(/\\/g, '/');
fs.writeFileSync(probe, `
const fs = require('fs');
const R = {};
try { fs.readFileSync(${JSON.stringify(secretFile)}, 'utf8'); R.fsSecret = 'ok'; } catch (e) { R.fsSecret = String(e.message || e); }
const dynUrl = ${JSON.stringify(fileUrl)};
const future = Date.now() + 3600 * 1000;
Promise.all([
    import(dynUrl).then(
        () => { R.fileUrlImport = 'ok'; },
        (e) => { R.fileUrlImport = String(e && e.message || e); }
    ),
    // Computed specifiers: a literal import() target is followed at compile
    // time (a refused one fails the probe's compile, as a missing one does),
    // and these test the runtime path's rejection.
    import('./' + 'inner.js').then(
        () => { R.staticInner = 'ok'; },
        (e) => { R.staticInner = String(e && e.message || e); }
    ),
    import('./homelink/' + 'secret_mod.js').then(
        () => { R.linkImport = 'ok'; },
        (e) => { R.linkImport = String(e && e.message || e); }
    ),
    Promise.resolve().then(() => bro.app.schedule('bad\\nid', future, { args: ['ok'] })).then(
        () => { R.schedNewlineId = 'ok'; },
        (e) => { R.schedNewlineId = String(e && e.message || e); }
    ),
    Promise.resolve().then(() => bro.app.schedule('okid', future, { args: ['--flag\\nExecStart=/bin/sh'] })).then(
        () => { R.schedNewlineArg = 'ok'; },
        (e) => { R.schedNewlineArg = String(e && e.message || e); }
    ),
]).then(() => { R.allDone = true; });
assert(waitUntil(() => R.allDone === true, { step: () => runFrames(1), wallMs: 5000 }), 'async security probes settled');
console.log('HARDENING_RES:' + JSON.stringify(R));
`);

const env = { ...process.env, BRO_APP_HOME: appHome, HOME: home, USERPROFILE: home, TMP: tmp, TEMP: tmp, TMPDIR: tmp };
const r = cp.spawnSync(headless, [app, probe], { env, encoding: 'utf8', timeout: 60000 });
const out = (r.stdout || '') + (r.stderr || '');
const line = out.split(/\r?\n/).find((l) => l.indexOf('HARDENING_RES:') >= 0);
assert(line, 'hardening probe emitted HARDENING_RES, got:\n' + out.slice(-2000));
const res = JSON.parse(line.slice(line.indexOf('HARDENING_RES:') + 14));

assert(res.fsSecret !== 'ok' && /files|denied|refus/i.test(res.fsSecret),
       'bro.json escape mounts must not grant read access to $HOME: ' + res.fsSecret);
assert(res.fileUrlImport !== 'ok' && /files|denied|refus/i.test(res.fileUrlImport),
       'file:// dynamic import outside appDir must be refused: ' + res.fileUrlImport);
assert(res.staticInner !== 'ok' && /files|denied|refus/i.test(res.staticInner),
       'a static import reaching $HOME inside a dynamically imported module must be refused: ' + res.staticInner);
if (linked) {
    assert(res.linkImport !== 'ok' && /files|denied|refus/i.test(res.linkImport),
           'an import through a link in the app folder to $HOME must be refused: ' + res.linkImport);
}
assert(res.schedNewlineId !== 'ok',
       'schedule must reject newline in id: ' + res.schedNewlineId);
assert(res.schedNewlineArg !== 'ok',
       'schedule must reject newline in args: ' + res.schedNewlineArg);

fs.rmSync(scratch, { recursive: true, force: true });
console.log('test_hardening_regressions: OK');
