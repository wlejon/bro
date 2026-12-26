// --remote-debugging-port (docs/devtools-protocol.md): the HTTP side, who is
// refused, the errors, targets and sessions as Puppeteer and Playwright take
// them, and Browser.close.

const { launch, connect, until, fixture } = require('./cdp_client.js');
const net = require('net');

const served = launch(fixture);
const base = 'http://127.0.0.1:' + served.port;

const get = (url) => {
    let got = null;
    fetch(url).then((r) => r.text().then((text) => { got = { status: r.status, text }; }), (e) => { got = { error: String(e) }; });
    until(() => got, url);
    return got;
};

// A request byte for byte, for the headers a browser would not let us set.
const raw = (head) => {
    let text = '', over = false;
    const s = net.connect(served.port, '127.0.0.1', () => s.write(head + '\r\n\r\n'));
    s.on('data', (d) => { text += d; });
    s.on('close', () => { over = true; });
    s.on('error', () => { over = true; });
    until(() => over || /\r\n\r\n/.test(text), 'an answer to ' + head);
    s.destroy();
    return Number((/^HTTP\/1\.1 (\d+)/.exec(text) || [])[1]);
};

const version = JSON.parse(get(base + '/json/version').text);
assert(version.webSocketDebuggerUrl === served.browser, 'the version names the browser socket: ' + JSON.stringify(version));
assert(/^Chrome\/\d+/.test(version.Browser), 'a client can read a version');
const list = JSON.parse(get(base + '/json/list').text);
assert(list.length === 1 && list[0].type === 'page', 'one page');
assert(get(base + '/json/nothing').status === 404, 'an unknown path');

assert(raw('GET /json/version HTTP/1.1\r\nHost: localhost:' + served.port) === 200, 'localhost may ask');
assert(raw('GET /json/version HTTP/1.1\r\nHost: evil.example') === 403, 'another host name is refused');
assert(raw('GET /json/version HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://evil.example') === 403, 'a web origin is refused');
const upgrade = 'GET ' + new URL(served.browser).pathname + ' HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\n' +
    'Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==';
const upgradeNoId = 'GET /devtools/browser HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\n' +
    'Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==';
assert(raw(upgrade + '\r\nOrigin: http://localhost:8080') === 403, 'and may not open the socket');
assert(raw(upgradeNoId) === 404, 'browser socket without its id is refused');
assert(raw(upgrade) === 101, 'which a program may');

const c = connect(served.browser);
assert(c.call('Browser.getVersion').protocolVersion === '1.3', 'Browser.getVersion');
assert(c.ask('Nothing.atAll').error.code === -32601, 'an unknown method is CDP\'s own error');
assert(c.ask('Page.enable').error.code === -32601, 'the browser session has no Page');
assert(c.ask('Target.getTargets', {}, 'NOSUCH').error.code === -32001, 'an unknown session');

// As Puppeteer: the tab, then the page from it.
const targets = c.call('Target.getTargets', { filter: [{}] }).targetInfos;
assert(['browser', 'page', 'tab'].every((t) => targets.some((x) => x.type === t)), 'three targets: ' + JSON.stringify(targets));
assert(c.call('Target.getTargets').targetInfos.every((t) => t.type === 'page'), 'the page alone without a filter');
c.call('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: true, flatten: true,
                                 filter: [{ type: 'page', exclude: true }, {}] });
const tab = c.event('Target.attachedToTarget', (p) => p.targetInfo.type === 'tab').params.sessionId;
c.call('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: true, flatten: true }, tab);
const attached = c.event('Target.attachedToTarget', (p) => p.targetInfo.type === 'page');
assert(attached.sessionId === tab, 'the page is attached from the tab');
assert(c.value('1 + 1', attached.params.sessionId) === 2, 'and answers');

// As Playwright: straight to the page.
const session = c.call('Target.attachToTarget', { targetId: list[0].id, flatten: true }).sessionId;
const frame = c.call('Page.getFrameTree', {}, session).frameTree.frame;
assert(frame.id === list[0].id, 'the main frame is the target');
c.call('Target.detachFromTarget', { sessionId: session });
c.event('Target.detachedFromTarget', (p) => p.sessionId === session);
assert(c.ask('Runtime.evaluate', { expression: '1' }, session).error.code === -32001, 'a detached session is gone');

c.call('Browser.close');
until(() => served.exit !== undefined, 'bro-headless to exit');
assert(served.exit === 0, 'Browser.close is a clean exit: ' + served.exit + '\n' + served.log);
console.log('PASS test_cdp_endpoint');
