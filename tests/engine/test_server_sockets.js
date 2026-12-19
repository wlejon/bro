// An event-driven bro-server (no --tickrate) sleeps until something happens,
// and a socket is something: its own listener's, and a WebSocket client's it
// holds, which a message many times a socket's buffers goes through both ways.

const cp = require('child_process');
const path = require('path');

const exe = path.join(process.env.BRO_EXE_DIR, process.platform === 'win32' ? 'bro-server.exe' : 'bro-server');
const appDir = path.join(process.env.BRO_APP_DIR, '..', 'engine', 'server_sockets_app');
const r = cp.spawnSync(exe, ['--grant', 'net', appDir], { encoding: 'utf8', timeout: 20000 });
const out = (r.stdout || '') + (r.stderr || '');
assert(out.includes('(event-driven)'), 'it waits for events\n' + out);
assert(r.status === 0 && out.includes('SOCKETS back: hello, 3000000 bytes'), 'both messages came back: ' + r.status + '\n' + out);
