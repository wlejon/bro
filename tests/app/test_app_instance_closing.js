// An app opened again while it closes (docs/apps.md, Single instance): the
// launch is not handed to the process that is on its way out, where it would be
// lost. It waits until what the page keeps is written, and opens.
const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary');
const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'bro_si_closing_'));
const app = path.join(scratch, 'closing_app');
fs.mkdirSync(app);
const id = 'org.bro.test.InstanceClosing' + process.pid + Date.now() % 100000;
fs.writeFileSync(path.join(app, 'bro.json'), JSON.stringify({ id, name: 'Closing', singleInstance: true }));
fs.writeFileSync(path.join(app, 'index.html'), '<!DOCTYPE html><html><body>closing</body></html>');

const out = path.join(scratch, 'step');
const args = ['--single-instance', app, path.resolve('tests/app/fixtures/si_closing.js')];
const env = (role) => ({ ...process.env, BRO_APP_HOME: path.join(scratch, 'home'), BRO_TEST_SI_OUT: out, BRO_TEST_SI_ROLE: role });
let firstExit = null;
const first = cp.spawn(headless, args, { env: env('first'), stdio: 'ignore' });
first.on('exit', (code) => { firstExit = code; });
const until = (pred, what) => {
    const end = Date.now() + 60000;
    while (!pred() && Date.now() < end) { advanceTime(16); wallSleep(10); }
    assert(pred(), 'timed out: ' + what);
};
until(() => fs.existsSync(out + '.closing'), 'the first to close');

const second = cp.spawnSync(headless, args, { env: env('second'), encoding: 'utf8' });
assert(second.status === 0, 'the second launch passes: ' + second.status + ' ' + (second.stderr || '').slice(-2000));
assert(!/handed off/.test(second.stderr || ''), 'it is not handed to a process that is closing');
assert(fs.existsSync(out + '.second'), 'it opened');
const got = JSON.parse(fs.readFileSync(out + '.second', 'utf8'));
assert(got.holds === true, 'and holds the channel itself');
assert(got.kept === 'as it closed', 'with what the first kept as it closed: ' + got.kept);
until(() => firstExit !== null, 'the first to exit');
assert(firstExit === 0, 'the first passed: ' + firstExit);

if (process.platform !== 'win32') {
    const runDir = process.env.XDG_RUNTIME_DIR || '/tmp';
    for (const f of fs.readdirSync(runDir)) if (f.startsWith('bro_single_') && f.includes('_app-' + id + '.')) fs.unlinkSync(path.join(runDir, f));
}
fs.rmSync(scratch, { recursive: true, force: true });
