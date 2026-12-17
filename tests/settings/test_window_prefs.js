// Window preferences (engine/window_placement.h, Preferences > Window):
//   - window.onTop over the app's own always-on-top: as the app asks, always, never
//   - a kept window.placement reaches the next run, which opens there (the
//     window system places a visible window only where a display shows it:
//     WindowConfig::onScreenOnly), and nothing when not remembering

bro.settings.reset('window', { scope: 'both' });

// The app asks, and gets it while window.onTop is the app's.
bro.window.alwaysOnTop = true;
assert(bro.window.alwaysOnTop === true, 'the app\'s on-top');
bro.settings.set('window.onTop', 'never');
assert(bro.window.alwaysOnTop === false, 'never wins over the app');
bro.window.alwaysOnTop = true;
assert(bro.window.alwaysOnTop === false, 'still never after the app asks again');
bro.settings.set('window.onTop', 'app');
assert(bro.window.alwaysOnTop === true, 'the app\'s again');
bro.window.alwaysOnTop = false;
bro.settings.set('window.onTop', 'always');
assert(bro.window.alwaysOnTop === true, 'always');
bro.settings.reset('window.onTop', { scope: 'both' });
assert(bro.window.alwaysOnTop === false, 'back to the app\'s (off)');

// A kept placement, across runs: a child run keeps one in a settings file
// (BRO_SETTINGS_FILE: a headless run's settings otherwise go at exit) and the
// next opens there. A headless window is never placed on the desktop, so the
// engine's log says what it decided.
const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');
const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary for the child runs');
const scratch = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'bro_window_')));
const env = { ...process.env, BRO_APP_HOME: path.join(scratch, 'home'), BRO_SETTINGS_FILE: path.join(scratch, 'settings.json') };
const run = (code) => {
    const s = path.join(scratch, 'child.js');
    fs.writeFileSync(s, code);
    const r = cp.spawnSync(headless, ['tests/test_app', s], { env, encoding: 'utf8', timeout: 60000 });
    return (r.stdout || '') + (r.stderr || '');
};
const d = bro.window.getDisplays()[0];
const onScreen = [d.workX + 40, d.workY + 60, 900, 640, 0].join(',');
assert(run("bro.settings.set('window.placement', '" + onScreen + "'); console.log('KEPT');").indexOf('KEPT') >= 0, 'kept');
let out = run("console.log('KEPT ' + bro.settings.get('window.placement'));");
assert(out.indexOf('KEPT ' + onScreen) >= 0, 'the next run has it: ' + out.slice(-400));
assert(out.indexOf('opening where it was (' + onScreen + ')') >= 0, 'opened where it was: ' + out.slice(-600));

bro.settings.set('window.remember', false);   // (this run's own settings)
run("bro.settings.set('window.remember', false);");
out = run("console.log('ran');");
assert(out.indexOf('Window:') < 0, 'nothing restored when not remembering');
fs.rmSync(scratch, { recursive: true, force: true });
bro.settings.reset('window', { scope: 'both' });
console.log('PASS');
