// A bro-server with nothing else to do still hears of work that ends on a
// thread of its own, which wakes nobody (here a model that is not there): it
// used to sleep for a minute at a time.

const cp = require('child_process');
const path = require('path');

if (bro.tts.available === false) skipTest('bro.tts is the unavailable stub');

const exe = path.join(process.env.BRO_EXE_DIR, process.platform === 'win32' ? 'bro-server.exe' : 'bro-server');
const appDir = path.join(process.env.BRO_APP_DIR, '..', 'engine', 'server_pumps_app');
// (A folder in the home folder may be read only when that is granted, and the app is told so at once: no thread, no wait.)
const r = cp.spawnSync(exe, ['--grant', 'files', appDir], { encoding: 'utf8', timeout: 20000 });
const out = (r.stdout || '') + (r.stderr || '');
assert(out.includes('(event-driven)'), 'it waits for events\n' + out);
assert(r.status === 0 && out.includes('TOLD, after'), 'it was told: ' + r.status + '\n' + out);
