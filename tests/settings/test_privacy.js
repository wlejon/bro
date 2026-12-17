// Preferences > Privacy (system/settings/privacy.html, __bro.privacy): this
// app's permissions as the viewer sees and changes them.
//   - its declared capabilities show, each with the viewer's answer
//   - an app's own script cannot change them (__bro is in its realm too):
//     only the viewer's click in the panel does
//   - an answer given there is kept in the grant store and reaches the app
//
// A child bro-headless runs a fixture app declaring `net` and `mic` with its
// own BRO_APP_HOME (its own grant store), so nothing here touches the user's.

const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary to run the fixture');
const scratch = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'bro_privacy_')));
const app = path.join(scratch, 'privacyapp');
fs.mkdirSync(app, { recursive: true });
fs.writeFileSync(path.join(app, 'bro.json'), JSON.stringify({ id: 'org.bro.test.Privacy', name: 'Privacy', permissions: ['net', 'mic'] }));
fs.writeFileSync(path.join(app, 'index.html'), '<!DOCTYPE html><html><body>privacy</body></html>');

const child = `
const out = {};
const st0 = __bro.privacy.state();
out.app = st0.app;
out.caps = st0.capabilities.map((c) => c.name + ':' + c.decision).join(',');
try { __bro.privacy.set('net', 'allow'); out.scripted = 'taken'; } catch (e) { out.scripted = 'refused'; }
out.afterScript = __bro.privacy.state().capabilities.find((c) => c.name === 'net').decision;
resize(1280, 800);
__bro.settingsUI.toggle();
__bro.settingsUI.show('settings/privacy');
for (let i = 0; i < 6; i++) { advanceTime(30); getPixel(0, 0); }
// The net row's Allow pill, where the panel drew it.
const info = inspectOverlay('settings/privacy', '[data-cap="net"] .pill');
const m = /absolute: \\(([-\\d.]+), ([-\\d.]+)\\)/.exec(info);
out.found = !!m;
if (m) {
    click(Number(m[1]) + 8, Number(m[2]) + 6);
    for (let i = 0; i < 3; i++) { advanceTime(30); getPixel(0, 0); }
}
out.afterClick = __bro.privacy.state().capabilities.find((c) => c.name === 'net').decision;
out.store = JSON.stringify(bro.permissions.list().find((a) => a.id === 'org.bro.test.Privacy').decisions);
const forget = inspectOverlay('settings/privacy', '#privacy-reset');
const f = /absolute: \\(([-\\d.]+), ([-\\d.]+)\\)/.exec(forget);
if (f) { click(Number(f[1]) + 8, Number(f[2]) + 6); advanceTime(30); getPixel(0, 0); }
out.afterReset = __bro.privacy.state().capabilities.find((c) => c.name === 'net').decision;
if (process.env.BRO_TEST_SHOT) screenshot(process.env.BRO_TEST_SHOT);
console.log('RESULT ' + JSON.stringify(out));
`;
const script = path.join(scratch, 'child.js');
fs.writeFileSync(script, child);
const env = { ...process.env, BRO_APP_HOME: path.join(scratch, 'home') };
if (typeof scriptArgs !== 'undefined' && scriptArgs.length) env.BRO_TEST_SHOT = scriptArgs[0] + '/privacy.png';
const r = cp.spawnSync(headless, ['--grant', 'permissions', app, script], { env, encoding: 'utf8', timeout: 120000 });
const line = ((r.stdout || '') + (r.stderr || '')).split('\n').find((l) => l.indexOf('RESULT ') >= 0);
assert(line, 'the child ran: ' + (r.stdout || '').slice(-2000) + (r.stderr || '').slice(-1000));
const res = JSON.parse(line.slice(line.indexOf('RESULT ') + 7));

assert(res.app === 'Privacy', 'the app is named (' + res.app + ')');
assert(res.caps === 'net:ask,mic:ask', 'its declared capabilities, unanswered (' + res.caps + ')');
assert(res.scripted === 'refused' && res.afterScript === 'ask', 'a script cannot answer for the viewer (' + res.scripted + ')');
assert(res.found, 'the panel drew the net row');
assert(res.afterClick === 'allow', 'the viewer\'s click allows it (' + res.afterClick + ')');
assert(/"net":"allow"/.test(res.store), 'kept in the grant store (' + res.store + ')');
assert(res.afterReset === 'ask', 'forgetting every answer asks again (' + res.afterReset + ')');

fs.rmSync(scratch, { recursive: true, force: true });
console.log('PASS');
