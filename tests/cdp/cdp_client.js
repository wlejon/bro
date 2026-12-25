// A small Chrome DevTools Protocol client over bro's own WebSocket, and a
// bro-headless started with --remote-debugging-port for it to talk to.

const cp = require('child_process');
const fs = require('fs');
const path = require('path');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));

const until = (pred, what, timeoutMs = 60000) => {
    const got = waitUntil(pred, { wallMs: 5, timeoutMs });
    assert(got, 'timed out: ' + (typeof what === 'function' ? what() : what));
    return got;
};

// The app served; `browser` is the address it printed. The fixture declares no
// permissions: `grants` are capabilities its host gives it ('net').
function launch(app, grants = '') {
    const options = grants ? ['--grant', grants] : [];
    const child = cp.spawn(headless, [...options, app, '--remote-debugging-port=0'], { stdio: ['ignore', 'pipe', 'pipe'] });
    const served = { child, log: '', exit: undefined, browser: '', port: 0 };
    const keep = (d) => { served.log = (served.log + d).slice(-20000); };
    child.stdout.on('data', keep);
    child.stderr.on('data', keep);
    child.on('exit', (code) => { served.exit = code; });
    until(() => {
        const m = /DevTools listening on (ws:\/\/127\.0\.0\.1:(\d+)\S+)/.exec(served.log);
        if (m) { served.browser = m[1]; served.port = Number(m[2]); }
        return m || served.exit !== undefined;
    }, () => 'the address of the endpoint\n' + served.log, 120000);
    assert(served.browser, 'bro-headless served: exit ' + served.exit + '\n' + served.log);
    served.stop = () => { if (served.exit === undefined) child.kill(); };
    return served;
}

function connect(url) {
    const ws = new WebSocket(url);
    const client = { ws, events: [], replies: new Map(), next: 1, closed: false };
    ws.onmessage = (e) => {
        const m = JSON.parse(e.data);
        if (m.id !== undefined) client.replies.set(m.id, m);
        else client.events.push(m);
    };
    ws.onclose = () => { client.closed = true; };
    until(() => ws.readyState === 1 || client.closed, 'the socket to ' + url);
    assert(!client.closed, 'connected to ' + url);

    client.start = (method, params = {}, sessionId = undefined) => {
        const id = client.next++;
        ws.send(JSON.stringify({ id, method, params, sessionId }));
        return id;
    };
    // The whole answer, { result } or { error }.
    client.answer = (id, what) => {
        until(() => client.replies.has(id) || client.closed, 'an answer to ' + what);
        assert(client.replies.has(id), 'the socket stayed open for ' + what);
        const m = client.replies.get(id);
        client.replies.delete(id);
        return m;
    };
    client.ask = (method, params, sessionId) => client.answer(client.start(method, params, sessionId), method);
    client.call = (method, params, sessionId) => {
        const m = client.ask(method, params, sessionId);
        assert(!m.error, method + ': ' + JSON.stringify(m.error));
        return m.result;
    };
    client.event = (method, pred = () => true) =>
        until(() => client.events.find((e) => e.method === method && pred(e.params)), 'the event ' + method);
    // What an expression is, by value.
    client.value = (expression, sessionId) => {
        const r = client.call('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true }, sessionId);
        assert(!r.exceptionDetails, expression + ': ' + JSON.stringify(r.exceptionDetails));
        return r.result.value;
    };
    return client;
}

// A client on the page itself, its domains on.
function page(served) {
    let list = null;
    fetch('http://127.0.0.1:' + served.port + '/json/list').then((r) => r.json()).then((j) => { list = j; });
    until(() => list, '/json/list');
    const client = connect(list[0].webSocketDebuggerUrl);
    for (const domain of ['Page', 'Runtime', 'DOM', 'Network']) client.call(domain + '.enable');
    return client;
}

module.exports = { launch, connect, page, until, headless,fixture: path.resolve('tests/cdp/fixtures/app') };
