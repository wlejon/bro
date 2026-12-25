// Started as a browser is: Chrome's options are taken and ignored, --app names
// the app, and what cannot be served says so. (The pipe needs descriptors 3
// and 4, which child_process here does not give a child.)

const cp = require('child_process');
const { connect, until, fixture, headless } = require('./cdp_client.js');

const start = (args) => {
    const child = cp.spawn(headless, args, { stdio: ['ignore', 'pipe', 'pipe'] });
    const run = { child, log: '', exit: undefined };
    const keep = (d) => { run.log = (run.log + d).slice(-20000); };
    child.stdout.on('data', keep);
    child.stderr.on('data', keep);
    child.on('exit', (code) => { run.exit = code; });
    return run;
};
const chrome = ['--headless=new', '--user-data-dir=' + fixture + '/none', '--no-first-run', '--disable-features=A,B',
                '--mute-audio', '--window-size=640,480'];

{
    const run = start([...chrome, '--app=' + fixture, '--remote-debugging-port=0', 'about:blank']);
    until(() => /DevTools listening on ws:/.test(run.log) || run.exit !== undefined, () => 'the address\n' + run.log, 120000);
    const m = /DevTools listening on (ws:\S+)/.exec(run.log);
    assert(m, 'it serves: exit ' + run.exit + '\n' + run.log);
    const b = connect(m[1]);
    b.call('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: false, flatten: true });
    const s = b.event('Target.attachedToTarget').params.sessionId;
    assert(b.value('document.title', s) === 'DevTools fixture', 'the app that --app names');
    assert(b.value('innerWidth + "x" + innerHeight', s) === '640x480', 'at --window-size');
    b.call('Browser.close');
    until(() => run.exit !== undefined, 'Browser.close to end it');
}

// Nobody gave it a pipe, or an app.
{
    const run = start([...chrome, '--app=' + fixture, '--remote-debugging-pipe']);
    until(() => run.exit !== undefined, 'the refusal of a pipe there is not');
    assert(run.exit === 1 && run.log.includes('--remote-debugging-pipe'), 'it says so: ' + run.log);
}

console.log('PASS test_cdp_launch');
