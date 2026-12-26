// process.exit() from inside the script leaves by exit(), not by the driver's
// own end. What the driver would have done last is done all the same: the
// profile that was asked for is written, and the run's own settings files go.
// (A sampler left running met destroyed statics and aborted, one exit in forty
// on macOS.)

const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const root = path.join(os.tmpdir(), 'bro-exit-profile-test-' + process.pid);
const tmp = path.join(root, 'tmp'), app = path.join(root, 'app');
fs.rmSync(root, { recursive: true, force: true });
fs.mkdirSync(tmp, { recursive: true });
fs.mkdirSync(app);
fs.writeFileSync(path.join(app, 'index.html'), '<!DOCTYPE html><p>x</p>');
const script = path.join(root, 'leave.js'), profile = path.join(root, 'out.txt');
fs.writeFileSync(script, `
    bro.settings.set('audio.masterVolume', 0.5);
    const end = Date.now() + 200;
    let x = 0;
    while (Date.now() < end) x += Math.sin(x + 1);
    process.exit(5);
`);

const run = cp.spawnSync(process.execPath, ['--no-gpu', '--profile', profile, app, script],
    { encoding: 'utf8', env: { ...process.env, TMPDIR: tmp, TEMP: tmp, TMP: tmp } });
assert(run.status === 5, `the script's own code: ${run.status}\n${run.stderr}`);
assert(fs.existsSync(profile) && fs.statSync(profile).size > 0, 'the profile is written');
const left = fs.readdirSync(tmp).filter((f) => f.startsWith('bro_headless_'));
assert(left.length === 0, `settings files left behind: ${left}`);
fs.rmSync(root, { recursive: true, force: true });
