// bro.app.releaseInstance / claimInstance (docs/apps.md, Single instance): a
// running instance lets the channel go, and the next launch opens on its own
// instead of handing off; asking for it back is refused while that launch
// holds it and granted once it has gone. Two real processes, both
// bro-headless --single-instance over fixtures/si_lock.js. Also, in-process:
// bro.app.revealPath, which headless records rather than shows.

const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');

// ── revealPath, headless ───────────────────────────────────────────────────
{
    revealedPaths({ clear: true });
    const here = path.resolve('tests/app/test_app_instance_lock.js');
    assert(bro.app.revealPath(here) === false, 'headless shows nothing');
    const seen = revealedPaths();
    assert(seen.length === 1 && seen[0] === here, 'and records the path: ' + JSON.stringify(seen));
    revealedPaths({ clear: true });
    assert(revealedPaths().length === 0, 'and clears');
    let threw = false;
    try { bro.app.revealPath(); } catch (e) { threw = true; }
    assert(threw, 'no path is an error');
}

// A process with no channel at launch has none to take.
assert(bro.app.claimInstance() === false, 'no channel at launch, nothing to claim');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary');

const scratch = path.join(os.tmpdir(), 'bro_si_lock_' + process.pid + '_' + Date.now());
fs.mkdirSync(scratch, { recursive: true });
const app = path.join(scratch, 'lock_app');
fs.mkdirSync(app);
const id = 'org.bro.test.InstanceLock' + process.pid + Date.now() % 100000;
fs.writeFileSync(path.join(app, 'bro.json'), JSON.stringify({ id, name: 'Lock', singleInstance: true }));
fs.writeFileSync(path.join(app, 'index.html'), '<!DOCTYPE html><html><body>lock</body></html>');

const out = path.join(scratch, 'step');
const fixture = path.resolve('tests/app/fixtures/si_lock.js');
const env = (role) => ({ ...process.env, BRO_APP_HOME: path.join(scratch, 'home'),
                          BRO_TEST_SI_OUT: out, BRO_TEST_SI_ROLE: role });
const read = (name) => JSON.parse(fs.readFileSync(`${out}.${name}`, 'utf8'));
const until = (pred, ms, what) => {
    const end = Date.now() + ms;
    while (Date.now() < end) {
        if (pred()) return;
        advanceTime(16);
        wallSleep(25);
    }
    assert(pred(), 'timed out: ' + what);
};
const exits = {};
const logs = { first: '', second: '' };
const start = (role) => {
    const p = cp.spawn(headless, ['--single-instance', app, fixture], { env: env(role), stdio: ['ignore', 'pipe', 'pipe'] });
    p.on('exit', (code) => { exits[role] = code; });
    // Each process's log, the last of it, for a step that times out.
    const keep = (d) => { logs[role] = (logs[role] + d).slice(-20000); };
    p.stdout.on('data', keep);
    p.stderr.on('data', keep);
    return p;
};
const tail = (role) => logs[role].split('\n').slice(-120).join('\n');

start('first');
until(() => fs.existsSync(`${out}.released`), 60000, 'the first to let go');
assert(read('released') === false, 'after releaseInstance, singleInstance is false');

start('second');
until(() => fs.existsSync(`${out}.second-up`) || exits.second !== undefined, 60000, 'the second launch');
assert(fs.existsSync(`${out}.second-up`), 'the second launch ran its page rather than handing off (exit ' + exits.second + ')');
assert(read('second-up') === true, 'and holds the channel itself');

until(() => fs.existsSync(`${out}.claim-while-held`), 30000, 'the first to ask while the second holds it');
assert(read('claim-while-held') === false, 'claimInstance is refused while another instance holds the channel');

fs.writeFileSync(`${out}.second-leave`, '1');
until(() => exits.second !== undefined, 90000, 'the second to exit');
// macOS CI (three times) and a Mac under a big build had a second that did
// not exit in 30 s, its page never stalled (the watchdog said nothing):
// exits get the launch's headroom, and a miss still prints what it did.
if (exits.second === undefined) console.log('the second, still running:\n' + tail('second'));
assert(exits.second === 0, 'the second passed: exit ' + exits.second);
fs.writeFileSync(`${out}.second-gone`, '1');

until(() => exits.first !== undefined, 90000, 'the first to finish');
assert(exits.first === 0, 'the first passed: exit ' + exits.first);
assert(read('claim-after') === true, 'claimInstance takes the channel once nobody holds it');
assert(read('holds-after') === true, 'and singleInstance says so');

try { fs.rmSync(scratch, { recursive: true, force: true }); } catch (e) { /* best effort */ }
console.log('PASS test_app_instance_lock');
